import { expect, test, type Page } from "@playwright/test";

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
