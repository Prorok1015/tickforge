// The Recordings section: recordings kept in this browser (OPFS), with the engine's
// summary of each. A complete recording opens in Research for replay; an incomplete one
// (no footer: the tab closed during its run) can be downloaded or deleted, not replayed.
import { recordingsDirectory } from "./engine/opfs";
import type { RecordingEntry, RecordingsReply, RecordingsRequest } from "./engine/protocol";

// A request as the page writes it; the id and the engine URL are added here.
type Ask = RecordingsRequest extends infer R ? R extends unknown ? Omit<R, "id" | "engineUrl"> : never : never;

export interface RecordingsHooks {
  engineUrl(): string;
  replay(file: File, name: string): void; // opens it in Research
}

function byId<T extends HTMLElement = HTMLElement>(id: string): T {
  const element = document.getElementById(id);
  if (!element) throw new Error(`Missing #${id}`);
  return element as T;
}

function bytes(count: number): string {
  if (count < 1024) return `${count} B`;
  const units = ["KiB", "MiB", "GiB"];
  let value = count / 1024, unit = 0;
  while (value >= 1024 && unit < units.length - 1) {
    value /= 1024;
    ++unit;
  }
  return `${value.toFixed(value < 10 ? 1 : 0)} ${units[unit]}`;
}

function duration(ns: string | undefined): string {
  if (ns === undefined) return "–";
  const seconds = Number(BigInt(ns) / 1_000_000_000n);
  const h = Math.floor(seconds / 3600), m = Math.floor(seconds / 60) % 60, s = seconds % 60;
  return h ? `${h} h ${m} min` : m ? `${m} min ${s} s` : `${s} s`;
}

export function initRecordings(hooks: RecordingsHooks): { refresh(): void } {
  const list = byId("recordings");
  const empty = byId("recordings-empty");
  const status = byId("recordings-status");
  let worker: Worker | undefined;
  let next = 0;
  const pending = new Map<number, (reply: RecordingsReply) => void>();

  const ask = (request: Ask): Promise<RecordingsReply> => {
    worker ??= Object.assign(new Worker(new URL("./engine/recordings-worker.ts", import.meta.url), { type: "module" }), {
      onmessage: ({ data }: MessageEvent<RecordingsReply>) => {
        pending.get(data.id)?.(data);
        pending.delete(data.id);
      },
    });
    const id = ++next;
    return new Promise((resolve) => {
      pending.set(id, resolve);
      worker!.postMessage({ ...request, id, engineUrl: hooks.engineUrl() } as RecordingsRequest);
    });
  };

  const show = (reply: RecordingsReply) => {
    if (reply.error) status.textContent = reply.error;
    if (reply.entries) render(reply.entries);
  };

  async function file(name: string): Promise<File> {
    return (await (await recordingsDirectory()).getFileHandle(name)).getFile();
  }

  function item(entry: RecordingEntry): HTMLElement {
    const node = document.createElement("li");
    node.className = "panel";
    node.dataset.name = entry.name;
    const title = document.createElement("h2");
    title.textContent = entry.name;
    const facts = document.createElement("p");
    const summary = entry.summary;
    const badge = document.createElement("span");
    if (entry.busy) {
      badge.textContent = "recording now";
      badge.className = "tone-accent";
      facts.append(badge);
    } else if (!summary || summary.error) {
      badge.textContent = `not a readable recording${summary?.error ? `: ${summary.error}` : ""}`;
      badge.className = "tone-bad";
      facts.append(badge);
    } else {
      badge.textContent = summary.complete ? "complete" : "incomplete";
      badge.className = summary.complete ? "tone-good" : "tone-warn";
      if (!summary.complete) badge.title = summary.problem ?? "";
      const start = summary.start_unix_ns ? new Date(Number(BigInt(summary.start_unix_ns) / 1_000_000n)).toLocaleString() : "–";
      facts.append(badge, ` · ${summary.symbols?.join(", ") ?? "?"} · started ${start} · ${duration(summary.duration_ns)}` +
        ` · ${summary.events} events (${summary.trades} trades) · ${summary.interruptions ?? 0} gap(s)` +
        ` · ${bytes(entry.bytes)} · format v${summary.version}`);
    }
    // Stretches without a trusted book, as session time since the recording's start.
    const gaps = document.createElement("p");
    gaps.className = "hint";
    if (summary?.gaps?.length) {
      const clock = (ns: string) => {
        const s = Number(BigInt(ns) / 1_000_000_000n);
        return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, "0")}`;
      };
      const shown = summary.gaps.slice(0, 5).map((gap) =>
        `${gap.symbol} ${clock(gap.from_ns)}–${gap.to_ns ? clock(gap.to_ns) : "end"} (${gap.reason.replaceAll("_", " ")})`);
      const more = (summary.interruptions ?? 0) - shown.length;
      gaps.textContent = `Gaps without a trusted book: ${shown.join(", ")}${more > 0 ? `, and ${more} more` : ""}. ` +
        "Replays and charts leave them blank.";
    }
    const hint = document.createElement("p");
    hint.className = "hint";
    if (summary && !summary.error && !summary.complete)
      hint.textContent = "The run ended before the recording was finished (the tab closed or the run failed). " +
        "It can be downloaded, but replay needs a complete recording.";
    const actions = document.createElement("div");
    actions.className = "history-actions";
    const button = (label: string, run: () => void | Promise<void>, enabled = true) => {
      const b = document.createElement("button");
      b.type = "button";
      b.textContent = label;
      b.disabled = !enabled || !!entry.busy;
      b.addEventListener("click", () => void Promise.resolve(run()).catch((error: unknown) => {
        status.textContent = error instanceof Error ? error.message : String(error);
      }));
      actions.append(b);
    };
    const replayable = !!summary && !summary.error && !!summary.complete;
    button("Replay in Research", async () => hooks.replay(await file(entry.name), entry.name), replayable);
    button("Download", async () => {
      const url = URL.createObjectURL(await file(entry.name));
      const link = document.createElement("a");
      link.href = url;
      link.download = entry.name;
      link.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    });
    button("Delete", async () => {
      if (!confirm(`Delete ${entry.name} from this browser?`)) return;
      show(await ask({ type: "delete", name: entry.name }));
    });
    actions.lastElementChild?.classList.add("secondary");
    node.append(title, facts, ...(gaps.textContent ? [gaps] : []), ...(hint.textContent ? [hint] : []), actions);
    return node;
  }

  function render(entries: RecordingEntry[]): void {
    empty.hidden = entries.length > 0;
    list.replaceChildren(...entries.map(item));
  }

  const refresh = () => {
    if (!("storage" in navigator) || !navigator.storage.getDirectory) {
      status.textContent = "This browser has no Origin Private File System; recordings cannot be kept here.";
      return;
    }
    void ask({ type: "list" }).then(show);
  };

  const upload = byId<HTMLInputElement>("upload-recording");
  upload.addEventListener("change", async () => {
    const chosen = upload.files?.[0];
    upload.value = "";
    if (!chosen) return;
    status.textContent = `Copying ${chosen.name} into this browser…`;
    const reply = await ask({ type: "upload", name: chosen.name, file: chosen });
    status.textContent = reply.error ?? `Kept as ${reply.stored}.`;
    refresh();
  });

  return { refresh };
}
