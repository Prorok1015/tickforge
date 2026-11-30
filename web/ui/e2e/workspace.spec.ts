import { expect, test, type Page } from "@playwright/test";
import { createHash } from "node:crypto";
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";

async function loadSample(page: Page): Promise<void> {
  await page.goto("/");
  await page.getByRole("button", { name: "Load sample" }).click();
  await expect(page.getByRole("status")).toHaveText("Sample inputs loaded.");
}

test("replays the sample in the browser engine", async ({ page }) => {
  await loadSample(page);
  await page.getByRole("button", { name: "Run replay" }).click();
  await expect(page.getByRole("status")).toContainText("Replay complete");
  const metrics = page.locator("#metrics");
  await expect(metrics).toContainText("+0.00179800 USDT");
  await expect(metrics).toContainText("100.00179800 USDT");
  await page.getByLabel("Journal view").selectOption("fills");
  await expect(page.locator("#journal-body tr")).toHaveCount(2);
  // Charts with the attribution the chart library's license asks for.
  await expect(page.locator("#price-chart canvas").first()).toBeVisible();
  await expect(page.locator("#equity-chart canvas").first()).toBeVisible();
  await expect(metrics).toContainText("Max drawdown");
  await expect(page.getByRole("link", { name: /TradingView Lightweight Charts/ })).toBeVisible();
});

const seriesReport = (series?: object) => JSON.stringify({
  format: "tickforge-report", version: 1, kind: "replay", engine: { version: "test" },
  events: "9", requests: "0", symbols: "BTCUSDT", home_asset: "USDT", equity: "99.50", pnl: "-0.50",
  balances: [], orders: [], fills: [], ...(series ? { series } : {}),
});

test("charts a report's series with its gaps and the exact drawdown", async ({ page }) => {
  await page.goto("/");
  // Equity peaks at 101.00 and falls to 99.50: a 1.50 drawdown from the running peak.
  // Seconds 2-3 had no trusted book; second 1 was quiet.
  await page.locator("#open-report").setInputFiles({ name: "series.json", mimeType: "application/json",
    buffer: Buffer.from(seriesReport({
      start_unix_ns: "1700000000000000000", initial_equity: "100.00",
      prices: [{ symbol: "BTCUSDT", t: [0, 4], open: ["100.00", "101.50"], high: ["100.50", "101.50"],
        low: ["99.50", "101.00"], close: ["100.00", "101.00"], bid: ["99.90", "100.90"], gaps: [{ from: 2, to: 4 }] }],
      equity: { t: [0, 4, 5], equity: ["101.00", "100.00", "99.50"], pnl: ["+1.00", "+0.00", "-0.50"],
        unrealized: ["+1.00", "+0.00", "-0.50"], gaps: [{ from: 2, to: 4 }] },
    })) });
  await expect(page.locator("#metrics")).toContainText("1.50 USDT (1.49%)");
  await expect(page.locator("#price-note")).toContainText("1 stretch(es) without a trusted book");
  await expect(page.locator("#price-chart canvas").first()).toBeVisible();
});

test("opens a report without series and says how to get charts", async ({ page }) => {
  await page.goto("/");
  await page.locator("#open-report").setInputFiles({ name: "old.json", mimeType: "application/json",
    buffer: Buffer.from(seriesReport()) });
  await expect(page.locator("#charts-missing")).toBeVisible();
  await expect(page.locator("#charts")).toBeHidden();
});

test("compares fee scenarios against the baseline", async ({ page }) => {
  await loadSample(page);
  await page.getByLabel("Mode").selectOption("compare");
  await page.getByRole("button", { name: "Compare scenarios" }).click();
  await expect(page.getByRole("status")).toHaveText("Comparison complete.");
  const table = page.locator("#research-table");
  await expect(table).toContainText("(baseline)");
  await expect(table).toContainText("+0.00020200");
  await expect(table).toContainText("-0.00080800");
  // One equity curve per scenario on one chart.
  await expect(page.locator("#comparison-chart canvas").first()).toBeVisible();
});

