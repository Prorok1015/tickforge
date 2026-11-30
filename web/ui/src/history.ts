import { isReplay, type Report } from "./engine/protocol";

// The last runs of this browser, newest first, kept in IndexedDB so they survive
// reloads. Storage may be unavailable (private windows, blocked site data); then the
// history is simply empty and runs are unaffected.

export interface HistoryEntry {
  id: number;
  created: string; // ISO time of the run
  report: Report;
}

const database = "tickforge";
const store = "reports";
export const historyLimit = 20;

function open(): Promise<IDBDatabase> {
  return new Promise((resolve, reject) => {
    const request = indexedDB.open(database, 1);
    request.onupgradeneeded = () => request.result.createObjectStore(store, { keyPath: "id", autoIncrement: true });
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error);
  });
}

function done<T>(request: IDBRequest<T>): Promise<T> {
  return new Promise((resolve, reject) => {
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error);
  });
}

export async function listHistory(): Promise<HistoryEntry[]> {
  try {
    const db = await open();
    const entries = await done(db.transaction(store).objectStore(store).getAll() as IDBRequest<HistoryEntry[]>);
    db.close();
    return entries.sort((a, b) => b.id - a.id);
  } catch {
    return [];
  }
}

// Saves a report and drops the oldest beyond the limit.
export async function addToHistory(report: Report): Promise<void> {
  try {
    const db = await open();
    const objects = db.transaction(store, "readwrite").objectStore(store);
    await done(objects.add({ created: new Date().toISOString(), report }));
    const keys = (await done(objects.getAllKeys())) as number[];
    for (const key of keys.sort((a, b) => a - b).slice(0, Math.max(0, keys.length - historyLimit)))
      await done(objects.delete(key));
    db.close();
  } catch {
    // History is a convenience; a failed save must not fail the run.
  }
}

export async function removeFromHistory(id: number): Promise<void> {
  try {
    const db = await open();
    await done(db.transaction(store, "readwrite").objectStore(store).delete(id));
    db.close();
  } catch {
    // Nothing to remove.
  }
}

// One line that tells runs apart in the list: the key result of each kind.
export function headline(report: Report): string {
  if (isReplay(report))
    return report.pnl === undefined ? "P&L unavailable" : `P&L ${report.pnl} ${report.home_asset}`;
  if (report.kind === "compare") {
    const baseline = report.rows.find((row) => row.baseline);
    return `${report.rows.length} scenarios${baseline ? ` · baseline P&L ${baseline.pnl} ${report.home_asset}` : ""}`;
  }
  const best = report.rows.find((row) => row.eligible);
  return best ? `best ${best.parameters.join(", ")} · test P&L ${best.test.pnl} ${report.home_asset}`
              : `${report.candidate_count} candidates · none eligible`;
}
