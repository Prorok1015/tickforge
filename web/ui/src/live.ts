// The Live section: starts a paper-trading run in its own worker (engine/live-worker.ts)
// and draws the state the worker sends a few times a second. The panels are the
// engine's LiveView (the terminal dashboard draws the same); this file only styles them.
import {
  localEndpoints,
  type LiveMessage,
  type LivePanels,
  type LiveRequest,
  type LiveState,
  type ReplayReport,
  type Tone,
  type ToneLine,
} from "./engine/protocol";
import { LiveCharts, merge, type LiveData } from "./live-charts";
import { describeHealth } from "./browser-health";
import type { BrowserHealth } from "./engine/protocol";

export interface LiveHooks {
  engineUrl(): string;
  researchConfig(): string;
  finished(report: ReplayReport, recording?: string): void; // shown and kept in history by the page
}

function byId<T extends HTMLElement = HTMLElement>(id: string): T {
  const element = document.getElementById(id);
  if (!element) throw new Error(`Missing #${id}`);
  return element as T;
}

function element<K extends keyof HTMLElementTagNameMap>(tag: K, text = "", tone?: Tone): HTMLElementTagNameMap[K] {
  const node = document.createElement(tag);
  node.textContent = text;
  if (tone && tone !== "plain") node.className = `tone-${tone}`;
  return node;
}

const signTone = (sign: number): Tone => sign > 0 ? "good" : sign < 0 ? "bad" : "plain";
const maxNotes = 200;
const chartEveryMs = 1000; // charts redraw once a second, panels four times

function renderResult(box: HTMLElement, result: LivePanels["result"]): void {
  const head = element("p");
  head.append(element("span", `${result.total.text} ${result.asset}`, signTone(result.total.sign)), " ",
    element("span", result.percent, signTone(result.total.sign)));
  head.firstElementChild!.classList.add("big");
  const parts = element("p");
  parts.append("= closed trades ", element("span", result.closed.text, signTone(result.closed.sign)),
    " + open position ", element("span", result.open.text, signTone(result.open.sign)));
  box.replaceChildren(head, parts,
    element("p", `worth ${result.equity} ${result.asset} · started with ${result.start} · ${result.round_trips} round trips`, "muted"),
    element("p", `fees paid ${result.fees} ${result.asset} = ${result.fees_percent} of the starting money, already in the result`, "muted"));
}

function botLine(line: ToneLine): HTMLElement {
  if (line.tone === "accent") return element("p", `▶ ${line.text}`, "accent");
  const paragraph = element("p", line.text, line.tone);
  if (line.tone === "muted") paragraph.classList.add("rules");
  return paragraph;
}

function renderBot(box: HTMLElement, title: HTMLElement, bot: LivePanels["bot"], asset: string): void {
  const nodes: HTMLElement[] = [];
  if (bot.banner) nodes.push(element("p", `■ ${bot.banner.text}`, bot.banner.tone));
  nodes.push(...bot.lines.map(botLine));
  title.textContent = bot.strategies.length ? "Strategies" : "Bot";
  if (bot.strategies.length) {
    const table = element("table");
    for (const row of bot.strategies) {
      const tr = element("tr");
      tr.append(element("td", `[${row.id}]`), element("td", `${row.pnl.text} ${asset}`, signTone(row.pnl.sign)),
        element("td", `${row.cash} ${asset} cash`), element("td", row.action.text, row.action.tone));
      table.append(tr);
    }
    nodes.push(table);
  }
  box.replaceChildren(...nodes);
}

