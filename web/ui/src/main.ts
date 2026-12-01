import "./styles.css";
import { loadDrafts, saveDrafts } from "./drafts";
import { addToHistory, headline, listHistory, removeFromHistory } from "./history";
import { clearCharts, drawCharts, drawComparison } from "./charts";
import { initLive } from "./live";
import { initRecordings } from "./recordings";
import { describeHealth } from "./browser-health";
import { LocalBackend } from "./backend/local";
import type { Backend, Task } from "./backend/backend";
import { axes, renderHeatmap, renderScatter, type Axis } from "./research-charts";
import type { ValidateReply, ValidateRequest, ValidationTarget } from "./engine/validator";
import {
  isReplay,
  parseReport,
  type CompareReport,
  type Kind,
  type FillRow,
  type Mode,
  type OptimizeReport,
  type OrderRow,
  type Report,
  type ReplayReport,
  type ProgressPhase,
} from "./engine/protocol";

function byId<T extends HTMLElement = HTMLElement>(id: string): T {
  const element = document.getElementById(id);
  if (!element) throw new Error(`Missing #${id}`);
  return element as T;
}

const form = byId<HTMLFormElement>("experiment");
const recordingInput = byId<HTMLInputElement>("recording");
const configInput = byId<HTMLInputElement>("config-file");
const config = byId<HTMLTextAreaElement>("config");
const example = byId<HTMLButtonElement>("example");
const run = byId<HTMLButtonElement>("run");
const stop = byId<HTMLButtonElement>("stop");
const status = byId("status");
const errorAlert = byId("error");
const journalView = byId<HTMLSelectElement>("journal-view");
const previous = byId<HTMLButtonElement>("previous");
const next = byId<HTMLButtonElement>("next");
const mode = byId<HTMLSelectElement>("mode");
const researchConfig = byId<HTMLTextAreaElement>("research-config");
const holdoutInput = byId<HTMLInputElement>("holdout");
const reportInput = byId<HTMLInputElement>("open-report");
const researchFile = byId<HTMLInputElement>("research-file");
const modes: Record<Mode, string> = { replay: "Replay", compare: "Comparison", optimize: "Parameter search" };
const kinds: Record<Kind, string> = { ...modes, live: "Live paper trading" };
const settings = { compare: "threshold-compare.toml", optimize: "threshold-search.toml" };
const researchTexts: Partial<Record<Mode, string>> = {};

type Column<Row> = [label: string, value: keyof Row | ((row: Row) => string)];
const columns: { orders: Column<OrderRow>[]; fills: Column<FillRow>[] } = {
  orders: [["Event", "event"], ["Order", "id"], ["Market", "symbol"], ["Side", "side"],
    ["Quantity", "quantity"], ["Signal", "signal"], ["Status", "status"], ["Reason", "reason"]],
  fills: [["Fill", "id"], ["Order", "order"], ["Market", "symbol"], ["Side", "side"],
    ["Price", "price"], ["Quantity", "quantity"], ["Fee", (row) => `${row.fee} ${row.fee_asset}`],
    ["Liquidity", "liquidity"]],
};

let recording: Blob | undefined;
let recordingName = "";
let holdout: Blob | undefined;
let holdoutName = "";
let report: Report | undefined;
let page = 0;
const pageSize = 50;
const engineUrl = () => new URL("tickforge-research.mjs", document.baseURI).href;
// Where the engine runs. A guest has only this browser; a server backend will be offered
// to accounts with access to one, and the sections will not change.
const backend: Backend = new LocalBackend({ engineUrl, search: location.search });

// Checks the inputs a moment after they change, in a worker that keeps the engine loaded.
// It only helps while typing and runs nothing, so it stays in the browser whatever the
// backend: a server would only add a round trip per keystroke.
let validator: Worker | undefined;
let validation = 0;
let validationTimer: ReturnType<typeof setTimeout> | undefined;
const fieldErrors: Record<ValidationTarget, [HTMLElement, HTMLElement | undefined]> = {
  recording: [byId("recording-error"), undefined],
  config: [byId("config-error"), config],
  research: [byId("research-error"), researchConfig],
};

