/// <reference lib="webworker" />
// Recordings in the Origin Private File System: a "recordings" directory private to this
// site in this browser. Workers write through synchronous access handles, which every
// current browser offers to dedicated workers.

export const recordingsDirectory = () =>
  navigator.storage.getDirectory().then((root) => root.getDirectoryHandle("recordings", { create: true }));

async function exists(directory: FileSystemDirectoryHandle, name: string): Promise<boolean> {
  try {
    await directory.getFileHandle(name);
    return true;
  } catch {
    return false;
  }
}

// A name not used yet: "base.csv", then "base-2.csv", ...
export async function freeName(directory: FileSystemDirectoryHandle, base: string): Promise<string> {
  const stem = base.replace(/\.csv$/i, "").replace(/[^A-Za-z0-9._+-]/g, "_") || "recording";
  for (let n = 1; ; ++n) {
    const name = n === 1 ? `${stem}.csv` : `${stem}-${n}.csv`;
    if (!(await exists(directory, name))) return name;
  }
}

export interface RecordingFile {
  name: string;
  write(text: string): void;
  flush(): void;
  close(): void;
}

async function create(name: string): Promise<{ name: string; handle: FileSystemSyncAccessHandle }> {
  const directory = await recordingsDirectory();
  const free = await freeName(directory, name);
  const file = await directory.getFileHandle(free, { create: true });
  return { name: free, handle: await file.createSyncAccessHandle() };
}

function writer(name: string, handle: FileSystemSyncAccessHandle): RecordingFile {
  const encoder = new TextEncoder();
  let offset = handle.getSize();
  return {
    name,
    write(text) {
      const bytes = encoder.encode(text);
      const written = handle.write(bytes, { at: offset });
      if (written !== bytes.byteLength) throw new Error("Could not write the recording: the browser storage is full.");
      offset += written;
    },
    flush: () => handle.flush(),
    close: () => handle.close(),
  };
}

// A new recording for a live run, named after its start (UTC) and its markets.
export async function openRecording(symbols: string[]): Promise<RecordingFile> {
  const stamp = new Date().toISOString().slice(0, 19).replace("T", "_").replaceAll(":", "-");
  const { name, handle } = await create(`${stamp}_${symbols.join("+")}`);
  return writer(name, handle);
}

// Reopens a recording to continue it: what follows `bytes` (a row cut short when its
// page went away) is cut off, and writing goes on from there.
export async function reopenRecording(name: string, bytes: number): Promise<RecordingFile> {
  const file = await (await recordingsDirectory()).getFileHandle(name);
  const handle = await file.createSyncAccessHandle();
  handle.truncate(bytes);
  handle.flush();
  return writer(name, handle);
}

// Copies an uploaded file into the library in pieces, without holding it all in memory.
export async function storeRecording(name: string, blob: Blob): Promise<string> {
  const { name: free, handle } = await create(name);
  try {
    const reader = blob.stream().getReader();
    let offset = 0;
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      offset += handle.write(value, { at: offset });
    }
    handle.flush();
  } finally {
    handle.close();
  }
  return free;
}