test("searches parameters on train and checks them on the held-out recording", async ({ page }) => {
  await loadSample(page);
  await page.getByLabel("Mode").selectOption("optimize");
  await page.getByRole("button", { name: "Search parameters" }).click();
  await expect(page.getByRole("status")).toHaveText("Parameter search complete.");
  const firstRow = page.locator("#research-table tbody tr").first();
  await expect(firstRow).toContainText("strategy.buy_below=100.00");
  await expect(firstRow).toContainText("+0.00579420");
  await expect(page.locator("#research-table")).toContainText("Ineligible");
  // The heat map covers the whole grid: one parameter, three values, one ineligible.
  const heatmap = page.locator("#heatmap");
  await expect(heatmap.locator("thead th")).toHaveText(["strategy.buy_below", "99.00", "100.00", "101.00"]);
  await expect(heatmap.locator("td.heat-best")).toHaveText("+0.00179800");
  await expect(heatmap.locator("td.heat-ineligible")).toHaveCount(1);
  await expect(page.locator("#scatter circle").first()).toBeVisible();
});

test("folds a third parameter into the heat map and lets the reader pick the axes", async ({ page }) => {
  await page.goto("/");
  const row = (rank: number, eligible: boolean, score: string, parameters: string[]) =>
    ({ rank: String(rank), eligible, score, train: score, round_trips: eligible ? "3" : "0", parameters });
  const grid = [
    row(1, true, "+2.00", ["a=1", "b=x", "c=10"]), row(2, true, "+1.00", ["a=1", "b=x", "c=20"]),
    row(3, true, "+0.50", ["a=2", "b=x", "c=10"]), row(4, true, "-1.00", ["a=2", "b=y", "c=10"]),
    row(5, false, "+0.00", ["a=1", "b=y", "c=10"]),
  ];
  await page.locator("#open-report").setInputFiles({ name: "search.json", mimeType: "application/json",
    buffer: Buffer.from(JSON.stringify({ format: "tickforge-report", version: 1, kind: "optimize",
      engine: { version: "test" }, home_asset: "USDT", candidate_count: "5", grid,
      rows: grid.slice(0, 2).map((r) => ({ ...r, train: "+1.50", test: { pnl: "+0.10", fees: "0", drawdown: "0", round_trips: "1" } })),
    })) });
  const heatmap = page.locator("#heatmap");
  // Columns a, rows b; c is folded and the cell a=1,b=x shows its best candidate.
  await expect(page.locator("#heat-note")).toContainText("1 other parameter(s) folded");
  await expect(heatmap.locator("td.heat-best")).toHaveText("+2.00");
  await expect(heatmap.locator("td")).toHaveText(["+2.00", "+0.50", "+0.00", "-1.00"]);
  await page.getByLabel("Rows", { exact: true }).selectOption({ label: "c" });
  await expect(heatmap.locator("tbody th")).toHaveText(["10", "20"]);
  // Two leaders with the same results share one labelled point.
  await expect(page.locator("#scatter .point")).toHaveCount(1);
  await expect(page.locator("#scatter .point text")).toHaveText("1–2");
});

test("reports an engine error instead of failing silently", async ({ page }) => {
  await loadSample(page);
  await page.locator("#config").fill("version = 1\n[strategy]\ntype = \"nonsense\"\n");
  await page.getByRole("button", { name: "Run replay" }).click();
  await expect(page.getByRole("alert")).toBeVisible();
  await expect(page.getByRole("status")).toHaveText("Replay failed.");
});

test("exports a version 1 report that names its inputs by SHA-256", async ({ page }) => {
  await loadSample(page);
  await page.getByRole("button", { name: "Run replay" }).click();
  await expect(page.getByRole("status")).toContainText("Replay complete");
  await expect(page.locator("#provenance")).toContainText("threshold-market.csv");
  const [download] = await Promise.all([
    page.waitForEvent("download"),
    page.getByRole("button", { name: "Export JSON" }).click(),
  ]);
  const report = JSON.parse(await readFile(await download.path(), "utf8"));
  expect(report).toMatchObject({ format: "tickforge-report", version: 1, kind: "replay", pnl: "+0.00179800" });
  const sample = await readFile(fileURLToPath(new URL("../../../examples/threshold-market.csv", import.meta.url)));
  expect(report.inputs.recording).toEqual({
    name: "threshold-market.csv",
    bytes: sample.byteLength,
    sha256: createHash("sha256").update(sample).digest("hex"),
  });
});

test("refuses a report without the version 1 envelope", async ({ page }) => {
  await page.goto("/");
  await page.locator("#open-report").setInputFiles({
    name: "old.json", mimeType: "application/json", buffer: Buffer.from(JSON.stringify({ mode: "compare", rows: [] })),
  });
  await expect(page.getByRole("alert")).toHaveText("Choose a Tickforge report JSON file.");
});

