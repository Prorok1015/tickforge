import { expect, test, type Page } from "@playwright/test";
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { startFakeBinance, type FakeBinance, type Script } from "./fake-binance";

// Live paper trading against a local fake Binance (fake-binance.ts) that plays the
// synthetic transcript the native check uses (tests/web/live-transcript.txt). The page
// is pointed at it with ?feed=, so no test touches the real network.
async function readTranscript(): Promise<Omit<Script, "dropFirst" | "gapMs">> {
  const path = fileURLToPath(new URL("../../../tests/web/live-transcript.txt", import.meta.url));
  const script = { metadata: "", snapshots: [] as string[], connections: [] as string[][] };
  for (const line of (await readFile(path, "utf8")).split("\n")) {
    const [kind, , , ...rest] = line.split(" ");
    const payload = rest.join(" ");
    if (kind === "metadata") script.metadata = payload;
    else if (kind === "snapshot") script.snapshots.push(payload);
    else if (kind === "connecting") script.connections.push([]);
    else if (kind === "message") script.connections.at(-1)!.push(payload);
  }
  return script;
}

const threshold = () => readFile(fileURLToPath(new URL("../../../examples/threshold.toml", import.meta.url)), "utf8");

let fake: FakeBinance | undefined;
test.afterEach(async () => {
  await fake?.close();
  fake = undefined;
});

async function startLive(page: Page, script: Script): Promise<FakeBinance> {
  fake = await startFakeBinance(script);
  // Belt and braces: the real hosts are unreachable from these tests.
  await page.context().route(/binance\.vision/, (route) => route.abort());
  await page.goto(`/?feed=${encodeURIComponent(fake.url)}#live`);
  await expect(page.getByRole("heading", { name: "Live paper trading" })).toBeVisible();
  await page.locator("#live-config").fill(await threshold());
  await page.getByLabel("Duration, minutes").fill("1");
  await page.getByRole("button", { name: "Start" }).click();
  return fake;
}

test("trades live on a fake stream, reconnects, and keeps the report", async ({ page }) => {
  const exchange = await startLive(page, { ...(await readTranscript()), dropFirst: true, gapMs: 150 });
  const books = page.locator("#live-books");
  const metrics = page.locator("#live-metrics");
  const notes = page.locator("#live-notes");
  await expect(notes).toContainText("Metadata  | BTCUSDT");
  // Bought at 100.00, sold at 102.50: the same fills as the native transcript check.
  await expect(metrics).toContainText("Fills2");
  // The fake drops the first connection: FeedCore resets the book and reconnects.
  await expect(notes).toContainText("Reconnect | WebSocket: closed (1006) | retry 1/5 in 1 seconds");
  await expect(metrics).toContainText("Reconnects1");
  await expect(books).toContainText("synchronized");
  await expect(books).toContainText("102.00103.00"); // best bid and ask after the new snapshot
  expect(exchange.connections).toBe(2);
  expect(exchange.requests).toEqual(["/api/v3/exchangeInfo?symbol=BTCUSDT",
    "/api/v3/depth?symbol=BTCUSDT&limit=5000", "/api/v3/depth?symbol=BTCUSDT&limit=5000"]);

  await page.getByRole("button", { name: "Finish now" }).click();
  await expect(page.getByRole("heading", { name: "Strategy research" })).toBeVisible();
  await expect(page.locator("#metrics")).toContainText("+0.00459500 USDT");
  await expect(page.locator("#provenance")).toContainText("strategy.toml");
  await expect(page.locator("#price-chart canvas").first()).toBeVisible();
  await page.goto(`/?feed=${encodeURIComponent(exchange.url)}#reports`);
  await expect(page.locator("#history")).toContainText("Live paper trading");
  await expect(page.locator("#history")).toContainText("public Binance stream");
});

test("reports a feed that never synchronized as an error, not a report", async ({ page }) => {
  // No snapshot answers: the depth request gets HTTP 500, which is never retried blindly.
  await startLive(page, { ...(await readTranscript()), snapshots: [], dropFirst: false, gapMs: 50 });
  await expect(page.locator("#live-error")).toContainText("REST HTTP 500");
  await expect(page.getByRole("button", { name: "Start" })).toBeEnabled();
});

test("refuses a feed override that is not local", async ({ page }) => {
  await page.goto(`/?feed=${encodeURIComponent("http://example.com")}#live`);
  await page.locator("#live-config").fill(await threshold());
  await page.getByRole("button", { name: "Start" }).click();
  await expect(page.locator("#live-error")).toContainText("accepts only a local");
});

test("takes a full 5000-level snapshot", async ({ page }) => {
  // Several hundred kilobytes: received texts must not go through the small WebAssembly stack.
  const side = (first: number, step: number) =>
    Array.from({ length: 5000 }, (_, i) => [((first + step * i) / 100).toFixed(2), "1.00000000"]);
  const snapshot = JSON.stringify({ lastUpdateId: 100, bids: side(9900, -1), asks: side(10000, 1) });
  expect(snapshot.length).toBeGreaterThan(200_000);
  const transcript = await readTranscript();
  // Only the depth that bridges the snapshot and a trade: later synthetic updates assume a
  // one-level book and would cross this deep one.
  await startLive(page, { ...transcript, connections: [transcript.connections[0]!.slice(0, 2)], snapshots: [snapshot],
    dropFirst: false, gapMs: 100 });
  await expect(page.locator("#live-books")).toContainText("synchronized99.00100.00");
  await expect(page.locator("#live-metrics")).toContainText("Fills1"); // bought at 100.00
});
