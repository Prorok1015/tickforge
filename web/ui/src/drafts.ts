import type { Mode } from "./engine/protocol";

// Unsaved editor contents survive a reload. Storage can be unavailable (private
// windows, blocked site data), so every access is optional and never fails a run.

export interface Drafts {
  mode?: Mode;
  config?: string;
  compare?: string;
  optimize?: string;
}

const key = "tickforge.drafts.v1";

export function loadDrafts(): Drafts {
  try {
    const text = localStorage.getItem(key);
    return text ? (JSON.parse(text) as Drafts) : {};
  } catch {
    return {};
  }
}

export function saveDrafts(drafts: Drafts): void {
  try {
    localStorage.setItem(key, JSON.stringify(drafts));
  } catch {
    // Nothing to do: drafts are a convenience.
  }
}