function showValidation(reply: ValidateReply): void {
  for (const [target, [message, field]] of Object.entries(fieldErrors) as [ValidationTarget, [HTMLElement, HTMLElement | undefined]][]) {
    const failed = !reply.ok && reply.target === target;
    message.textContent = failed ? reply.error ?? "" : "";
    message.hidden = !failed;
    field?.setAttribute("aria-invalid", String(failed));
  }
}

function validateSoon(): void {
  clearTimeout(validationTimer);
  validationTimer = setTimeout(() => {
    const id = ++validation;
    if (!validator) {
      validator = new Worker(new URL("./engine/validator.ts", import.meta.url), { type: "module" });
      validator.onmessage = ({ data }: MessageEvent<ValidateReply>) => {
        if (data.id === validation) showValidation(data);
      };
    }
    const request: ValidateRequest = { id, engineUrl: engineUrl(), kind: selectedMode(), config: config.value,
      research: researchConfig.value, ...(recording ? { recordingHead: recording.slice(0, 65536) } : {}) };
    validator.postMessage(request);
  }, 300);
}

function remember(): void {
  saveDrafts({ mode: selectedMode(), config: config.value, ...researchTexts });
}

function selectedMode(): Mode {
  return mode.value as Mode;
}

function showError(message = ""): void {
  errorAlert.textContent = message;
  errorAlert.hidden = !message;
}

function setRecording(file: Blob | undefined, name: string): void {
  recording = file;
  recordingName = file instanceof File ? file.name : name;
  byId("recording-name").textContent = name;
}

function setHoldout(file: Blob | undefined, name: string): void {
  holdout = file;
  holdoutName = file instanceof File ? file.name : name;
  byId("holdout-name").textContent = name;
}

function showMode(): void {
  const selected = selectedMode();
  byId("research-input").hidden = selected === "replay";
  byId("holdout-input").hidden = selected !== "optimize";
  byId("research-label").textContent = selected === "compare" ? "Execution assumptions" : "Search grid";
  byId("recording-label").textContent = selected === "optimize" ? "Training recording" : "Market recording";
  researchConfig.required = selected !== "replay";
  researchConfig.value = researchTexts[selected] ?? "";
  run.textContent = selected === "compare" ? "Compare scenarios" : selected === "optimize" ? "Search parameters" : "Run replay";
}

mode.addEventListener("change", () => {
  showMode();
  remember();
  validateSoon();
});
researchConfig.addEventListener("input", () => {
  researchTexts[selectedMode()] = researchConfig.value;
  remember();
  validateSoon();
});
config.addEventListener("input", () => {
  remember();
  validateSoon();
});
holdoutInput.addEventListener("change", () => {
  const file = holdoutInput.files?.[0];
  setHoldout(file, file?.name ?? "Choose a separate market recording.");
});

async function readExample(name: string): Promise<Response> {
  const response = await fetch(new URL(`${import.meta.env.BASE_URL}examples/${name}`, location.href));
  if (!response.ok) throw new Error(`Could not load ${name} (HTTP ${response.status}).`);
  return response;
}

example.addEventListener("click", async () => {
  showError();
  setRunning(true, false);
  try {
    const [file, text, assumptions, grid, testFile] = await Promise.all([
      readExample("threshold-market.csv").then((response) => response.blob()),
      readExample("threshold.toml").then((response) => response.text()),
      readExample(settings.compare).then((response) => response.text()),
      readExample(settings.optimize).then((response) => response.text()),
      readExample("threshold-holdout.csv").then((response) => response.blob()),
    ]);
    recordingInput.value = "";
    configInput.value = "";
    holdoutInput.value = "";
    setRecording(file, "threshold-market.csv (synthetic sample)");
    recordingName = "threshold-market.csv";
    setHoldout(testFile, "threshold-holdout.csv (synthetic sample)");
    holdoutName = "threshold-holdout.csv";
    config.value = text;
    researchTexts.compare = assumptions;
    researchTexts.optimize = grid;
    showMode();
    remember();
    validateSoon();
    status.textContent = "Sample inputs loaded.";
  } catch (error) {
    showError(error instanceof Error ? error.message : String(error));
  } finally {
    setRunning(false);
  }
});

