/// <reference lib="webworker" />
// The browser driver of a live paper-trading run. It owns what only a browser can do:
// the WebSocket and fetch connections to Binance's public market-data hosts, the
// clocks, and the timers. Every received text goes to the engine (web/engine/live.cpp)
// with the time it arrived; the engine's FeedCore — the same C++ as the native `live`
// command — numbers the events, synchronizes the books, and decides which snapshot to
// fetch, when the feed is stale, and how long to wait before reconnecting. This file
// only carries those decisions out.
import type { InputFile, LiveMessage, LiveRequest, LiveState, ReplayReport } from "./protocol";

interface EngineModule {
  FS: { writeFile(path: string, data: string | Uint8Array): void };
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
let origin = 0;              // performance.now() when the run started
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

function post(message: LiveMessage): void {
  self.postMessage(message);
}

// Times as decimal nanoseconds: the wall clock labels events; the monotonic clock since
// the start is the session's time, as with the native steady_clock.
function now(): [string, string] {
  const elapsed = performance.now() - origin;
  return [String(BigInt(Date.now()) * 1_000_000n), String(Math.round(elapsed * 1_000_000))];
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

function fail(error: unknown): void {
  if (!running) return;
  stopAll();
  engine?.ccall("tickforge_live_close", null, [], []);
  post({ type: "error", error: error instanceof Error ? error.message : String(error) });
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

function reportState(): void {
  if (!running) return;
  const state = call<LiveState>("state", [], []);
  post({ type: "state", state, elapsed: (performance.now() - origin) / 1000, seconds });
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
      ReplayReport | { error: string };
    if ("error" in report) post({ type: "error", error: report.error });
    else post({ type: "result", report: { ...report, inputs: { config: configInput! } } });
  });
}

async function describe(name: string, text: string): Promise<InputFile> {
  const bytes = new TextEncoder().encode(text);
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes));
  return { name, bytes: bytes.byteLength, sha256: Array.from(digest, (b) => b.toString(16).padStart(2, "0")).join("") };
}

async function start(request: Extract<LiveRequest, { type: "start" }>): Promise<void> {
  const { default: createEngine } = (await import(/* @vite-ignore */ request.engineUrl)) as {
    default: () => Promise<EngineModule>;
  };
  engine = await createEngine();
  configInput = await describe("strategy.toml", request.config);
  engine.FS.writeFile("/live.toml", request.config);
  running = true;
  seconds = request.seconds;
  origin = performance.now();
  opened = call<Opened>("open", ["string", "string"], ["/live.toml", request.symbols.join(",")]);
  restBase = request.endpoints?.rest ?? `https://${opened.rest_host}`;
  streamBase = request.endpoints?.stream ?? `wss://${opened.stream_host}`;
  deadline = setTimeout(complete, seconds * 1000);
  // The page redraws a few times a second, never once per event.
  reporter = setInterval(() => guard(reportState), 250);
  fetchMetadata();
}

self.onmessage = ({ data }: MessageEvent<LiveRequest>) => {
  if (data.type === "start") {
    start(data).catch((error: unknown) => {
      running = true;
      fail(error);
    });
  } else if (data.type === "stop") {
    complete();
  }
};
