/// <reference lib="webworker" />
// Runs one research call in the engine: a replay, a comparison, or a step of a parameter
// search split over several such workers (engine/search-pool.ts). Recordings are read in
// place through Emscripten's WORKERFS, never copied into memory, and the engine hashes
// them for the report's provenance while reading them in pieces.
import type { InputFile, Inputs, RunReply, RunRequest, WorkerMessage } from "./protocol";

interface EngineModule {
  FS: {
    writeFile(path: string, data: string | Uint8Array): void;
    mkdir(path: string): void;
    mount(type: unknown, options: { blobs: { name: string; data: Blob }[] }, path: string): void;
    filesystems: { WORKERFS: unknown };
  };
  ccall(name: string, returnType: "string", argTypes: string[], args: (string | number)[]): string;
}

declare const self: DedicatedWorkerGlobalScope;

// The engine module is built by CMake with Emscripten and served as a public asset, so
// it is loaded at run time rather than bundled. The page resolves its URL, because the
// worker itself lives in a different directory once bundled.
async function loadEngine(url: string): Promise<EngineModule> {
  const { default: createEngine } = (await import(/* @vite-ignore */ url)) as {
    default: () => Promise<EngineModule>;
  };
  return createEngine();
}

async function describeText(name: string, text: string): Promise<InputFile> {
  const bytes = new TextEncoder().encode(text);
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes));
  return { name, bytes: bytes.byteLength, sha256: Array.from(digest, (b) => b.toString(16).padStart(2, "0")).join("") };
}

function describeFile(engine: EngineModule, name: string, path: string, blob: Blob): InputFile {
  const sha256 = engine.ccall("tickforge_sha256_file", "string", ["string"], [path]);
  if (!sha256) throw new Error(`Could not read ${name}.`);
  return { name, bytes: blob.size, sha256 };
}

// Progress messages are posted by the engine itself while a call runs (web/engine/progress.hpp).
function post(message: WorkerMessage): void {
  self.postMessage(message);
}

self.onmessage = async ({ data }: MessageEvent<RunRequest>) => {
  const { engineUrl, mode, recording, recordingName, config, researchConfig, holdout, holdoutName, step } = data;
  try {
    const engine = await loadEngine(engineUrl);
    const blobs = [{ name: "recording.csv", data: recording }];
    if (holdout) blobs.push({ name: "test.csv", data: holdout });
    engine.FS.mkdir("/in");
    engine.FS.mount(engine.FS.filesystems.WORKERFS, { blobs }, "/in");
    engine.FS.writeFile("/strategy.toml", config);
    if (mode !== "replay") engine.FS.writeFile("/research.toml", researchConfig);
    const train = "/in/recording.csv", test = "/in/test.csv";
    const call = (name: string, args: (string | number)[]) =>
      JSON.parse(engine.ccall(name, "string", args.map((arg) => typeof arg === "number" ? "number" : "string"), args)) as
        RunReply & Record<string, unknown>;

    // A step of a split search returns its own JSON, not a report.
    if (step && step.kind !== "finish") {
      if (mode === "optimize" && !holdout) throw new Error("Choose a separate held-out test recording.");
      const result = step.kind === "check"
        ? call("tickforge_optimize_check", [train, test, "/research.toml"])
        : call("tickforge_optimize_train", [train, "/strategy.toml", "/research.toml", step.shard, step.shards]);
      if ("error" in result) post({ type: "error", error: String(result.error) });
      else post({ type: "step", result });
      return;
    }

    let reply: RunReply;
    if (mode === "replay") reply = call("tickforge_replay", [train, "/strategy.toml"]);
    else if (mode === "compare") reply = call("tickforge_compare", [train, "/strategy.toml", "/research.toml"]);
    else {
      if (!holdout) throw new Error("Choose a separate held-out test recording.");
      if (step?.kind === "finish") {
        engine.FS.writeFile("/trained.json", step.trained);
        reply = call("tickforge_optimize_finish", [train, test, "/strategy.toml", "/research.toml", "/trained.json"]);
      } else {
        reply = call("tickforge_optimize", [train, test, "/strategy.toml", "/research.toml"]);
      }
    }
    if ("error" in reply) {
      post({ type: "error", error: reply.error });
      return;
    }
    const inputs: Inputs = {
      recording: describeFile(engine, recordingName, train, recording),
      config: await describeText("strategy.toml", config),
    };
    if (mode !== "replay")
      inputs.research = await describeText(mode === "compare" ? "assumptions.toml" : "search.toml", researchConfig);
    if (mode === "optimize" && holdout) inputs.holdout = describeFile(engine, holdoutName ?? "holdout.csv", test, holdout);
    post({ type: "result", report: { ...reply, inputs } });
  } catch (error) {
    post({ type: "error", error: error instanceof Error ? error.message : String(error) });
  }
};