recordingInput.addEventListener("change", () => {
  const file = recordingInput.files?.[0];
  setRecording(file, file?.name ?? "Choose a Tickforge CSV or load the sample.");
  validateSoon();
});

function importText(input: HTMLInputElement, apply: (text: string) => void): void {
  input.addEventListener("change", async () => {
    const file = input.files?.[0];
    if (!file) return;
    setRunning(true, false);
    try {
      apply(await file.text());
      status.textContent = `Opened ${file.name}.`;
      showError();
    } catch (error) {
      showError(error instanceof Error ? error.message : String(error));
    } finally {
      input.value = "";
      setRunning(false);
    }
  });
}

importText(configInput, (text) => {
  config.value = text;
  remember();
  validateSoon();
});
importText(researchFile, (text) => {
  researchTexts[selectedMode()] = text;
  researchConfig.value = text;
  remember();
  validateSoon();
});

function setRunning(running: boolean, canStop = true): void {
  for (const input of [run, example, config, configInput, recordingInput, mode, holdoutInput,
    researchConfig, researchFile, reportInput]) input.disabled = running;
  stop.hidden = !running || !canStop;
}

let task: Task<Report> | undefined;

function finish(): void {
  task?.cancel();
  task = undefined;
  progress.hidden = true;
  setRunning(false);
}

const progress = byId<HTMLProgressElement>("progress");
const phases: Record<ProgressPhase, string> = {
  replay: "Replaying the recording",
  scenarios: "Running scenarios",
  train: "Evaluating candidates on train",
  test: "Checking leading candidates on test",
};

function showProgress(phase: ProgressPhase, done: number, total: number, note = ""): void {
  progress.hidden = false;
  progress.max = Math.max(total, 1);
  progress.value = Math.min(done, progress.max);
  // Every phase reads a recording once; progress is the share of it read.
  status.textContent = `${phases[phase]} · ${Math.round((100 * done) / Math.max(total, 1))}%` +
    note;
}

function makeElement(tag: string, text: string): HTMLElement {
  const element = document.createElement(tag);
  element.textContent = text;
  return element;
}

function entries(list: HTMLElement, pairs: [string, string][]): void {
  list.replaceChildren(...pairs.map(([label, value]) => {
    const entry = document.createElement("div");
    entry.append(makeElement("dt", label), makeElement("dd", value));
    return entry;
  }));
}

function cells<Row>(fields: Column<Row>[], row: Row): HTMLElement[] {
  return fields.map(([, value]) => makeElement("td", typeof value === "function" ? value(row) : String(row[value])));
}

function renderJournal(data: ReplayReport): void {
  const view = journalView.value as "orders" | "fills";
  const rows = view === "orders" ? data.orders : data.fills;
  const fields = view === "orders" ? columns.orders : columns.fills;
  const start = page * pageSize;
  byId("journal-caption").textContent = journalView.selectedOptions[0]?.text ?? "";
  const header = document.createElement("tr");
  header.append(...fields.map(([label]) => makeElement("th", label)));
  byId("journal-head").replaceChildren(header);

  const visible = rows.slice(start, start + pageSize).map((row) => {
    const tr = document.createElement("tr");
    tr.append(...(view === "orders" ? cells(columns.orders, row as OrderRow) : cells(columns.fills, row as FillRow)));
    return tr;
  });
  if (!rows.length) {
    const tr = document.createElement("tr");
    const cell = makeElement("td", view === "orders" ? "No order reports." : "No simulated fills.") as HTMLTableCellElement;
    cell.colSpan = fields.length;
    tr.append(cell);
    visible.push(tr);
  }
  byId("journal-body").replaceChildren(...visible);
  byId("page-summary").textContent = rows.length
    ? `${start + 1}–${Math.min(rows.length, start + pageSize)} of ${rows.length}` : "0 entries";
  previous.disabled = page === 0;
  next.disabled = start + pageSize >= rows.length;
}

