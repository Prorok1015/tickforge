/// <reference lib="webworker" />
// The recordings library's worker: lists the recordings kept in this browser (OPFS) with
// the engine's summary of each, stores uploads, and deletes. The engine reads a
// recording in place through WORKERFS, so even a large file is not copied into memory.
import { recordingsDirectory, storeRecording } from "./opfs";
import type { RecordingEntry, RecordingSummary, RecordingsReply, RecordingsRequest } from "./protocol";

interface EngineModule {
  FS: {
    mkdir(path: string): void;
    mount(type: unknown, options: { blobs: { name: string; data: Blob }[] }, path: string): void;
    unmount(path: string): void;
    filesystems: { WORKERFS: unknown };
  };
  ccall(name: string, returnType: "string", argTypes: string[], args: string[]): string;
}

declare const self: DedicatedWorkerGlobalScope;

let engine: Promise<EngineModule> | undefined;
const summaries = new Map<string, RecordingSummary>(); // by name, size, and modification time

async function loadEngine(url: string): Promise<EngineModule> {
  const { default: createEngine } = (await import(/* @vite-ignore */ url)) as { default: () => Promise<EngineModule> };
  const module = await createEngine();
  module.FS.mkdir("/opfs");
  return module;
}

function summarize(module: EngineModule, file: File): RecordingSummary {
  module.FS.mount(module.FS.filesystems.WORKERFS, { blobs: [{ name: "recording.csv", data: file }] }, "/opfs");
  try {
    return JSON.parse(module.ccall("tickforge_recording_summary", "string", ["string"], ["/opfs/recording.csv"])) as
      RecordingSummary;
  } finally {
    module.FS.unmount("/opfs");
  }
}

async function list(engineUrl: string): Promise<RecordingEntry[]> {
  const directory = await recordingsDirectory();
  const entries: RecordingEntry[] = [];
  for await (const handle of directory.values()) {
    if (handle.kind !== "file") continue;
    let file: File;
    try {
      file = await (handle as FileSystemFileHandle).getFile();
    } catch {
      // A live run is writing it right now (its access handle is exclusive).
      entries.push({ name: handle.name, bytes: 0, modified: 0, busy: true });
      continue;
    }
    const key = `${handle.name}|${file.size}|${file.lastModified}`;
    let summary = summaries.get(key);
    if (!summary) {
      engine ??= loadEngine(engineUrl);
      summary = summarize(await engine, file);
      summaries.set(key, summary);
    }
    entries.push({ name: handle.name, bytes: file.size, modified: file.lastModified, summary });
  }
  // Newest first.
  return entries.sort((a, b) => b.modified - a.modified || b.name.localeCompare(a.name));
}

self.onmessage = async ({ data }: MessageEvent<RecordingsRequest>) => {
  const reply = (message: Omit<RecordingsReply, "id">) => self.postMessage({ id: data.id, ...message });
  try {
    if (data.type === "upload") reply({ stored: await storeRecording(data.name, data.file) });
    else if (data.type === "delete") await (await recordingsDirectory()).removeEntry(data.name);
    if (data.type !== "upload") reply({ entries: await list(data.engineUrl) });
  } catch (error) {
    reply({ error: error instanceof Error ? error.message : String(error) });
  }
};
