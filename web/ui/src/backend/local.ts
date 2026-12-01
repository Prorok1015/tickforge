// The engine in this browser: research runs in Web Workers (a parameter search over a
// pool of them), live runs in their own worker, and recordings in the Origin Private
// File System. Nothing leaves the browser except the public market data a live run
// reads from Binance (or from a local test exchange, see localEndpoints).
import { localEndpoints, type Endpoints, type LiveMessage, type LiveRequest, type Report, type RecordingsReply,
  type RecordingsRequest, type RunRequest, type WorkerMessage } from "../engine/protocol";
import { recordingsDirectory } from "../engine/opfs";
import { SearchPool } from "../engine/search-pool";
import type { Backend, LiveEvents, LiveJob, LiveRun, RecordingStore, ResearchEvents, ResearchJob, Task } from "./backend";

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

  live(job: LiveJob, events: LiveEvents): LiveRun {
    let endpoints: Endpoints | undefined;
    try {
      endpoints = this.endpoints();
    } catch (error) {
      queueMicrotask(() => events.failed(error instanceof Error ? error.message : String(error)));
      return { finish() {}, visibility() {}, abandon() {} };
    }
    const worker = new Worker(new URL("../engine/live-worker.ts", import.meta.url), { type: "module" });
    let over = false;
    const end = () => {
      over = true;
      worker.terminate();
    };
    worker.onmessage = ({ data: message }: MessageEvent<LiveMessage>) => {
      if (over) return;
      if (message.type === "state") return events.state(message.state, message.elapsed, message.seconds, message.browser);
      end();
      if (message.type === "error") events.failed(message.error, message.recording);
      else events.finished(message.report, message.recording);
    };
    worker.onerror = (event) => {
      if (over) return;
      end();
      events.failed(event.message || "Could not start the live worker.");
    };
    const request: LiveRequest = { type: "start", engineUrl: this.options.engineUrl(), ...job,
      ...(endpoints ? { endpoints } : {}) };
    worker.postMessage(request);
    const send = (message: LiveRequest) => { if (!over) worker.postMessage(message); };
    return {
      finish: () => send({ type: "stop" }),
      visibility: (hidden) => send({ type: "visibility", hidden }),
      abandon: end,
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
