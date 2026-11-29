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
  const train = messages.filter((message) => message.type === "progress" && message.phase === "train");
  expect(train.at(-1)).toMatchObject({ done: 3, total: 3 });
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
