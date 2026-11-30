// A parameter search split over several engine workers, like `tickforge optimize
// --threads N` natively. One worker checks the recordings and tells the grid size; each
// worker then trains its shard of the grid in one pass over the training recording
// (read in place, so the recording is never copied per worker); finally one worker ranks
// every result and tests the leaders. The report is the one a single worker gives:
// candidates are ranked by the engine, from the same results, in candidate order.
import type { Report, RunRequest, WorkerMessage } from "./protocol";

export interface PoolCallbacks {
  progress(phase: "train" | "test", done: number, total: number): void;
  workers(count: number): void; // how many train in parallel
}

// Leaves a core for the page; eight is plenty for a browser tab's memory.
export function poolSize(candidates: number): number {
  const cores = typeof navigator !== "undefined" && navigator.hardwareConcurrency ? navigator.hardwareConcurrency : 2;
  return Math.max(1, Math.min(8, cores - 1, candidates));
}

export class SearchPool {
  private workers: Worker[] = [];

  private spawn(): Worker {
    const worker = new Worker(new URL("./worker.ts", import.meta.url), { type: "module" });
    this.workers.push(worker);
    return worker;
  }

  // One call on one worker; progress messages go to `onProgress`.
  private ask(worker: Worker, request: RunRequest, onProgress?: (done: number, total: number) => void):
    Promise<Extract<WorkerMessage, { type: "step" | "result" }>> {
    return new Promise((resolve, reject) => {
      worker.onmessage = ({ data }: MessageEvent<WorkerMessage>) => {
        if (data.type === "progress") onProgress?.(data.done, data.total);
        else if (data.type === "error") reject(new Error(data.error));
        else resolve(data);
      };
      worker.onerror = (event) => reject(new Error(event.message || "A search worker failed."));
      worker.postMessage(request);
    });
  }

  async run(request: RunRequest, callbacks: PoolCallbacks): Promise<Report> {
    const first = this.spawn();
    const checked = await this.ask(first, { ...request, step: { kind: "check" } });
    const candidates = Number(checked.type === "step" ? checked.result.candidate_count : 0);
    const shards = poolSize(candidates);
    callbacks.workers(shards);
    const done = new Array<number>(shards).fill(0);
    const total = new Array<number>(shards).fill(0);
    const trained = await Promise.all(Array.from({ length: shards }, (_, shard) =>
      this.ask(shard === 0 ? first : this.spawn(), { ...request, step: { kind: "train", shard, shards } },
        (read, size) => {
          done[shard] = read;
          total[shard] = size;
          callbacks.progress("train", done.reduce((a, b) => a + b, 0), total.reduce((a, b) => a + b, 0));
        })));
    const results = trained.map((reply) => reply.type === "step" ? reply.result : {});
    for (const worker of this.workers.slice(1)) worker.terminate();
    this.workers = [first];
    const finished = await this.ask(first, { ...request, step: { kind: "finish", trained: JSON.stringify(results) } },
      (read, size) => callbacks.progress("test", read, size));
    if (finished.type !== "result") throw new Error("The search did not return a report.");
    return finished.report;
  }

  stop(): void {
    for (const worker of this.workers) worker.terminate();
    this.workers = [];
  }
}
