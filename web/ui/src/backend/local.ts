// The engine in this browser: research runs in Web Workers (a parameter search over a
// pool of them), live runs in their own worker, and recordings in the Origin Private
// File System. Nothing leaves the browser except the public market data a live run
// reads from Binance (or from a local test exchange, see localEndpoints).
import { localEndpoints, type Endpoints, type LiveMessage, type LiveRequest, type Report, type RecordingsReply,
  type RecordingsRequest, type RunRequest, type WorkerMessage } from "../engine/protocol";
import { recordingsDirectory } from "../engine/opfs";
import { SearchPool } from "../engine/search-pool";
import type { BrowserHealth } from "../engine/protocol";
import type { Backend, LiveEvents, LiveJob, LiveRun, PendingLive, RecordingStore, ResearchEvents, ResearchJob,
  Task } from "./backend";

// The live run of this browser, kept while it goes on so a reloaded or reopened page
// can pick it up. One run at a time: the tab running it holds a Web Lock, which the
// browser releases when the tab goes away.
const activeKey = "tickforge.live.active";
const lockName = "tickforge-live";

interface Active {
  job: LiveJob;
  startedUnixMs: number;
  deadlineUnixMs: number;
  recording?: string;
  health?: BrowserHealth;
}

function readActive(): Active | undefined {
  try {
    const text = localStorage.getItem(activeKey);
    return text ? JSON.parse(text) as Active : undefined;
  } catch {
    return undefined;
  }
}

function writeActive(active: Active | undefined): void {
  try {
    if (active) localStorage.setItem(activeKey, JSON.stringify(active));
    else localStorage.removeItem(activeKey);
  } catch {
    // Storage blocked: the run goes on, but a reload cannot pick it up.
  }
}

// Holds the lock until `release` is called; false when another tab has it.
function takeLock(): Promise<{ release(): void } | undefined> {
  if (!("locks" in navigator)) return Promise.resolve({ release() {} });
  return new Promise((resolve) => {
    void navigator.locks.request(lockName, { ifAvailable: true }, (lock) => {
      if (!lock) {
        resolve(undefined);
        return undefined;
      }
      return new Promise<void>((release) => resolve({ release: () => release() }));
    });
  });
}

// A request to the recordings worker as written here; the id and engine URL are added.
type Ask = RecordingsRequest extends infer R ? R extends unknown ? Omit<R, "id" | "engineUrl"> : never : never;

export interface LocalOptions {
  engineUrl(): string; // tickforge-research.mjs, resolved against the page
  search: string;      // the page's query: ?feed= selects a local test exchange
}

export class LocalBackend implements Backend {
  readonly id = "local";
  readonly title = "This browser";
  readonly recordings: RecordingStore;

  constructor(private options: LocalOptions) {
    this.recordings = new LocalRecordings(options.engineUrl);
  }

  // Throws for a ?feed= that is not a local address.
  private endpoints(): Endpoints | undefined {
    return localEndpoints(this.options.search);
  }

  liveSource(): string {
    try {
      const endpoints = this.endpoints();
      return endpoints ? `the local test exchange ${endpoints.rest}` : "the public Binance stream";
    } catch {
      return "the public Binance stream";
    }
  }

  research(job: ResearchJob, events: ResearchEvents): Task<Report> {
    const request: RunRequest = { engineUrl: this.options.engineUrl(), ...job };
    if (job.mode === "optimize") {
      // Split over several workers, as `optimize --threads` does natively.
      const pool = new SearchPool();
      let note = "";
      return {
        result: pool.run(request, {
          progress: (phase, done, total) => events.progress(phase, done, total, phase === "train" ? note : ""),
          workers: (count) => { note = count > 1 ? ` · ${count} workers` : ""; },
        }),
        cancel: () => pool.stop(),
      };
    }
    const worker = new Worker(new URL("../engine/worker.ts", import.meta.url), { type: "module" });
    const result = new Promise<Report>((resolve, reject) => {
      worker.onmessage = ({ data }: MessageEvent<WorkerMessage>) => {
        if (data.type === "progress") events.progress(data.phase, data.done, data.total, "");
        else if (data.type === "error") reject(new Error(data.error));
        else if (data.type === "result") resolve(data.report);
      };
      worker.onerror = (event) => reject(new Error(event.message || "Could not start the replay worker."));
      worker.postMessage(request);
    });
    const end = () => worker.terminate();
    result.then(end, end);
    return { result, cancel: end };
  }

  async pendingLive(): Promise<PendingLive | undefined> {
    const active = readActive();
    if (!active) return undefined;
    let elsewhere = false;
    if ("locks" in navigator) {
      const state = await navigator.locks.query();
      elsewhere = (state.held ?? []).some((lock) => lock.name === lockName);
    }
    return { job: active.job, startedUnixMs: active.startedUnixMs, deadlineUnixMs: active.deadlineUnixMs,
      ...(active.recording ? { recording: active.recording } : {}), elsewhere };
  }

