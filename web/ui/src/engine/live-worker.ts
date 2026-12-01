/// <reference lib="webworker" />
// The browser driver of a live paper-trading run. It owns what only a browser can do:
// the WebSocket and fetch connections to Binance's public market-data hosts, the
// clocks, and the timers. Every received text goes to the engine (web/engine/live.cpp)
// with the time it arrived; the engine's FeedCore — the same C++ as the native `live`
// command — numbers the events, synchronizes the books, and decides which snapshot to
// fetch, when the feed is stale, and how long to wait before reconnecting. This file
// only carries those decisions out.
//
// A recorded run is written by the engine's SessionRecorder (session format v5, the
// same as `tickforge live --record`); this worker only appends the text it is handed to
// a file in the Origin Private File System, a few times a second.
import { openRecording, recordingsDirectory, reopenRecording, type RecordingFile } from "./opfs";
import type { BrowserHealth, CompareReport, ControlRequest, InputFile, LiveMessage, LiveRequest, LiveState,
  ReplayReport } from "./protocol";

interface EngineModule {
  FS: {
    writeFile(path: string, data: string | Uint8Array): void;
    mkdir(path: string): void;
    mount(type: unknown, options: { blobs: { name: string; data: Blob }[] }, path: string): void;
    unmount(path: string): void;
    filesystems: { WORKERFS: unknown };
  };
  ccall(name: string, returnType: "string" | null, argTypes: string[], args: (string | number)[]): string;
  stringToNewUTF8(text: string): number;
  _free(pointer: number): void;
}

declare const self: DedicatedWorkerGlobalScope;

interface Opened { metadata_target: string; stream_target: string; rest_host: string; stream_host: string }
interface Next { snapshot?: { instrument: number; target: string }; shutdown?: boolean }

let engine: EngineModule | undefined;
let opened: Opened | undefined;
let restBase = "";   // https://data-api.binance.vision, or a local test exchange
let streamBase = ""; // wss://data-stream.binance.vision, or a local test exchange
let configInput: InputFile | undefined;
let variantsInput: InputFile | undefined;
let origin = 0;              // performance.now() when this page's part of the run started
let base = 0n;               // session time (ns) at `origin`: 0, or where a continued run resumes
let seconds = 0;             // planned duration
let generation = 0;          // network callbacks of an older connection are ignored
let hasMetadata = false;
let socket: WebSocket | undefined;
let requests: AbortController | undefined;
let watchdog: ReturnType<typeof setInterval> | undefined;
let reporter: ReturnType<typeof setInterval> | undefined;
let deadline: ReturnType<typeof setTimeout> | undefined;
let retry: ReturnType<typeof setTimeout> | undefined;
let running = false;
let recording: RecordingFile | undefined;
let lastFlush = 0;

// What the browser did to the run: how late this worker's timers fired (the staleness
// check and the planned end rely on them) and when the tab was in the background. A
// browser is not a measuring instrument; this says how far to trust the timing.
const reportEveryMs = 250;
const stallMs = 1000; // a timer this late means the worker was throttled or frozen
let health: BrowserHealth = { hidden: false, background: [], late_max_ms: 0, stalls: 0, stalled_ms: 0 };
let expected = 0; // when the next state report is due (performance.now)
const elapsedNs = () => String(base + BigInt(Math.round((performance.now() - origin) * 1_000_000)));

function post(message: LiveMessage): void {
  self.postMessage(message);
}

// Times as decimal nanoseconds: the wall clock labels events; the monotonic clock since
// the start is the session's time, as with the native steady_clock.
function now(): [string, string] {
  return [String(BigInt(Date.now()) * 1_000_000n), elapsedNs()];
}

function call<T>(name: string, types: string[], args: (string | number)[]): T {
  const reply = JSON.parse(engine!.ccall(`tickforge_live_${name}`, "string", types, args)) as T & { error?: string };
  if (reply.error !== undefined) throw new Error(reply.error);
  return reply;
}

// Received texts go through the heap: ccall copies "string" arguments onto the small
// WebAssembly stack, and a 5000-level depth snapshot is several hundred kilobytes.
function callWithText<T>(name: string, before: (string | number)[], text: string, after: string[]): T {
  const pointer = engine!.stringToNewUTF8(text);
  try {
    const types = [...before.map((arg) => typeof arg === "number" ? "number" : "string"), "number",
      ...after.map(() => "string")];
    return call<T>(name, types, [...before, pointer, ...after]);
  } finally {
    engine!._free(pointer);
  }
}

function cancelNetwork(): void {
  ++generation;
  if (watchdog !== undefined) clearInterval(watchdog);
  watchdog = undefined;
  requests?.abort();
  requests = undefined;
  if (socket) {
    socket.onmessage = socket.onclose = socket.onerror = null;
    socket.close();
    socket = undefined;
  }
}

function stopAll(): void {
  running = false;
  cancelNetwork();
  for (const timer of [deadline, retry]) if (timer !== undefined) clearTimeout(timer);
  if (reporter !== undefined) clearInterval(reporter);
  deadline = retry = reporter = undefined;
}