// Where a report came from: engine version and the inputs it read (short SHA-256).
function renderProvenance(data: Report): void {
  const parts = [`engine ${data.engine.version}`];
  const inputs = data.inputs;
  if (inputs) {
    for (const file of [inputs.recording, inputs.holdout, inputs.config, inputs.research])
      if (file) parts.push(`${file.name} ${file.sha256.slice(0, 12)}`);
  }
  const line = byId("provenance");
  line.textContent = parts.join(" · ");
  line.title = inputs ? Object.values(inputs).map((file) => `${file.name}: ${file.sha256}`).join("\n") : "";
  line.hidden = false;
}

const chartSymbol = byId<HTMLSelectElement>("chart-symbol");
const chartInterval = byId<HTMLSelectElement>("chart-interval");

// Charts of a replay with series; reports made before charts show a note instead.
function renderCharts(replay: ReplayReport, symbol?: string): ReturnType<typeof drawCharts> | undefined {
  const series = replay.series;
  byId("charts").hidden = !series;
  byId("charts-missing").hidden = !!series;
  if (!series) {
    clearCharts();
    return undefined;
  }
  const symbols = series.prices.map((price) => price.symbol);
  if (symbol === undefined) {
    chartSymbol.replaceChildren(...symbols.map((name) => {
      const option = makeElement("option", name) as HTMLOptionElement;
      option.value = name;
      return option;
    }));
  }
  chartSymbol.hidden = symbols.length < 2;
  const interval = chartInterval.value ? Number(chartInterval.value) : undefined;
  const drawn = drawCharts(replay, series, symbol ?? symbols[0] ?? "", interval, byId("price-chart"), byId("equity-chart"));
  byId("price-note").textContent = drawn.priceNote;
  return drawn;
}

for (const control of [chartSymbol, chartInterval]) {
  control.addEventListener("change", () => {
    if (isReplay(report)) renderCharts(report, chartSymbol.value);
  });
}

function renderReport(data: Report): void {
  byId("empty").hidden = true;
  byId("export").hidden = false;
  renderProvenance(data);
  const isResearch = !isReplay(data);
  byId("report").hidden = isResearch;
  byId("research-report").hidden = !isResearch;
  if (data.kind === "compare" || data.kind === "optimize") {
    clearCharts();
    renderResearch(data);
    return;
  }
  const replay = data;
  const amount = (value: string | undefined) => value === undefined ? "Unavailable (no trusted bid)" : `${value} ${replay.home_asset}`;
  const drawn = renderCharts(replay);
  const drawdown = drawn === undefined ? "Unavailable (no chart series)" : drawn.maxDrawdown === undefined
    ? `0 ${replay.home_asset}`
    : `${drawn.maxDrawdown.amount} ${replay.home_asset} (${drawn.maxDrawdown.percent.toFixed(2)}%)`;
  // A live run says how the browser treated it: paper trading, not a measurement.
  const note = byId("browser-note");
  note.hidden = !(replay.kind === "live" && replay.browser);
  if (replay.kind === "live" && replay.browser) {
    const { text, warn } = describeHealth(replay.browser);
    note.textContent = `Live run in a browser: ${text} For paper trading and observation, not latency measurements.`;
    note.className = warn ? "hint tone-warn" : "hint";
  }
  renderSensitivity(replay);
  entries(byId("metrics"), [
    ["Net P&L", amount(replay.pnl)], ["Ending equity", amount(replay.equity)],
    ["Max drawdown", drawdown],
    ["Market events", replay.events], ["Simulated fills", String(replay.fills.length)],
  ]);
  entries(byId("balances"), replay.balances.map(({ asset, amount: value }) => [asset, value]));
  page = 0;
  renderJournal(replay);
}