function renderMarkets(box: HTMLElement, markets: LivePanels["markets"]): void {
  box.replaceChildren(...markets.map((market) => {
    const card = element("div");
    card.className = "live-box";
    const head = element("p");
    head.append(element("strong", market.symbol), " ",
      element("span", market.live ? "● live" : "● waiting for the book", market.live ? "good" : "warn"));
    card.append(head);
    if (!market.spread) {
      card.append(element("p", "no order book yet", "muted"));
      return card;
    }
    const largest = Math.max(1, ...[...market.asks, ...market.bids].map((level) => level.size_atoms));
    const table = element("table");
    table.className = "ladder";
    const head2 = element("tr");
    head2.append(element("th", `price ${market.quote_asset}`), element("th", `size ${market.base_asset}`), element("th"), element("th"));
    table.append(head2);
    const row = (level: LivePanels["markets"][number]["asks"][number], side: "ask" | "bid") => {
      const tr = element("tr");
      tr.className = side;
      const bar = element("td");
      bar.className = "bar";
      const fill = element("span");
      fill.style.width = `${Math.max(2, Math.round(level.size_atoms / largest * 100))}%`;
      bar.append(fill);
      const price = element("td", level.price);
      const size = element("td", level.size);
      price.className = size.className = "num";
      const ours = element("td", level.ours ? `◀ our ${side} ${level.ours.quantity}${level.ours.tags ? ` [${level.ours.tags}]` : ""}` : "");
      ours.className = "ours";
      tr.append(price, size, bar, ours);
      return tr;
    };
    for (const level of [...market.asks].reverse()) table.append(row(level, "ask"));
    const spread = element("tr");
    spread.className = "spread";
    const cell = element("td", `spread ${market.spread} ${market.quote_asset}`);
    cell.colSpan = 4;
    spread.append(cell);
    table.append(spread);
    for (const level of market.bids) table.append(row(level, "bid"));
    card.append(table, ...market.outside.map((line) => element("p", line.text, line.tone)));
    return card;
  }));
}

function renderWallet(box: HTMLElement, wallet: LivePanels["wallet"]): void {
  const table = element("table");
  const head = element("tr");
  head.append(element("th", "Asset"), element("th", "Total"), element("th", "Free"), element("th", "Locked in orders"), element("th"));
  table.append(head);
  for (const row of wallet.rows) {
    const tr = element("tr");
    tr.append(element("td", row.asset), element("td", row.total), element("td", row.free), element("td", row.locked),
      element("td", row.extra, "muted"));
    table.append(tr);
  }
  box.replaceChildren(table, ...wallet.notes.map((note) => element("p", note.text, note.tone)));
}

