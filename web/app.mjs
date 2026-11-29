const byId = (id) => document.getElementById(id);
const form = byId("experiment");
const recordingInput = byId("recording");
const configInput = byId("config-file");
const config = byId("config");
const example = byId("example");
const run = byId("run");
const stop = byId("stop");
const status = byId("status");
const errorAlert = byId("error");
const journalView = byId("journal-view");
const previous = byId("previous");
const next = byId("next");
const mode = byId("mode");
const researchConfig = byId("research-config");
const holdoutInput = byId("holdout");
const reportInput = byId("open-report");
const modes = { replay: "Replay", compare: "Comparison", optimize: "Parameter search" };
const settings = { compare: "threshold-compare.toml", optimize: "threshold-search.toml" };
const researchTexts = {};

const columns = {
  orders: [["Event", "event"], ["Order", "id"], ["Market", "symbol"], ["Side", "side"],
    ["Quantity", "quantity"], ["Signal", "signal"], ["Status", "status"], ["Reason", "reason"]],
  fills: [["Fill", "id"], ["Order", "order"], ["Market", "symbol"], ["Side", "side"],
    ["Price", "price"], ["Quantity", "quantity"], ["Fee", (row) => `${row.fee} ${row.fee_asset}`],
    ["Liquidity", "liquidity"]],
};

let recording;
let holdout;
let worker;
let report;
let page = 0;
const pageSize = 50;

function showError(message = "") {
  errorAlert.textContent = message;
  errorAlert.hidden = !message;
}

function setRecording(file, name) {
  recording = file;
  byId("recording-name").textContent = name;
}

function setHoldout(file, name) {
  holdout = file;
  byId("holdout-name").textContent = name;
}

function showMode() {
  const selected = mode.value;
  byId("research-input").hidden = selected === "replay";
  byId("holdout-input").hidden = selected !== "optimize";
  byId("research-label").textContent = selected === "compare" ? "Execution assumptions" : "Search grid";
  byId("recording-label").textContent = selected === "optimize" ? "Training recording" : "Market recording";
  researchConfig.required = selected !== "replay";
  researchConfig.value = researchTexts[selected] ?? "";
  run.textContent = selected === "compare" ? "Compare scenarios" : selected === "optimize" ? "Search parameters" : "Run replay";
}

mode.addEventListener("change", showMode);
researchConfig.addEventListener("input", () => { researchTexts[mode.value] = researchConfig.value; });
holdoutInput.addEventListener("change", () => {
  const file = holdoutInput.files[0];
  setHoldout(file, file?.name ?? "Choose a separate market recording.");
});

async function readExample(name) {
  const response = await fetch(new URL(`examples/${name}`, import.meta.url));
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
    setHoldout(testFile, "threshold-holdout.csv (synthetic sample)");
    config.value = text;
    researchTexts.compare = assumptions;
    researchTexts.optimize = grid;
    showMode();
    status.textContent = "Sample inputs loaded.";
  } catch (error) {
    showError(error.message);
  } finally {
    setRunning(false);
  }
});

recordingInput.addEventListener("change", () => {
  const file = recordingInput.files[0];
  setRecording(file, file?.name ?? "Choose a Tickforge CSV or load the sample.");
});

function importText(input, apply) {
  input.addEventListener("change", async () => {
    const file = input.files[0];
    if (!file) return;
    setRunning(true, false);
    try {
      apply(await file.text());
      status.textContent = `Opened ${file.name}.`;
      showError();
    } catch (error) {
      showError(error.message);
    } finally {
      input.value = "";
      setRunning(false);
    }
  });
}

importText(configInput, (text) => { config.value = text; });
importText(byId("research-file"), (text) => {
  researchTexts[mode.value] = text;
  researchConfig.value = text;
});

function setRunning(running, canStop = true) {
  for (const input of [run, example, config, configInput, recordingInput, mode, holdoutInput,
    researchConfig, byId("research-file"), reportInput]) input.disabled = running;
  stop.hidden = !running || !canStop;
}

function finish() {
  worker?.terminate();
  worker = undefined;
  setRunning(false);
}

function makeElement(tag, text) {
  const element = document.createElement(tag);
  element.textContent = text;
  return element;
}

function entries(list, pairs) {
  list.replaceChildren(...pairs.map(([label, value]) => {
    const entry = document.createElement("div");
    entry.append(makeElement("dt", label), makeElement("dd", value));
    return entry;
  }));
}

