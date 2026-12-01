// The Live section: starts a paper-trading run on the backend and draws the state it
// sends a few times a second. The panels are the
// engine's LiveView (the terminal dashboard draws the same); this file only styles them.
import type { Backend, LiveJob, LiveRun } from "./backend/backend";
import {
  type CompareReport,
  type ControlRequest,
  type LivePanels,
  type LiveState,
  type ReplayReport,
  type Tone,
  type ToneLine,
} from "./engine/protocol";
import { LiveCharts, LiveComparison, merge, mergeEquity, type Curve, type LiveData } from "./live-charts";
import { describeHealth } from "./browser-health";
import type { BrowserHealth } from "./engine/protocol";

export interface LiveHooks {
  backend: Backend;
  researchConfig(): string;
  researchCompare(): Promise<string>; // the comparison file of Research, or its sample
  finished(report: ReplayReport | CompareReport, recording?: string): void; // shown and kept in history by the page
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
  const compare = byId<HTMLInputElement>("live-compare");
  const variants = byId<HTMLTextAreaElement>("live-variants");
  const variantsCopy = byId<HTMLButtonElement>("live-variants-copy");
  const showCompare = () => { byId("live-variants-input").hidden = !compare.checked; };
  compare.addEventListener("change", showCompare);
  variantsCopy.addEventListener("click", () => void hooks.researchCompare().then((text) => { variants.value = text; }));
  // A comparison's curves (one per variant) and the chart of them.
  let curves: Curve[] = [];
  let comparison: LiveComparison | undefined;
  let session: LiveRun | undefined;
  let charts: LiveCharts | undefined;
  let data: LiveData = { orders: [], fills: [] };
  let lastChart = 0;
  let latest: LiveState | undefined;