test("reports progress while a parameter search runs", async ({ page }) => {
  // Record every message the page receives from its engine workers.
  await page.addInitScript(() => {
    const seen: unknown[] = [];
    (window as unknown as { engineMessages: unknown[] }).engineMessages = seen;
    const Original = window.Worker;
    window.Worker = class extends Original {
      constructor(url: string | URL, options?: WorkerOptions) {
        super(url, options);
        this.addEventListener("message", (event) => seen.push(event.data));
      }
    };
  });
  await loadSample(page);
  await page.getByLabel("Mode").selectOption("optimize");
  await page.getByRole("button", { name: "Search parameters" }).click();
  await expect(page.getByRole("status")).toHaveText("Parameter search complete.");
  await expect(page.locator("#progress")).toBeHidden();
  // Only run-worker messages carry a type; the config validator answers too.
  const messages = (await page.evaluate(() => (window as unknown as { engineMessages: { type?: string; phase?: string; done?: number; total?: number }[] }).engineMessages))
    .filter((message) => message.type !== undefined);
  // Progress is the share of the recording read; each training worker reads it to the end.
  const train = messages.filter((message) => message.type === "progress" && message.phase === "train");
  expect(train.at(-1)!.total).toBeGreaterThan(0);
  expect(train.at(-1)!.done).toBe(train.at(-1)!.total);
  // The search is split over workers: one check step, then one train step per worker.
  const cores = await page.evaluate(() => navigator.hardwareConcurrency);
  const steps = messages.filter((message) => message.type === "step").length;
  expect(steps - 1).toBe(Math.max(1, Math.min(8, cores - 1, 3)));
  expect(messages.findIndex((message) => message.phase === "train"))
    .toBeLessThan(messages.findIndex((message) => message.phase === "test"));
  expect(messages.at(-1)?.type).toBe("result");
});

test("checks the config while it is typed and names the wrong key", async ({ page }) => {
  await loadSample(page);
  const config = page.locator("#config");
  const original = await config.inputValue();
  await config.fill(original.replace('type = "threshold"', 'type = "mean_reversion"\nwindow = "10m"'));
  const message = page.locator("#config-error");
  await expect(message).toBeVisible();
  await expect(message).toContainText("config strategy.");
  await expect(config).toHaveAttribute("aria-invalid", "true");
  await config.fill(original);
  await expect(message).toBeHidden();
  await expect(config).toHaveAttribute("aria-invalid", "false");
});

test("keeps an unsaved config across a reload", async ({ page }) => {
  await loadSample(page);
  await page.locator("#config").fill("version = 1\n# my draft\n");
  await page.reload();
  await expect(page.locator("#config")).toHaveValue("version = 1\n# my draft\n");
  await expect(page.getByRole("status")).toHaveText("Restored your last unsaved configuration.");
});

test("opens a catalog strategy in research", async ({ page }) => {
  await page.goto("/#strategies");
  await expect(page.getByRole("heading", { name: "Strategies", level: 1 })).toBeVisible();
  const card = page.locator("#catalog li").filter({ hasText: "Mean reversion" }).first();
  await card.getByRole("button", { name: "Open in Research" }).click();
  await expect(page).toHaveURL(/#research$/);
  await expect(page.locator("#config")).toHaveValue(/type = "mean_reversion"/);
  await expect(page.getByRole("status")).toContainText("Opened Mean reversion.");
});

test("keeps every run in reports and opens it again", async ({ page }) => {
  await loadSample(page);
  await page.getByRole("button", { name: "Run replay" }).click();
  await expect(page.getByRole("status")).toContainText("Replay complete");
  await page.getByRole("navigation").getByRole("link", { name: "Reports" }).click();
  const entry = page.locator("#history li").first();
  await expect(entry).toContainText("P&L +0.00179800 USDT");
  await expect(entry).toContainText("threshold-market.csv");
  await page.reload();
  await page.locator("#history li").first().getByRole("button", { name: "Open" }).click();
  await expect(page).toHaveURL(/#research$/);
  await expect(page.locator("#metrics")).toContainText("+0.00179800 USDT");
  await page.getByRole("navigation").getByRole("link", { name: "Reports" }).click();
  await page.locator("#history li").first().getByRole("button", { name: "Delete" }).click();
  await expect(page.locator("#history-empty")).toBeVisible();
});