function download(content: string, type: string, name: string): void {
  const url = URL.createObjectURL(new Blob([content], { type }));
  const link = document.createElement("a");
  link.href = url;
  link.download = name;
  link.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function configCell(text: string | undefined): HTMLElement {
  const cell = document.createElement("td");
  if (!text) {
    cell.textContent = "Ineligible";
    return cell;
  }
  const button = makeElement("button", "Download TOML") as HTMLButtonElement;
  button.type = "button";
  button.addEventListener("click", () => download(text, "application/toml", "tickforge-strategy.toml"));
  const replayButton = makeElement("button", "Use in replay") as HTMLButtonElement;
  replayButton.type = "button";
  replayButton.addEventListener("click", () => {
    if (run.disabled) return;
    config.value = text;
    mode.value = "replay";
    showMode();
    status.textContent = "Selected configuration loaded for replay.";
    config.focus();
  });
  cell.className = "config-actions";
  cell.append(replayButton, button);
  return cell;
}

// A live run can be checked against other execution assumptions: its recording goes to
// a comparison in Research with the run's own settings and assumptions-sensitivity.toml.
let sensitivityOf: string | undefined; // the recording a running or shown check is about
function renderSensitivity(replay: ReplayReport): void {
  const box = byId("sensitivity");
  const button = byId<HTMLButtonElement>("sensitivity-run");
  const note = byId("sensitivity-note");
  box.hidden = replay.kind !== "live";
  note.hidden = true;
  const name = replay.recording;
  button.disabled = !name || !replay.config;
  button.title = !name ? "The run was not recorded." : !replay.config ? "This report does not keep the run's settings." : "";
  button.onclick = async () => {
    if (!name || !replay.config || run.disabled) return;
    try {
      const file = await backend.recordings.file(name);
      researchTexts.compare = await (await readExample("assumptions-sensitivity.toml")).text();
      setRecording(file, name);
      config.value = replay.config;
      mode.value = "compare";
      showMode();
      sensitivityOf = name;
      form.requestSubmit();
    } catch (error) {
      note.hidden = false;
      note.textContent = `The recording ${name} is not in this browser's library any more.`;
      void error;
    }
  };
}

function renderResearch(data: CompareReport | OptimizeReport): void {
  const isCompare = data.kind === "compare";
  byId("research-summary").textContent = data.kind === "compare"
    ? `${data.rows.length} scenarios · amounts in ${data.home_asset}` + (data.live
      ? " · run live side by side; comparing its recording in Research gives the same rows unless commands were given by hand"
      : "") + (sensitivityOf && data.inputs?.recording?.name === sensitivityOf
      ? ` · the live run ${sensitivityOf} under other execution assumptions; "as run" is its own settings` : "") +
      (data.skipped_controls ? ` · ${data.skipped_controls} command(s) given by hand during the run are not replayed here,` +
        " so \"as run\" is the market without them" : "")
    : `${data.candidate_count} candidates ranked on train · amounts in ${data.home_asset}`;
  const labels = isCompare
    ? ["Scenario", "P&L", "vs baseline", "Fees", "Max drawdown", "Round trips"]
    : ["Rank", "Parameters", "Score", "Train P&L", "Test P&L", "Train round trips"];
  const header = document.createElement("tr");
  header.append(...[...labels, "Configuration"].map((label) => makeElement("th", label)));
  const tableHead = document.createElement("thead");
  tableHead.append(header);
  const tableBody = document.createElement("tbody");
  const rows: [string[], string | undefined][] = data.kind === "compare"
    ? data.rows.map((row) => [[row.baseline ? `${row.name} (baseline)` : row.name, row.pnl, row.delta, row.fees,
        row.drawdown, row.round_trips], row.config])
    : data.rows.map((row) => [[row.rank, row.parameters.join(", "), row.score, row.train, row.test.pnl,
        row.round_trips], row.config]);
  for (const [values, text] of rows) {
    const tr = document.createElement("tr");
    tr.append(...values.map((value) => makeElement("td", value)), configCell(text));
    // Parameter lists wrap; numbers never break in the middle.
    if (!isCompare) tr.children[1]?.classList.add("wrap");
    tableBody.append(tr);
  }
  byId("research-table").replaceChildren(tableHead, tableBody);
  // Shown before drawing: a chart sizes itself from its container.
  const comparison = byId("comparison");
  comparison.hidden = data.kind !== "compare";
  if (data.kind === "compare") comparison.hidden = !drawComparison(byId("comparison-chart"), data.rows);
  if (data.kind === "compare") clearSearchViews();
  else renderSearchViews(data);
}

const heatX = byId<HTMLSelectElement>("heat-x");
const heatY = byId<HTMLSelectElement>("heat-y");
let searchAxes: Axis[] = [];

function clearSearchViews(): void {
  byId("search-views").hidden = true;
  searchAxes = [];
}

// Columns and rows: the first two parameters that vary, or the reader's choice.
function renderSearchViews(data: OptimizeReport): void {
  const views = byId("search-views");
  views.hidden = false;
  renderScatter(document.getElementById("scatter") as unknown as SVGSVGElement, data.rows, data.home_asset);
  const grid = data.grid;
  const note = byId("heat-note");
  if (!grid) {
    byId("heatmap").replaceChildren();
    heatX.hidden = heatY.hidden = true;
    note.textContent = "This report has no grid; run the search again to see the heat map.";
    return;
  }
  searchAxes = axes(grid);
  const option = (axis: Axis | undefined, i: number) => {
    const element = makeElement("option", axis ? axis.key : "(no rows)") as HTMLOptionElement;
    element.value = String(i);
    return element;
  };
  heatX.replaceChildren(...searchAxes.map(option));
  heatY.replaceChildren(option(undefined, -1), ...searchAxes.map(option));
  heatX.value = "0";
  heatY.value = searchAxes.length > 1 ? "1" : "-1";
  heatX.hidden = searchAxes.length < 2;
  heatY.hidden = searchAxes.length < 2;
  drawHeatmap(data);
}

function drawHeatmap(data: OptimizeReport): void {
  const note = byId("heat-note");
  const x = searchAxes[Number(heatX.value)];
  const y = heatY.value === heatX.value ? undefined : searchAxes[Number(heatY.value)];
  if (!data.grid || !x) {
    byId("heatmap").replaceChildren();
    note.textContent = "Every candidate has the same parameters; there is nothing to map.";
    return;
  }
  renderHeatmap(byId<HTMLTableElement>("heatmap"), data.grid, x, y, data.home_asset);
  const folded = searchAxes.length - (y ? 2 : 1);
  note.textContent = [`Score of each candidate in ${data.home_asset}; the outlined cell ranks first, striped ones had too few round trips.`,
    folded > 0 ? `${folded} other parameter(s) folded: each cell shows its best candidate.` : ""].join(" ").trim();
}

for (const control of [heatX, heatY]) {
  control.addEventListener("change", () => {
    if (report?.kind === "optimize") drawHeatmap(report);
  });
}

importText(reportInput, (text) => {
  report = parseReport(text);
  renderReport(report);
});

form.addEventListener("submit", (event) => {
  event.preventDefault();
  if (!recording) {
    showError("Choose a market recording or load the sample.");
    recordingInput.focus();
    return;
  }
  const selected = selectedMode();
  if (selected === "optimize" && !holdout) {
    showError("Choose a separate held-out test recording.");
    holdoutInput.focus();
    return;
  }
  showError();
  report = undefined;
  byId("report").hidden = byId("research-report").hidden = byId("export").hidden = byId("provenance").hidden = true;
  byId("empty").hidden = false;
  setRunning(true);
  status.textContent = `Running ${modes[selected].toLowerCase()} ${backend.id === "local" ? "in this browser" : "on the server"}…`;
  const done = (result: Report) => {
    finish();
    report = result;
    renderReport(result);
    void addToHistory(result).then(renderHistory);
    status.textContent = isReplay(result)
      ? `Replay complete · ${result.symbols} · ${result.requests} order requests.`
      : `${modes[selected]} complete.`;
  };
  const failed = (message: string) => {
    finish();
    status.textContent = `${modes[selected]} failed.`;
    showError(message);
  };
  const run = backend.research({ mode: selected, recording, recordingName, config: config.value,
    researchConfig: researchConfig.value, ...(holdout ? { holdout, holdoutName } : {}) }, {
    progress: (phase, read, size, note) => { if (task === run) showProgress(phase, read, size, note); },
  });
  task = run;
  run.result.then((result) => { if (task === run) done(result); },
    (error: unknown) => { if (task === run) failed(error instanceof Error ? error.message : String(error)); });
});

stop.addEventListener("click", () => {
  finish();
  status.textContent = "Experiment stopped.";
  run.focus();
});
journalView.addEventListener("change", () => {
  page = 0;
  if (isReplay(report)) renderJournal(report);
});
previous.addEventListener("click", () => {
  page -= 1;
  if (isReplay(report)) renderJournal(report);
});
next.addEventListener("click", () => {
  page += 1;
  if (isReplay(report)) renderJournal(report);
});
byId("export").addEventListener("click", () => {
  if (report) download(JSON.stringify(report, null, 2), "application/json", `tickforge-${report.kind}.json`);
});

// Restore unsaved editor contents from the last visit.
{
  const drafts = loadDrafts();
  if (drafts.config) config.value = drafts.config;
  if (drafts.compare) researchTexts.compare = drafts.compare;
  if (drafts.optimize) researchTexts.optimize = drafts.optimize;
  if (drafts.mode) mode.value = drafts.mode;
  showMode();
  if (drafts.config) {
    status.textContent = "Restored your last unsaved configuration.";
    validateSoon();
  }
}

// Sections: #research (default), #live, #recordings, #strategies, #reports.
type View = "research" | "live" | "recordings" | "strategies" | "reports";
const views: View[] = ["research", "live", "recordings", "strategies", "reports"];

function route(): void {
  const requested = location.hash.slice(1) as View;
  const view = views.includes(requested) ? requested : "research";
  for (const name of views) byId(`view-${name}`).hidden = name !== view;
  for (const link of document.querySelectorAll<HTMLAnchorElement>("nav a[data-view]")) {
    if (link.dataset.view === view) link.setAttribute("aria-current", "page");
    else link.removeAttribute("aria-current");
  }
  if (view === "live") {
    const liveConfig = byId<HTMLTextAreaElement>("live-config");
    if (!liveConfig.value.trim()) liveConfig.value = config.value;
  }
  if (view === "recordings") recordingsView.refresh();
  if (view === "strategies") void renderCatalog();
  if (view === "reports") void renderHistory();
}

function showInResearch(): void {
  if (location.hash !== "#research") location.hash = "#research";
  else route();
}

interface CatalogEntry {
  file: string;
  name: string;
  summary: string;
  needs: string;
  sample?: boolean;
}

let catalog: CatalogEntry[] | undefined;

async function renderCatalog(): Promise<void> {
  const list = byId("catalog");
  try {
    catalog ??= ((await (await readExample("catalog.json")).json()) as { strategies: CatalogEntry[] }).strategies;
  } catch (error) {
    list.replaceChildren(makeElement("li", error instanceof Error ? error.message : String(error)));
    return;
  }
  list.replaceChildren(...catalog.map((entry) => {
    const item = document.createElement("li");
    item.className = "panel";
    const open = makeElement("button", "Open in Research") as HTMLButtonElement;
    open.type = "button";
    open.addEventListener("click", async () => {
      try {
        config.value = await (await readExample(entry.file)).text();
        mode.value = "replay";
        showMode();
        remember();
        validateSoon();
        showError();
        status.textContent = `Opened ${entry.name}. ${entry.needs}`;
        showInResearch();
        config.focus();
      } catch (error) {
        showError(error instanceof Error ? error.message : String(error));
      }
    });
    item.append(makeElement("h2", entry.name), makeElement("p", entry.summary),
      makeElement("p", entry.needs), open);
    item.lastElementChild?.previousElementSibling?.classList.add("hint");
    return item;
  }));
}

async function renderHistory(): Promise<void> {
  const entries = await listHistory();
  byId("history-empty").hidden = entries.length > 0;
  byId("history").replaceChildren(...entries.map((entry) => {
    const item = document.createElement("li");
    item.className = "panel";
    const when = new Date(entry.created).toLocaleString();
    const inputs = entry.report.inputs;
    const source = entry.report.kind === "live" ? "public Binance stream"
      : inputs?.recording ? [inputs.recording.name, inputs.holdout?.name].filter(Boolean).join(" + ") : "opened file";
    const live = entry.report.kind === "compare" && entry.report.live ? " (live)" : "";
    const title = makeElement("h2", `${kinds[entry.report.kind]}${live} · ${when}`);
    const actions = document.createElement("div");
    actions.className = "history-actions";
    const open = makeElement("button", "Open") as HTMLButtonElement;
    open.type = "button";
    open.addEventListener("click", () => {
      report = entry.report;
      renderReport(entry.report);
      status.textContent = `Showing the ${kinds[entry.report.kind].toLowerCase()} from ${when}.`;
      showInResearch();
    });
    const exportButton = makeElement("button", "Export JSON") as HTMLButtonElement;
    exportButton.type = "button";
    exportButton.addEventListener("click", () =>
      download(JSON.stringify(entry.report, null, 2), "application/json", `tickforge-${entry.report.kind}.json`));
    const remove = makeElement("button", "Delete") as HTMLButtonElement;
    remove.type = "button";
    remove.addEventListener("click", () => void removeFromHistory(entry.id).then(renderHistory));
    actions.append(open, exportButton, remove);
    item.append(title, makeElement("p", headline(entry.report)), makeElement("p", source), actions);
    item.children[2]?.classList.add("hint");
    return item;
  }));
}

importText(byId<HTMLInputElement>("open-report-file"), (text) => {
  report = parseReport(text);
  renderReport(report);
  showInResearch();
});

initLive({
  backend,
  researchConfig: () => config.value,
  researchCompare: async () => researchTexts.compare ?? await (await readExample(settings.compare)).text(),
  finished(live, recorded) {
    report = live;
    renderReport(live);
    void addToHistory(live).then(renderHistory);
    status.textContent = (isReplay(live) ? `Live paper trading · ${live.symbols} · ${live.requests} order requests.`
      : `Live comparison · ${live.rows.length} variants.`) +
      (recorded ? ` Recorded as ${recorded}: replay it from Recordings.` : "");
    showInResearch();
  },
});

// Opening #recordings refreshes the list.
const recordingsView = initRecordings({
  backend,
  replay(file, name) {
    if (run.disabled) return;
    setRecording(file, name);
    mode.value = "replay";
    showMode();
    showError();
    status.textContent = `Recording ${name} selected for replay. Choose the strategy config and run it.`;
    showInResearch();
  },
});

window.addEventListener("hashchange", route);
route();