  forgetLive(): void {
    writeActive(undefined);
  }

  live(job: LiveJob, events: LiveEvents, continuing = false): LiveRun {
    let worker: Worker | undefined;
    let lock: { release(): void } | undefined;
    let over = false;
    let hidden = job.hidden;
    let active: Active | undefined;
    let savedHealth = 0;
    let nextControl = 0;
    const controls = new Map<number, (refused: string | undefined) => void>();
    // `keep`: the run goes on without this page (it was closed or reloaded), so its
    // description stays for the next page to pick it up.
    const end = (keep: boolean) => {
      if (over) return;
      over = true;
      for (const settle of controls.values()) settle("the session ended");
      controls.clear();
      worker?.terminate();
      lock?.release();
      if (!keep) writeActive(undefined);
    };
    const fail = (error: unknown, recording?: string) => {
      if (over) return;
      end(false);
      events.failed(error instanceof Error ? error.message : String(error), recording);
    };
    const begin = async () => {
      const endpoints = this.endpoints();
      lock = await takeLock();
      if (!lock) throw new Error("A live session is already running in another tab of this browser.");
      if (over) return lock.release();
      const pending = continuing ? readActive() : undefined;
      if (continuing && !pending?.recording) throw new Error("The previous session was not recorded, so it cannot be continued.");
      active = pending ?? { job, startedUnixMs: Date.now(), deadlineUnixMs: Date.now() + job.seconds * 1000 };
      writeActive(active);
      worker = new Worker(new URL("../engine/live-worker.ts", import.meta.url), { type: "module" });
      worker.onmessage = ({ data: message }: MessageEvent<LiveMessage>) => {
        if (over) return;
        if (message.type === "control") {
          controls.get(message.id)?.(message.refused);
          controls.delete(message.id);
          return;
        }
        if (message.type === "started") {
          if (message.recording && active) writeActive(active = { ...active, recording: message.recording });
          events.started?.(message.recording);
          return;
        }
        if (message.type === "state") {
          // The page's health goes with the run, so a page that picks it up keeps it.
          if (active && performance.now() - savedHealth > 5000) {
            writeActive(active = { ...active, health: message.browser });
            savedHealth = performance.now();
          }
          return events.state(message.state, message.elapsed, message.seconds, message.browser);
        }
        end(false);
        if (message.type === "error") events.failed(message.error, message.recording);
        else events.finished(message.report, message.recording);
      };
      worker.onerror = (event) => fail(event.message || "Could not start the live worker.");
      const request: LiveRequest = { type: "start", engineUrl: this.options.engineUrl(), ...active.job, hidden,
        deadlineUnixMs: active.deadlineUnixMs, ...(endpoints ? { endpoints } : {}),
        ...(pending?.recording ? { continueFrom: { recording: pending.recording,
          ...(pending.health ? { health: pending.health } : {}) } } : {}) };
      worker.postMessage(request);
    };
    begin().catch((error: unknown) => fail(error));
    const send = (message: LiveRequest) => { if (!over) worker?.postMessage(message); };
    return {
      control: (control) => new Promise((resolve) => {
        if (over || !worker) return resolve("the session is not running");
        const id = ++nextControl;
        controls.set(id, resolve);
        worker.postMessage({ type: "control", id, control } satisfies LiveRequest);
      }),
      finish: () => send({ type: "stop" }),
      visibility: (value) => {
        hidden = value;
        send({ type: "visibility", hidden: value });
      },
      show: (index) => send({ type: "show", index }),
      abandon: () => end(true),
    };
  }
}

// Recordings in OPFS, listed with the engine's summaries by a long-lived worker.
class LocalRecordings implements RecordingStore {
  private worker: Worker | undefined;
  private next = 0;
  private pending = new Map<number, (reply: RecordingsReply) => void>();

  constructor(private engineUrl: () => string) {}

  available(): boolean {
    return "storage" in navigator && typeof navigator.storage.getDirectory === "function";
  }

  private ask(request: Ask): Promise<RecordingsReply> {
    this.worker ??= Object.assign(
      new Worker(new URL("../engine/recordings-worker.ts", import.meta.url), { type: "module" }), {
        onmessage: ({ data }: MessageEvent<RecordingsReply>) => {
          this.pending.get(data.id)?.(data);
          this.pending.delete(data.id);
        },
      });
    const id = ++this.next;
    return new Promise((resolve, reject) => {
      this.pending.set(id, (reply) => reply.error ? reject(new Error(reply.error)) : resolve(reply));
      this.worker!.postMessage({ ...request, id, engineUrl: this.engineUrl() } as RecordingsRequest);
    });
  }

  async list() {
    return (await this.ask({ type: "list" })).entries ?? [];
  }

  async add(name: string, file: Blob) {
    return (await this.ask({ type: "upload", name, file })).stored ?? name;
  }

  async remove(name: string) {
    await this.ask({ type: "delete", name });
  }

  async file(name: string) {
    return (await (await recordingsDirectory()).getFileHandle(name)).getFile();
  }
}