// Appends what the engine recorded since the last call; flushes about once a second.
function drain(final = false): void {
  if (!recording || !engine) return;
  const text = engine.ccall("tickforge_live_take_recording", "string", [], []);
  if (text) recording.write(text);
  if (final || performance.now() - lastFlush >= 1000) {
    recording.flush();
    lastFlush = performance.now();
  }
}

// Ends the recording file: complete with its footer after a normal end, without one
// after a failure (the library then shows it as incomplete). Returns its name.
function closeRecording(): string | undefined {
  if (!recording) return undefined;
  const name = recording.name;
  try {
    drain(true);
  } finally {
    recording.close();
    recording = undefined;
  }
  return name;
}

function fail(error: unknown): void {
  if (!running) return;
  stopAll();
  engine?.ccall("tickforge_live_close", null, [], []);
  let name: string | undefined;
  try {
    name = closeRecording();
  } catch {
    // The run failed already; a storage error on top of it changes nothing.
  }
  post({ type: "error", error: error instanceof Error ? error.message : String(error), ...(name ? { recording: name } : {}) });
}

// Runs a step of the feed; an engine error or an unexpected exception ends the run.
function guard(step: () => void | Promise<void>): void {
  if (!running) return;
  try {
    const result = step();
    if (result) result.catch(fail);
  } catch (error) {
    fail(error);
  }
}

function measureTimer(): void {
  const late = performance.now() - expected;
  expected = performance.now() + reportEveryMs;
  if (late > health.late_max_ms) health.late_max_ms = Math.round(late);
  if (late >= stallMs) {
    health.stalls += 1;
    health.stalled_ms += Math.round(late);
  }
}

function reportState(): void {
  if (!running) return;
  drain();
  const state = call<LiveState>("state", [], []);
  post({ type: "state", state, elapsed: Number(BigInt(elapsedNs()) / 1_000_000n) / 1000, seconds,
    browser: structuredClone(health) });
}

// A person's command: the engine decides, records an accepted one, and applies it.
function command(id: number, control: ControlRequest): void {
  if (!running) return post({ type: "control", id, refused: "the session is not running" });
  guard(() => {
    const result = call<{ refused?: string }>("control", ["string", "string", "string", "string"],
      [control.action, control.argument ?? "", ...now()]);
    post({ type: "control", id, ...(result.refused ? { refused: result.refused } : {}) });
    reportState(); // show the effect at once
  });
}

// The page tells when its tab is hidden or shown again.
function visibility(hidden: boolean): void {
  if (!running || hidden === health.hidden) return;
  health.hidden = hidden;
  if (hidden) health.background.push({ from_ns: elapsedNs() });
  else {
    const span = health.background.at(-1);
    if (span && span.to_ns === undefined) span.to_ns = elapsedNs();
  }
}

// A REST GET to the public market-data host. HTTP errors (rate limits, regional blocks)
// are never retried blindly; a transport failure is a disconnect.
async function get(target: string): Promise<{ body: string; time: [string, string] } | undefined> {
  const mine = generation;
  requests ??= new AbortController();
  let response: Response;
  try {
    response = await fetch(`${restBase}${target}`, { signal: requests.signal });
  } catch (error) {
    if (mine === generation) reconnect(`REST transport: ${error instanceof Error ? error.message : String(error)}`);
    return undefined;
  }
  let body: string;
  try {
    body = await response.text();
  } catch (error) {
    if (mine === generation) reconnect(`REST transport: ${error instanceof Error ? error.message : String(error)}`);
    return undefined;
  }
  if (mine !== generation) return undefined;
  if (response.status !== 200)
    throw new Error(`REST HTTP ${response.status}; Retry-After='${response.headers.get("Retry-After") ?? ""}'; ${body.slice(0, 300)}`);
  return { body, time: now() };
}

function fetchSnapshot(next: Next): void {
  if (!next.snapshot) return;
  const { instrument, target } = next.snapshot;
  guard(async () => {
    const reply = await get(target);
    if (!reply) return;
    guard(() => fetchSnapshot(callWithText<Next>("snapshot", [instrument], reply.body, reply.time)));
  });
}

function connect(): void {
  call("connecting", ["string", "string"], now());
  const mine = generation;
  socket = new WebSocket(`${streamBase}${opened!.stream_target}`);
  socket.onmessage = ({ data }: MessageEvent<string>) => {
    if (mine !== generation) return;
    const time = now(); // first, before any work
    guard(() => {
      const next = callWithText<Next>("message", [], data, time);
      if (next.shutdown) reconnect("server_shutdown");
      else fetchSnapshot(next);
    });
  };
  socket.onclose = ({ code }) => {
    if (mine === generation) guard(() => reconnect(`WebSocket: closed (${code})`));
  };
  watchdog = setInterval(() => guard(() => {
    if (call<{ stale: boolean }>("stale", ["string"], [now()[1]]).stale) reconnect("stale_depth");
  }), 1000);
}

function reconnect(reason: string): void {
  cancelNetwork();
  const { delay } = call<{ delay: number }>("disconnected", ["string", "string", "string"], [reason, ...now()]);
  retry = setTimeout(() => guard(() => (hasMetadata ? connect() : fetchMetadata())), delay * 1000);
}