  const showError = (message = "") => {
    errorAlert.textContent = message;
    errorAlert.hidden = !message;
  };
  const setRunning = (running: boolean) => {
    for (const input of [symbols, minutes, config, start, copy, record, compare, variants, variantsCopy]) input.disabled = running;
    stop.hidden = !running;
    stop.disabled = false;
    progress.hidden = !running;
  };
  const end = () => {
    session = undefined;
    setRunning(false);
    for (const id of ["live-pause", "live-resume", "live-close", "live-kill"]) byId<HTMLButtonElement>(id).disabled = true;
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
    byId("live-compare-box").hidden = curves.length === 0;
    if (curves.length) {
      comparison ??= new LiveComparison(byId("live-compare-chart"));
      comparison.update(curves);
    }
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

  // Manual control: what is enabled, and why not, comes from the engine with each state.
  const pause = byId<HTMLButtonElement>("live-pause");
  const resume = byId<HTMLButtonElement>("live-resume");
  const close = byId<HTMLButtonElement>("live-close");
  const kill = byId<HTMLButtonElement>("live-kill");
  const controlNote = byId("live-control-note");
  async function send(request: ControlRequest, done: string): Promise<void> {
    if (!session) return;
    const refused = await session.control(request);
    controlNote.textContent = refused ? `Not applied: ${refused}.` : done;
    controlNote.className = refused ? "hint tone-warn" : "hint";
  }
  pause.addEventListener("click", () => void send({ action: "pause" }, "Paused: no new buys."));
  resume.addEventListener("click", () => void send({ action: "resume" }, "Resumed: buying allowed again."));
  close.addEventListener("click", () => void send({ action: "close", argument: "0" }, "Closing the position at market."));
  kill.addEventListener("click", () => {
    if (!confirm("Stop all trading for the rest of this session and cancel every open order? This cannot be undone."))
      return;
    void send({ action: "kill" }, "Kill switch: trading stopped for this session.");
  });

  function renderControls(state: LiveState): void {
    const refused = state.controls_refused ?? {};
    const set = (button: HTMLButtonElement, why: string | undefined) => {
      button.disabled = why !== undefined || !session;
      button.title = why ?? "";
    };
    // Pause and Resume share a place: show the one the engine would accept.
    resume.hidden = refused.resume !== undefined;
    pause.hidden = !resume.hidden;
    set(pause, refused.pause);
    set(resume, refused.resume);
    set(close, refused.close);
    set(kill, refused.kill);
    const table = byId<HTMLTableElement>("live-orders");
    const orders = state.open_orders ?? [];
    table.hidden = orders.length === 0;
    table.tBodies[0]!.replaceChildren(...orders.map((order) => {
      const row = element("tr");
      row.append(element("td", `#${order.id}`), element("td", order.symbol), element("td", order.side, order.side === "buy" ? "good" : "bad"),
        element("td", order.price), element("td", order.remaining));
      const cell = element("td");
      const cancel = element("button", "Cancel");
      cancel.type = "button";
      cancel.className = "secondary";
      cancel.disabled = order.cancel_refused !== undefined;
      cancel.title = order.cancel_refused ?? "";
      cancel.addEventListener("click", () => void send({ action: "cancel", argument: order.id }, `Cancelling order #${order.id}.`));
      cell.append(cancel);
      row.append(cell);
      return row;
    }));
  }

  // The comparison table and curves; choosing a row shows that variant in detail.
  function renderVariants(state: LiveState): void {
    const rows = state.variants;
    byId("live-variants-view").hidden = !rows;
    byId("live-result-title").textContent = rows ? `Result · ${rows[state.shown ?? 0]?.name ?? ""}` : "Result";
    if (!rows) return;
    for (const [i, row] of rows.entries()) {
      const kept = curves[i] ??= { name: row.name, baseline: row.baseline,
        series: { equity: { t: [], equity: [], pnl: [], unrealized: [], gaps: [] } } };
      mergeEquity(kept.series.equity, row.curve);
      if (data.series) {
        kept.series.start_unix_ns ??= data.series.start_unix_ns;
        kept.series.initial_equity ??= data.series.initial_equity;
      }
    }
    byId("live-variants-table").querySelector("tbody")!.replaceChildren(...rows.map((row, i) => {
      const tr = element("tr");
      if (i === state.shown) tr.className = "shown";
      const tone = (text: string): Tone => text.startsWith("+") && text.replace(/[+0.]/g, "") ? "good"
        : text.startsWith("-") ? "bad" : "plain";
      tr.append(element("td", `${row.name}${row.baseline ? " (baseline)" : ""}`), element("td", row.pnl, tone(row.pnl)),
        element("td", row.baseline ? "–" : row.delta, row.baseline ? "plain" : tone(row.delta)),
        element("td", String(row.round_trips)), element("td", String(row.fills)),
        element("td", row.state?.text ?? "trading", row.state?.tone ?? "plain"));
      tr.tabIndex = 0;
      tr.title = `Show ${row.name} in detail`;
      const choose = () => {
        if (!session || i === state.shown) return;
        // The engine sends that variant's rows again from the start.
        data = { orders: [], fills: [] };
        charts?.remove();
        charts = undefined;
        session.show(i);
      };
      tr.addEventListener("click", choose);
      tr.addEventListener("keydown", (event) => { if (event.key === "Enter") choose(); });
      return tr;
    }));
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
    renderControls(state);
    renderVariants(state);
    renderResult(byId("live-result"), view.result);
    renderBot(byId("live-bot"), byId("live-bot-title"), view.bot, view.result.asset);
    renderMarkets(byId("live-market"), view.markets);
    renderWallet(byId("live-wallet"), view.wallet);
    renderActivity(byId("live-activity"), view.activity);
    if (performance.now() - lastChart >= chartEveryMs) drawCharts();
  }

  // Starts a run, or picks up the one that went on without its page (`continuing`).
  function startRun(job: LiveJob, continuing: boolean, note: string): void {
    showError();
    browserLine.hidden = true;
    notes.textContent = "";
    data = { orders: [], fills: [] };
    latest = undefined;
    lastChart = 0;
    charts?.remove();
    charts = undefined;
    curves = [];
    comparison?.remove();
    comparison = undefined;
    byId("live-compare-box").hidden = true;
    byId("live-variants-view").hidden = true;
    follow.hidden = true;
    chartSymbol.replaceChildren();
    byId("live-charts").hidden = true;
    byId("live-view").hidden = true;
    byId("live-waiting").hidden = false;
    byId("live-state").replaceChildren();
    setRunning(true);
    status.textContent = note;
    const run: LiveRun = hooks.backend.live(job, {
      started: () => {
        if (session === run && continuing) status.textContent = `Continued · connecting to ${hooks.backend.liveSource()}…`;
      },
      state: (state, elapsed, seconds, browser) => {
        if (session !== run) return;
        renderHealth(browser, elapsed);
        render(state, elapsed, seconds);
      },
      finished: (report, recording) => {
        if (session !== run) return;
        end();
        drawCharts();
        const kept = recording ? ` Recorded as ${recording} (Recordings).` : "";
        status.textContent = `Finished · ${report.events ?? "?"} market events. The report is in Research and Reports.${kept}`;
        hooks.finished(report, recording);
      },
      failed: (error, recording) => {
        if (session !== run) return;
        end();
        drawCharts();
        status.textContent = `Live run failed.${recording ? ` The incomplete recording ${recording} is in Recordings.` : ""}`;
        showError(error);
      },
    }, continuing);
    session = run;
  }

  form.addEventListener("submit", (event) => {
    event.preventDefault();
    const list = symbols.value.split(",").map((symbol) => symbol.trim()).filter(Boolean);
    const total = Number(minutes.value);
    if (!list.length) return showError("Enter at least one market, for example BTCUSDT.");
    if (!Number.isInteger(total) || total < 1 || total > 1440) return showError("Choose 1 to 1440 minutes.");
    if (!config.value.trim()) return showError("Enter a strategy configuration.");
    if (compare.checked && !variants.value.trim()) return showError("Enter the variants to compare, or untick the comparison.");
    startRun({ config: config.value, symbols: list, seconds: total * 60, record: record.checked,
      hidden: document.visibilityState === "hidden", ...(compare.checked ? { variants: variants.value } : {}) }, false,
      `Connecting to ${hooks.backend.liveSource()}…`);
  });

  // A run that went on without its page (closed or reloaded) is picked up here: rebuilt
  // from its recording, it continues until its planned end, or just ends if that passed.
  void hooks.backend.pendingLive().then((pending) => {
    if (!pending || session) return;
    const started = new Date(pending.startedUnixMs).toLocaleString();
    if (pending.elsewhere) {
      status.textContent = `A live session started ${started} is running in another tab of this browser.`;
      start.disabled = true;
      return;
    }
    if (!pending.recording) {
      hooks.backend.forgetLive();
      status.textContent = `The live session started ${started} was not recorded, so it could not be continued after ` +
        "the page went away.";
      return;
    }
    symbols.value = pending.job.symbols.join(",");
    minutes.value = String(Math.round(pending.job.seconds / 60));
    config.value = pending.job.config;
    record.checked = pending.job.record;
    compare.checked = !!pending.job.variants;
    variants.value = pending.job.variants ?? "";
    showCompare();
    const late = pending.deadlineUnixMs <= Date.now();
    startRun({ ...pending.job, hidden: document.visibilityState === "hidden" }, true,
      late ? `The session started ${started} reached its planned end while the page was away; ending it from its recording…`
        : `Continuing the session started ${started} from its recording ${pending.recording}…`);
  });

  stop.addEventListener("click", () => {
    stop.disabled = true;
    status.textContent = "Finishing…";
    session?.finish();
  });

  // Leaving the page ends the run: there is nobody to read its report.
  window.addEventListener("pagehide", () => session?.abandon());
  // The backend notes when the tab is in the background: browser timers slow down then.
  document.addEventListener("visibilitychange", () => {
    session?.visibility(document.visibilityState === "hidden");
  });
}
