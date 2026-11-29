/// <reference lib="webworker" />
import type { InputFile, Inputs, RunReply, RunRequest, WorkerMessage } from "./protocol";

interface EngineModule {
  FS: { writeFile(path: string, data: string | Uint8Array): void };
  ccall(name: string, returnType: "string", argTypes: string[], args: string[]): string;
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

async function describe(name: string, bytes: Uint8Array<ArrayBuffer>): Promise<InputFile> {
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes));
  return { name, bytes: bytes.byteLength, sha256: Array.from(digest, (b) => b.toString(16).padStart(2, "0")).join("") };
}

// Progress messages are posted by the engine itself while a call runs (web/engine/progress.hpp).
function post(message: WorkerMessage): void {
  self.postMessage(message);
}

self.onmessage = async ({ data }: MessageEvent<RunRequest>) => {
  const { engineUrl, mode, recording, recordingName, config, researchConfig, holdout, holdoutName } = data;
  try {
    const engine = await loadEngine(engineUrl);
    const encoder = new TextEncoder();
    const recordingBytes = new Uint8Array(await recording.arrayBuffer());
    const inputs: Inputs = {
      recording: await describe(recordingName, recordingBytes),
      config: await describe("strategy.toml", encoder.encode(config)),
    };
    engine.FS.writeFile("/recording.csv", recordingBytes);
    engine.FS.writeFile("/strategy.toml", config);
    const files = ["/recording.csv", "/strategy.toml"];
    if (mode !== "replay") {
      engine.FS.writeFile("/research.toml", researchConfig);
      files.push("/research.toml");
      inputs.research = await describe(mode === "compare" ? "assumptions.toml" : "search.toml",
                                       encoder.encode(researchConfig));
    }
    if (mode === "optimize") {
      if (!holdout) throw new Error("Choose a separate held-out test recording.");
      const holdoutBytes = new Uint8Array(await holdout.arrayBuffer());
      engine.FS.writeFile("/test.csv", holdoutBytes);
      files.splice(1, 0, "/test.csv");
      inputs.holdout = await describe(holdoutName ?? "holdout.csv", holdoutBytes);
    }
    const json = engine.ccall(`tickforge_${mode}`, "string", files.map(() => "string"), files);
    const reply = JSON.parse(json) as RunReply;
    post("error" in reply ? { type: "error", error: reply.error } : { type: "result", report: { ...reply, inputs } });
  } catch (error) {
    post({ type: "error", error: error instanceof Error ? error.message : String(error) });
  }
};