function fetchMetadata(): void {
  guard(async () => {
    const reply = await get(opened!.metadata_target);
    if (!reply) return;
    guard(() => {
      callWithText("metadata", [], reply.body, []);
      hasMetadata = true;
      connect();
    });
  });
}

// The planned end or the reader's "Finish now": every book is reset with "shutdown" and
// the engine returns the run's report.
function complete(): void {
  guard(() => {
    reportState();
    stopAll();
    const report = JSON.parse(engine!.ccall("tickforge_live_finish", "string", ["string", "string"], now())) as
      ReplayReport | CompareReport | { error: string };
    const name = closeRecording(); // with the footer the finish just recorded
    if ("error" in report) post({ type: "error", error: report.error, ...(name ? { recording: name } : {}) });
    else post({ type: "result", report: { ...report, inputs: { config: configInput!, ...(variantsInput ? { research: variantsInput } : {}) }, browser: structuredClone(health),
      ...(name ? { recording: name } : {}) },
      ...(name ? { recording: name } : {}) });
  });
}

async function describe(name: string, text: string): Promise<InputFile> {
  const bytes = new TextEncoder().encode(text);
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes));
  return { name, bytes: bytes.byteLength, sha256: Array.from(digest, (b) => b.toString(16).padStart(2, "0")).join("") };
}

interface Continued { complete_bytes: string; last_unix_ns: string; last_elapsed_ns: string }

// Rebuilds a run whose page went away from its recording (read in place), then returns
// where it stands; the recording is reopened for writing only after it was read.
async function rebuild(name: string): Promise<Continued> {
  const file = await (await (await recordingsDirectory()).getFileHandle(name)).getFile();
  engine!.FS.mkdir("/rec");
  engine!.FS.mount(engine!.FS.filesystems.WORKERFS, { blobs: [{ name: "recording.csv", data: file }] }, "/rec");
  try {
    return call<Continued>("continue", ["string"], ["/rec/recording.csv"]);
  } finally {
    engine!.FS.unmount("/rec");
  }
}

async function start(request: Extract<LiveRequest, { type: "start" }>): Promise<void> {
  const { default: createEngine } = (await import(/* @vite-ignore */ request.engineUrl)) as {
    default: () => Promise<EngineModule>;
  };
  engine = await createEngine();
  configInput = await describe("strategy.toml", request.config);
  variantsInput = request.variants ? await describe("variants.toml", request.variants) : undefined;
  engine.FS.writeFile("/live.toml", request.config);
  if (request.variants) engine.FS.writeFile("/variants.toml", request.variants);
  const continued = request.continueFrom;
  if (request.record && !continued) recording = await openRecording(request.symbols);
  running = true;
  seconds = request.seconds;
  origin = performance.now();
  opened = call<Opened>("open", ["string", "string", "number", "string"], ["/live.toml", request.symbols.join(","),
    request.record ? 1 : 0, request.variants ? "/variants.toml" : ""]);
  restBase = request.endpoints?.rest ?? `https://${opened.rest_host}`;
  streamBase = request.endpoints?.stream ?? `wss://${opened.stream_host}`;
  health = continued?.health ? { ...continued.health, hidden: request.hidden }
    : { hidden: request.hidden, background: [], late_max_ms: 0, stalls: 0, stalled_ms: 0 };
  if (continued) {
    // The same session goes on: its time continues from the last recorded event plus
    // the wall-clock time the page was away, so it never runs backwards.
    const rest = await rebuild(continued.recording);
    const away = BigInt(Date.now()) * 1_000_000n - BigInt(rest.last_unix_ns);
    base = BigInt(rest.last_elapsed_ns) + (away > 0n ? away : 0n);
    origin = performance.now();
    if (request.record) recording = await reopenRecording(continued.recording, Number(rest.complete_bytes));
    health.away = [...(health.away ?? []), { from_ns: rest.last_elapsed_ns, to_ns: String(base) }];
    call("reloaded", ["string", "string"], now());
  }
  if (request.hidden) health.background.push({ from_ns: elapsedNs() });
  post({ type: "started", ...(recording ? { recording: recording.name } : {}) });
  // The planned end is a moment on the wall clock; a run reopened after it ends now.
  deadline = setTimeout(complete, Math.max(0, request.deadlineUnixMs - Date.now()));
  // The page redraws a few times a second, never once per event.
  expected = performance.now() + reportEveryMs;
  reporter = setInterval(() => {
    measureTimer();
    guard(reportState);
  }, reportEveryMs);
  if (request.deadlineUnixMs > Date.now()) fetchMetadata();
}

self.onmessage = ({ data }: MessageEvent<LiveRequest>) => {
  if (data.type === "start") {
    start(data).catch((error: unknown) => {
      running = true;
      fail(error);
    });
  } else if (data.type === "stop") {
    complete();
  } else if (data.type === "visibility") {
    visibility(data.hidden);
  } else if (data.type === "control") {
    command(data.id, data.control);
  } else if (data.type === "show") {
    guard(() => {
      call("show", ["number"], [data.index]);
      reportState();
    });
  }
};