function renderJournal() {
  const view = journalView.value;
  const fields = columns[view];
  const rows = report[view];
  const start = page * pageSize;
  byId("journal-caption").textContent = journalView.selectedOptions[0].text;
  const header = document.createElement("tr");
  header.append(...fields.map(([label]) => makeElement("th", label)));
  byId("journal-head").replaceChildren(header);

  const visible = rows.slice(start, start + pageSize).map((row) => {
    const tr = document.createElement("tr");
    tr.append(...fields.map(([, value]) => makeElement("td", typeof value === "function" ? value(row) : row[value])));
    return tr;
  });
  if (!rows.length) {
    const tr = document.createElement("tr");
    const cell = makeElement("td", view === "orders" ? "No order reports." : "No simulated fills.");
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

function renderReport() {
  byId("empty").hidden = true;
  byId("export").hidden = false;
  const isResearch = modeOf(report) !== "replay";
  byId("report").hidden = isResearch;
  byId("research-report").hidden = !isResearch;
  if (isResearch) {
    renderResearch();
    return;
  }
  const amount = (value) => value === "Unavailable" ? value : `${value} ${report.home_asset}`;
  entries(byId("metrics"), [
    ["Net P&L", amount(report.pnl)], ["Ending equity", amount(report.equity)],
    ["Market events", report.events], ["Simulated fills", String(report.fills.length)],
  ]);
  entries(byId("balances"), report.balances.map(({ asset, amount }) => [asset, amount]));
  page = 0;
  renderJournal();
}

function modeOf(data) { return data?.mode ?? "replay"; }

function download(content, type, name) {
  const url = URL.createObjectURL(new Blob([content], { type }));
  const link = document.createElement("a");
  link.href = url;
  link.download = name;
  link.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function renderResearch() {
  const isCompare = report.mode === "compare";
  byId("research-summary").textContent = isCompare
    ? `${report.rows.length} scenarios · amounts in ${report.home_asset}`
    : `${report.candidate_count} candidates ranked on train · amounts in ${report.home_asset}`;
  const columns = isCompare
    ? ["Scenario", "P&L", "vs baseline", "Fees", "Max drawdown", "Round trips"]
    : ["Rank", "Parameters", "Score", "Train P&L", "Test P&L", "Train round trips"];
  const header = document.createElement("tr");
  header.append(...[...columns, "Configuration"].map((label) => makeElement("th", label)));
  const tableHead = document.createElement("thead");
  tableHead.append(header);
  const tableBody = document.createElement("tbody");
  for (const row of report.rows) {
    const tr = document.createElement("tr");
    const values = isCompare
      ? [row.baseline ? `${row.name} (baseline)` : row.name, row.pnl, row.delta, row.fees, row.drawdown, row.round_trips]
      : [row.rank, row.parameters.join(", "), row.score, row.train, row.test.pnl, row.round_trips];
    tr.append(...values.map((value) => makeElement("td", value)));
    const cell = document.createElement("td");
    if (row.config) {
      const button = makeElement("button", "Download TOML");
      button.type = "button";
      button.addEventListener("click", () => download(row.config, "application/toml", "tickforge-strategy.toml"));
      const replayButton = makeElement("button", "Use in replay");
      replayButton.type = "button";
      replayButton.addEventListener("click", () => {
        if (run.disabled) return;
        config.value = row.config;
        mode.value = "replay";
        showMode();
        status.textContent = "Selected configuration loaded for replay.";
        config.focus();
      });
      cell.className = "config-actions";
      cell.append(replayButton, button);
    } else {
      cell.textContent = "Ineligible";
    }
    tr.append(cell);
    tableBody.append(tr);
  }
  byId("research-table").replaceChildren(tableHead, tableBody);
}

importText(reportInput, (text) => {
  const data = JSON.parse(text);
  const kind = modeOf(data);
  if (kind === "replay" && Array.isArray(data?.balances) && Array.isArray(data.orders) && Array.isArray(data.fills)) {
    report = data;
  } else if ((kind === "compare" || kind === "optimize") && Array.isArray(data.rows) &&
      data.rows.every((row) => row && (kind === "compare" || (Array.isArray(row.parameters) && row.test)))) {
    report = data;
  } else {
    throw new Error("Choose a Tickforge research report JSON file.");
  }
  renderReport();
});

form.addEventListener("submit", (event) => {
  event.preventDefault();
  if (!recording) {
    showError("Choose a market recording or load the sample.");
    recordingInput.focus();
    return;
  }
  const selected = mode.value;
  if (selected === "optimize" && !holdout) {
    showError("Choose a separate held-out test recording.");
    holdoutInput.focus();
    return;
  }
  showError();
  report = undefined;
  byId("report").hidden = byId("research-report").hidden = byId("export").hidden = true;
  byId("empty").hidden = false;
  setRunning(true);
  status.textContent = `Running ${modes[selected].toLowerCase()} in this browser…`;
  try {
    worker = new Worker(new URL("worker.mjs", import.meta.url), { type: "module" });
    worker.onmessage = ({ data }) => {
      finish();
      if (data.error) {
        status.textContent = `${modes[selected]} failed.`;
        showError(data.error);
        return;
      }
      report = data;
      renderReport();
      status.textContent = selected === "replay"
        ? `Replay complete · ${report.symbols} · ${report.requests} order requests.`
        : `${modes[selected]} complete.`;
    };
    worker.onerror = (event) => {
      finish();
      status.textContent = `${modes[selected]} failed.`;
      showError(event.message || "Could not start the replay worker.");
    };
    worker.postMessage({ mode: selected, recording, config: config.value, researchConfig: researchConfig.value, holdout });
  } catch (error) {
    finish();
    status.textContent = `${modes[selected]} failed.`;
    showError(error.message);
  }
});

stop.addEventListener("click", () => {
  finish();
  status.textContent = "Experiment stopped.";
  run.focus();
});
journalView.addEventListener("change", () => { page = 0; renderJournal(); });
previous.addEventListener("click", () => { page -= 1; renderJournal(); });
next.addEventListener("click", () => { page += 1; renderJournal(); });
byId("export").addEventListener("click", () =>
  download(JSON.stringify(report, null, 2), "application/json", `tickforge-${modeOf(report)}.json`));