function renderActivity(list: HTMLElement, activity: LivePanels["activity"]): void {
  if (!activity.length) {
    list.replaceChildren(element("li", "nothing yet", "muted"));
    return;
  }
  list.replaceChildren(...[...activity].reverse().map((entry) => {
    const item = element("li");
    item.append(element("time", entry.clock), element("span", entry.text, entry.tone));
    return item;
  }));
}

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
  const chartSymbol = byId<HTMLSelectElement>("live-chart-symbol");
  const follow = byId<HTMLButtonElement>("live-follow");
  const record = byId<HTMLInputElement>("live-record");
  let worker: Worker | undefined;
  let charts: LiveCharts | undefined;
  let data: LiveData = { orders: [], fills: [] };
  let lastChart = 0;
  let latest: LiveState | undefined;

  const showError = (message = "") => {
    errorAlert.textContent = message;
    errorAlert.hidden = !message;
  };
  const setRunning = (running: boolean) => {
    for (const input of [symbols, minutes, config, start, copy, record]) input.disabled = running;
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

  const drawCharts = () => {
    if (!latest?.view || !data.series) return;
    const box = byId("live-charts");
    box.hidden = false;
    charts ??= new LiveCharts(byId("live-price-chart"), byId("live-equity-chart"), (following) => {
      follow.hidden = following;
    });
    const names = data.series.prices.map((price) => price.symbol);
    if (chartSymbol.options.length !== names.length) {
      chartSymbol.replaceChildren(...names.map((name) => {
        const option = element("option", name);
        option.value = name;
        return option;
      }));
      chartSymbol.hidden = names.length < 2;
    }
    byId("live-price-note").textContent = charts.update(data, chartSymbol.value || names[0] || "",
      latest.view.result.asset, latest.open_orders ?? []);
    lastChart = performance.now();
  };
  chartSymbol.addEventListener("change", drawCharts);
  follow.addEventListener("click", () => charts?.follow());

  const browserLine = byId("live-browser");
  function renderHealth(health: BrowserHealth, elapsed: number): void {
    const { text, warn } = describeHealth(health, String(Math.round(elapsed * 1e9)));
    browserLine.textContent = `Browser: ${text}`;
    browserLine.className = warn ? "hint tone-warn" : "hint";
    browserLine.hidden = false;
  }

  function render(state: LiveState, elapsed: number, seconds: number): void {
    latest = state;
    progress.max = seconds;
    progress.value = Math.min(elapsed, seconds);
    merge(data, state.series, state.new_orders, state.new_fills);
    if (state.notes.length) {
      const lines = (notes.textContent + state.notes.join("")).split("\n");
      notes.textContent = lines.slice(-maxNotes).join("\n");
      notes.scrollTop = notes.scrollHeight;
    }
    const left = Math.max(0, Math.ceil(seconds - elapsed));
    status.textContent = `Running · ${Math.floor(left / 60)}:${String(left % 60).padStart(2, "0")} left · ` +
      `${state.events} market events (${state.trades} trades) · ${state.reconnects} reconnects.`;
    const view = state.view;
    const indicator = byId("live-state");
    if (!view) {
      indicator.replaceChildren(element("span", "● connecting", "warn"));
      return;
    }
    indicator.replaceChildren(element("span", view.stopped ? "● stopped" : view.available ? "● live" : "● no data",
      view.available ? "good" : "warn"));
    byId("live-waiting").hidden = true;
    byId("live-view").hidden = false;
    renderResult(byId("live-result"), view.result);
    renderBot(byId("live-bot"), byId("live-bot-title"), view.bot, view.result.asset);
    renderMarkets(byId("live-market"), view.markets);
    renderWallet(byId("live-wallet"), view.wallet);
    renderActivity(byId("live-activity"), view.activity);
    if (performance.now() - lastChart >= chartEveryMs) drawCharts();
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
    browserLine.hidden = true;
    notes.textContent = "";
    data = { orders: [], fills: [] };
    latest = undefined;
    lastChart = 0;
    charts?.remove();
    charts = undefined;
    follow.hidden = true;
    chartSymbol.replaceChildren();
    byId("live-charts").hidden = true;
    byId("live-view").hidden = true;
    byId("live-waiting").hidden = false;
    byId("live-state").replaceChildren();
    setRunning(true);
    status.textContent = endpoints ? `Connecting to the local test exchange ${endpoints.rest}…`
      : "Connecting to the public Binance stream…";
    worker = new Worker(new URL("./engine/live-worker.ts", import.meta.url), { type: "module" });
    worker.onmessage = ({ data: message }: MessageEvent<LiveMessage>) => {
      if (message.type === "state") {
        renderHealth(message.browser, message.elapsed);
        return render(message.state, message.elapsed, message.seconds);
      }
      end();
      drawCharts();
      const kept = message.recording ? ` Recorded as ${message.recording} (Recordings).` : "";
      if (message.type === "error") {
        status.textContent = `Live run failed.${message.recording ? ` The incomplete recording ${message.recording} is in Recordings.` : ""}`;
        showError(message.error);
        return;
      }
      status.textContent = `Finished · ${message.report.events} market events. The report is in Research and Reports.${kept}`;
      hooks.finished(message.report, message.recording);
    };
    worker.onerror = (event) => {
      end();
      status.textContent = "Live run failed.";
      showError(event.message || "Could not start the live worker.");
    };
    const request: LiveRequest = { type: "start", engineUrl: hooks.engineUrl(), config: config.value, symbols: list,
      seconds: total * 60, record: record.checked, hidden: document.visibilityState === "hidden",
      ...(endpoints ? { endpoints } : {}) };
    worker.postMessage(request);
  });

  stop.addEventListener("click", () => {
    stop.disabled = true;
    status.textContent = "Finishing…";
    worker?.postMessage({ type: "stop" } satisfies LiveRequest);
  });

  // Leaving the page ends the run: there is nobody to read its report.
  window.addEventListener("pagehide", () => worker?.terminate());
  // The worker notes when the tab is in the background: its timers slow down then.
  document.addEventListener("visibilitychange", () => {
    worker?.postMessage({ type: "visibility", hidden: document.visibilityState === "hidden" } satisfies LiveRequest);
  });
}
