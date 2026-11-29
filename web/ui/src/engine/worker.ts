/// <reference lib="webworker" />
import type { RunReply, RunRequest } from "./protocol";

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

self.onmessage = async ({ data }: MessageEvent<RunRequest>) => {
  const { engineUrl, mode, recording, config, researchConfig, holdout } = data;
  try {
    const engine = await loadEngine(engineUrl);
    engine.FS.writeFile("/recording.csv", new Uint8Array(await recording.arrayBuffer()));
    engine.FS.writeFile("/strategy.toml", config);
    const files = ["/recording.csv", "/strategy.toml"];
    if (mode !== "replay") {
      engine.FS.writeFile("/research.toml", researchConfig);
      files.push("/research.toml");
    }
    if (mode === "optimize") {
      if (!holdout) throw new Error("Choose a separate held-out test recording.");
      engine.FS.writeFile("/test.csv", new Uint8Array(await holdout.arrayBuffer()));
      files.splice(1, 0, "/test.csv");
    }
    const json = engine.ccall(`tickforge_${mode}`, "string", files.map(() => "string"), files);
    self.postMessage(JSON.parse(json) as RunReply);
  } catch (error) {
    self.postMessage({ error: error instanceof Error ? error.message : String(error) } satisfies RunReply);
  }
};
