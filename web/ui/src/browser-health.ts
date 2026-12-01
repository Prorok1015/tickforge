// Plain words for how the browser treated a live run (engine/live-worker.ts measures it).
import type { BrowserHealth } from "./engine/protocol";

function duration(ms: number): string {
  const seconds = Math.round(ms / 1000);
  if (seconds < 60) return `${seconds} s`;
  const minutes = Math.floor(seconds / 60);
  return minutes < 60 ? `${minutes} min ${seconds % 60} s` : `${Math.floor(minutes / 60)} h ${minutes % 60} min`;
}

const nsToMs = (ns: string) => Number(BigInt(ns) / 1_000_000n);

// `nowNs`: the run's session time now, for a background stretch that has not ended.
export function describeHealth(health: BrowserHealth, nowNs?: string): { text: string; warn: boolean } {
  const parts: string[] = [];
  const background = health.background.reduce((total, span) => {
    const end = span.to_ns ?? nowNs ?? span.from_ns;
    return total + nsToMs(end) - nsToMs(span.from_ns);
  }, 0);
  if (health.hidden)
    parts.push("The tab is in the background: the browser slows its timers, so the staleness check and the planned " +
      "end can come late, and a frozen tab gets its messages in a burst.");
  else if (health.background.length)
    parts.push(`The tab was in the background ${health.background.length} time(s), ${duration(background)} in all.`);
  else parts.push("The tab stayed in the foreground.");
  const away = (health.away ?? []).reduce((total, span) => total + nsToMs(span.to_ns) - nsToMs(span.from_ns), 0);
  if (health.away?.length)
    parts.push(`The page was closed or reloaded ${health.away.length} time(s), ${duration(away)} in all: the run went on ` +
      "from its recording, and the market of that time was not seen.");
  if (health.stalls)
    parts.push(`Timers fired up to ${duration(health.late_max_ms)} late, ${health.stalls} time(s) (${duration(health.stalled_ms)} ` +
      "in all); in those stretches the receive times are when the browser delivered the messages, not when they arrived.");
  else parts.push(`Timers on time (at most ${health.late_max_ms} ms late).`);
  return { text: parts.join(" "),
    warn: health.hidden || health.background.length > 0 || health.stalls > 0 || (health.away?.length ?? 0) > 0 };
}
