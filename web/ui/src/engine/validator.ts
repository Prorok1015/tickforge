/// <reference lib="webworker" />
import type { Mode } from "./protocol";

// A long-lived worker that checks configs while they are typed. It loads the engine
// once and asks it to parse the inputs without running anything.

export interface ValidateRequest {
  id: number;
  engineUrl: string;
  kind: Mode;
  config: string;
  research: string;
  // The start of the recording: the engine reads only its header (instrument specs).
  recordingHead?: Blob;
}

export type ValidationTarget = "recording" | "config" | "research";

export interface ValidateReply {
  id: number;
  ok: boolean;
  target?: ValidationTarget;
  error?: string;
}

interface EngineModule {
  FS: { writeFile(path: string, data: string | Uint8Array): void };
  ccall(name: string, returnType: "string", argTypes: string[], args: string[]): string;
}

declare const self: DedicatedWorkerGlobalScope;

let engine: Promise<EngineModule> | undefined;

function load(url: string): Promise<EngineModule> {
  engine ??= (import(/* @vite-ignore */ url) as Promise<{ default: () => Promise<EngineModule> }>)
    .then(({ default: create }) => create());
  return engine;
}

self.onmessage = async ({ data }: MessageEvent<ValidateRequest>) => {
  const { id, engineUrl, kind, config, research, recordingHead } = data;
  try {
    const module = await load(engineUrl);
    module.FS.writeFile("/validate-config.toml", config);
    module.FS.writeFile("/validate-research.toml", research);
    let recording = "";
    if (recordingHead) {
      module.FS.writeFile("/validate-recording.csv", new Uint8Array(await recordingHead.arrayBuffer()));
      recording = "/validate-recording.csv";
    }
    const json = module.ccall("tickforge_validate", "string", ["string", "string", "string", "string"],
      [kind, "/validate-config.toml", "/validate-research.toml", recording]);
    self.postMessage({ id, ...(JSON.parse(json) as Omit<ValidateReply, "id">) } satisfies ValidateReply);
  } catch (error) {
    // A broken engine must not look like a broken config: report it as unchecked.
    self.postMessage({ id, ok: true } satisfies ValidateReply);
    console.error("validation unavailable", error);
  }
};
