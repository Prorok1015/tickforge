// The Live section: starts a paper-trading run in its own worker (engine/live-worker.ts)
// and redraws the state the worker sends a few times a second.
import { localEndpoints, type LiveMessage, type LiveRequest, type LiveState, type ReplayReport } from "./engine/protocol";

export interface LiveHooks {
  engineUrl(): string;
  researchConfig(): string;
  finished(report: ReplayReport): void; // shown and kept in history by the page
}

function byId<T extends HTMLElement = HTMLElement>(id: string): T {
  const element = document.getElementById(id);
  if (!element) throw new Error(`Missing #${id}`);
  return element as T;
}

const maxNotes = 200;

export function initLive(hooks: LiveHooks): void {
  const form = byId<HTMLFormElement>("live-form");
  const symbols = byId<HTMLInputElement>("live-symbols");
  const minutes = byId<HTMLInputElement>("live-minutes");
  const config = byId<HTMLTextAreaElement>("live-config");
  const start = byId<HTMLButtonElement>("live-start");
  const stop = byId<HTMLButtonElement>("live-stop");
  const copy = byId<HTMLButtonElement>("live-copy");
  const progress = byId<HTMLProgressElement>("live-progress");
  const status = byId("live-status");
  const errorAlert = byId("live-error");
  const notes = byId("live-notes");
  let worker: Worker | undefined;

  const showError = (message = "") => {
    errorAlert.textContent = message;
    errorAlert.hidden = !message;
  };
  const setRunning = (running: boolean) => {
    for (const input of [symbols, minutes, config, start, copy]) input.disabled = running;
    stop.hidden = !running;
    stop.disabled = false;
    progress.hidden = !running;
  };
  const end = () => {
    worker?.terminate();
    worker = undefined;
    setRunning(false);
  };

  copy.addEventListener("click", () => {
    config.value = hooks.researchConfig();
  });

  const pair = (label: string, value: string) => {
    const box = document.createElement("div");
    const term = document.createElement("dt");
    term.textContent = label;
    const detail = document.createElement("dd");
    detail.textContent = value;
    box.append(term, detail);
    return box;
  };

  function render(state: LiveState, elapsed: number, seconds: number): void {
    progress.max = seconds;
    progress.value = Math.min(elapsed, seconds);
    const home = state.home_asset ?? "";
    const money = (value: string | undefined) => value === undefined ? "Unavailable (no trusted bid)" : `${value} ${home}`;
    byId("live-metrics").replaceChildren(
      pair("Net P&L", money(state.pnl)), pair("Equity", money(state.equity)),
      pair("Market events", `${state.events} (${state.trades} trades)`), pair("Reconnects", String(state.reconnects)),
      pair("Order reports", String(state.orders ?? 0)), pair("Fills", String(state.fills ?? 0)),
    );
    byId("live-books").replaceChildren(...state.books.map((book) => {
      const row = document.createElement("tr");
      for (const text of [book.symbol, book.synchronized ? "synchronized" : "waiting", book.bid ?? "–", book.ask ?? "–"]) {
        const cell = document.createElement("td");
        cell.textContent = text;
        row.append(cell);
      }
      return row;
    }));
    if (state.notes.length) {
      const lines = (notes.textContent + state.notes.join("")).split("\n");
      notes.textContent = lines.slice(-maxNotes).join("\n");
      notes.scrollTop = notes.scrollHeight;
    }
    const left = Math.max(0, Math.ceil(seconds - elapsed));
    status.textContent = `Running · ${Math.floor(left / 60)}:${String(left % 60).padStart(2, "0")} left.`;
  }

  form.addEventListener("submit", (event) => {
    event.preventDefault();
    const list = symbols.value.split(",").map((symbol) => symbol.trim()).filter(Boolean);
    const total = Number(minutes.value);
    if (!list.length) return showError("Enter at least one market, for example BTCUSDT.");
    if (!Number.isInteger(total) || total < 1 || total > 1440) return showError("Choose 1 to 1440 minutes.");
    if (!config.value.trim()) return showError("Enter a strategy configuration.");
    let endpoints;
    try {
      endpoints = localEndpoints(location.search);
    } catch (error) {
      return showError(error instanceof Error ? error.message : String(error));
    }
    showError();
    notes.textContent = "";
    byId("live-metrics").replaceChildren();
    byId("live-books").replaceChildren();
    setRunning(true);
    status.textContent = endpoints ? `Connecting to the local test exchange ${endpoints.rest}…`
      : "Connecting to the public Binance stream…";
    worker = new Worker(new URL("./engine/live-worker.ts", import.meta.url), { type: "module" });
    worker.onmessage = ({ data }: MessageEvent<LiveMessage>) => {
      if (data.type === "state") return render(data.state, data.elapsed, data.seconds);
      end();
      if (data.type === "error") {
        status.textContent = "Live run failed.";
        showError(data.error);
        return;
      }
      status.textContent = `Finished · ${data.report.events} market events. The report is in Research and Reports.`;
      hooks.finished(data.report);
    };
    worker.onerror = (event) => {
      end();
      status.textContent = "Live run failed.";
      showError(event.message || "Could not start the live worker.");
    };
    const request: LiveRequest = { type: "start", engineUrl: hooks.engineUrl(), config: config.value, symbols: list,
      seconds: total * 60, ...(endpoints ? { endpoints } : {}) };
    worker.postMessage(request);
  });

  stop.addEventListener("click", () => {
    stop.disabled = true;
    status.textContent = "Finishing…";
    worker?.postMessage({ type: "stop" } satisfies LiveRequest);
  });

  // Leaving the page ends the run: there is nobody to read its report.
  window.addEventListener("pagehide", () => worker?.terminate());
}
