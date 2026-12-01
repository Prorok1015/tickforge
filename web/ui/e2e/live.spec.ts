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

async function startLive(page: Page, script: Script, config?: string, variants?: string): Promise<FakeBinance> {
  fake = await startFakeBinance(script);
  // Belt and braces: the real hosts are unreachable from these tests.
  await page.context().route(/binance\.vision/, (route) => route.abort());
  await page.goto(`/?feed=${encodeURIComponent(fake.url)}#live`);
  await expect(page.getByRole("heading", { name: "Live paper trading" })).toBeVisible();
  await page.locator("#live-config").fill(config ?? await threshold());
  if (variants) {
    await page.getByLabel("Compare variants side by side").check();
    await page.locator("#live-variants").fill(variants);
  }
  await page.getByLabel("Duration, minutes").fill("1");
  await page.getByRole("button", { name: "Start" }).click();
  return fake;
}

test("trades live on a fake stream, reconnects, and keeps the report", async ({ page }) => {
  const exchange = await startLive(page, { ...(await readTranscript()), dropFirst: true, gapMs: 150 });
  // The panels are the engine's LiveView, the same the terminal dashboard draws.
  const result = page.locator("#live-result");
  const bot = page.locator("#live-bot");
  const market = page.locator("#live-market");
  const activity = page.locator("#live-activity");
  const notes = page.locator("#live-notes");
  await expect(notes).toContainText("Metadata  | BTCUSDT");
  await expect(activity).toContainText("Connected to Binance (public market data only)");
  // Bought at 100.00, sold at 102.50: the same fills as the native transcript check.
  await expect(activity).toContainText("Bought 0.00200 BTC at 100.00  we took the ask");
  await expect(activity.locator(".tone-good", { hasText: "Bought" })).toBeVisible();
  await expect(activity).toContainText("Sold 0.00200 BTC at 102.50  we hit the bid");
  await expect(result).toContainText("+0.0045 USDT");
  await expect(result).toContainText("1 round trips");
  await expect(bot).toContainText("rules: buy at ≤ 100.00 · sell at ≥ 102.00, never below cost");
  // The fake drops the first connection: FeedCore resets the book and reconnects.
  await expect(notes).toContainText("Reconnect | WebSocket: closed (1006) | retry 1/5 in 1 seconds");
  await expect(activity).toContainText("Connection lost; reconnecting");
  await expect(page.locator("#live-status")).toContainText("1 reconnects");
  await expect(market).toContainText("● live");
  await expect(market).toContainText("spread 1.00 USDT"); // 102.00 / 103.00 after the new snapshot
  await expect(page.locator("#live-wallet")).toContainText("100.0045");
  // Live charts, drawn from the engine's per-second series.
  await expect(page.locator("#live-price-chart canvas").first()).toBeVisible();
  await expect(page.locator("#live-equity-chart canvas").first()).toBeVisible();
  // The charts follow the whole run until the reader zooms; then a button brings it back.
  const follow = page.getByRole("button", { name: "Follow the session" });
  await expect(follow).toBeHidden();
  await page.locator("#live-price-chart").hover();
  await page.mouse.wheel(0, -300);
  await expect(follow).toBeVisible();
  await follow.click();
  await expect(follow).toBeHidden();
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
  await expect(page.locator("#live-market")).toContainText("spread 1.00 USDT"); // 99.00 / 100.00
  await expect(page.locator("#live-activity")).toContainText("Bought 0.00200 BTC at 100.00");
});

test("records a live run that replays to the same report", async ({ page }) => {
  await startLive(page, { ...(await readTranscript()), dropFirst: true, gapMs: 150 });
  await expect(page.locator("#live-activity")).toContainText("Sold 0.00200 BTC at 102.50");
  await expect(page.locator("#live-market")).toContainText("● live"); // reconnected
  await page.getByRole("button", { name: "Finish now" }).click();
  await expect(page.getByRole("status").first()).toContainText("Recorded as");

  await page.getByRole("link", { name: "Recordings" }).click();
  const entry = page.locator("#recordings li").first();
  await expect(entry).toContainText("complete");
  await expect(entry).toContainText("BTCUSDT");
  await expect(entry).toContainText("1 gap(s)");
  // The dropped connection is listed: when, on which market, and why.
  await expect(entry).toContainText("Gaps without a trusted book: BTCUSDT");
  await expect(entry).toContainText("(disconnect)");
  await entry.getByRole("button", { name: "Replay in Research" }).click();
  await page.locator("#config").fill(await threshold());
  await page.getByRole("button", { name: "Run replay" }).click();
  await expect(page.locator("#status")).toContainText("Replay complete");

  // The recording is what the engine saw, so the replay is the live run again.
  const reports = await page.evaluate(() => new Promise<Record<string, unknown>[]>((resolve, reject) => {
    const open = indexedDB.open("tickforge", 1);
    open.onerror = () => reject(open.error);
    open.onsuccess = () => {
      const all = open.result.transaction("reports").objectStore("reports").getAll();
      all.onsuccess = () => resolve((all.result as { report: Record<string, unknown> }[]).map((entry) => entry.report));
      all.onerror = () => reject(all.error);
    };
  }));
  const body = (kind: string) => {
    // kind, inputs, the settings, the recording, and how the browser treated the live run describe the run, not its result.
    const { kind: _kind, inputs: _inputs, browser: _browser, config: _config, recording: _recording, ...rest } = reports.find((report) => report.kind === kind)!;
    return rest;
  };
  expect(body("replay")).toEqual(body("live"));
  expect((body("live") as { fills: unknown[] }).fills).toHaveLength(2);
});

test("keeps an unfinished recording but does not replay it", async ({ page }) => {
  await page.goto("/#recordings");
  // A v5 session whose run ended before its footer was written.
  const cut = [
    "tickforge,5,instruments=1",
    "instrument,0,BINANCE_SPOT,BTCUSDT,base=BTC,quote=USDT,price_decimals=2,quantity_decimals=8,quote_decimals=8," +
      "price_tick=1,quantity_step=1000,min_qty=0,max_qty=0,market_step=0,max_market_qty=0,min_notional=0,market_min_notional=1",
    "reset,0,1,0,1700000000000000000,0,connecting",
    "",
  ].join("\n");
  await page.locator("#upload-recording").setInputFiles({ name: "cut.csv", mimeType: "text/csv", buffer: Buffer.from(cut) });
  await expect(page.locator("#recordings-status")).toContainText("Kept as cut.csv");
  const entry = page.locator("#recordings li", { hasText: "cut.csv" });
  await expect(entry).toContainText("incomplete");
  await expect(entry.getByRole("button", { name: "Replay in Research" })).toBeDisabled();
  await expect(entry.getByRole("button", { name: "Download" })).toBeEnabled();
  page.once("dialog", (dialog) => void dialog.accept());
  await entry.getByRole("button", { name: "Delete" }).click();
  await expect(page.locator("#recordings li", { hasText: "cut.csv" })).toHaveCount(0);
});

test("says how the browser treated a live run, and keeps it with the report", async ({ page }) => {
  await startLive(page, { ...(await readTranscript()), dropFirst: false, gapMs: 150 });
  await expect(page.locator("#live-limits")).toContainText("not for measuring latency");
  const browser = page.locator("#live-browser");
  await expect(browser).toContainText("The tab stayed in the foreground.");
  await expect(browser).toContainText("Timers on time");
  // Emulate the tab going to the background and coming back.
  const setHidden = (hidden: boolean) => page.evaluate((value) => {
    Object.defineProperty(document, "visibilityState", { value: value ? "hidden" : "visible", configurable: true });
    document.dispatchEvent(new Event("visibilitychange"));
  }, hidden);
  await setHidden(true);
  await expect(browser).toContainText("The tab is in the background");
  await expect(browser).toHaveClass(/tone-warn/);
  await setHidden(false);
  await expect(browser).toContainText("The tab was in the background 1 time(s)");
  await expect(page.locator("#live-activity")).toContainText("Bought 0.00200 BTC");
  await page.getByRole("button", { name: "Finish now" }).click();
  const note = page.locator("#browser-note");
  await expect(note).toContainText("Live run in a browser: The tab was in the background 1 time(s)");
  await expect(note).toContainText("not latency measurements");
});

test("picks up a recorded run after the page reloads, and only in one tab", async ({ page, context }) => {
  await startLive(page, { ...(await readTranscript()), dropFirst: false, gapMs: 150 });
  const activity = page.locator("#live-activity");
  await expect(activity).toContainText("Sold 0.00200 BTC at 102.50");
  await expect(page.locator("#live-result")).toContainText("1 round trips");

  // Another tab of the same browser cannot start a second run meanwhile.
  const other = await context.newPage();
  await other.goto(page.url());
  await expect(other.locator("#live-status")).toContainText("is running in another tab of this browser");
  await expect(other.getByRole("button", { name: "Start" })).toBeDisabled();
  await other.close();

  // The page goes away; the next one rebuilds the run from its recording and goes on.
  await page.reload();
  await expect(page.locator("#live-status")).toContainText("Continu");
  await expect(activity).toContainText("Sold 0.00200 BTC at 102.50"); // rebuilt, not lost
  await expect(page.locator("#live-result")).toContainText("1 round trips");
  await expect(page.locator("#live-browser")).toContainText("The page was closed or reloaded 1 time(s)");
  await expect(page.locator("#live-market")).toContainText("spread 1.00 USDT"); // a fresh snapshot after the reload
  await page.getByRole("button", { name: "Finish now" }).click();
  await expect(page.locator("#metrics")).toContainText("+0.00459500 USDT");
  await expect(page.locator("#browser-note")).toContainText("closed or reloaded 1 time(s)");

  // One recording, with the reload as a gap.
  await page.getByRole("link", { name: "Recordings" }).click();
  await expect(page.locator("#recordings li")).toHaveCount(1);
  const entry = page.locator("#recordings li").first();
  await expect(entry).toContainText("complete");
  await expect(entry).toContainText("(page reload)");
});

test("ends a run whose planned end passed while its page was away", async ({ page }) => {
  await startLive(page, { ...(await readTranscript()), dropFirst: false, gapMs: 150 });
  await expect(page.locator("#live-activity")).toContainText("Sold 0.00200 BTC at 102.50");
  // As if the page came back after the planned end.
  await page.evaluate(() => {
    const key = "tickforge.live.active";
    const active = JSON.parse(localStorage.getItem(key)!) as { deadlineUnixMs: number };
    localStorage.setItem(key, JSON.stringify({ ...active, deadlineUnixMs: Date.now() - 1000 }));
  });
  await page.reload();
  await expect(page.locator("#live-status")).toContainText("reached its planned end");
  await expect(page.getByRole("heading", { name: "Strategy research" })).toBeVisible();
  await expect(page.locator("#metrics")).toContainText("+0.00459500 USDT");
  await expect(page.locator("#status")).toContainText("Recorded as");
});

test("pauses, closes, resumes, and stops a run by hand, as the engine allows", async ({ page }) => {
  const transcript = await readTranscript();
  // The market holds still after the buy: depth, a trade, a new best bid.
  await startLive(page, { ...transcript, connections: [transcript.connections[0]!.slice(0, 3)], dropFirst: false, gapMs: 100 });
  const activity = page.locator("#live-activity");
  const bot = page.locator("#live-bot");
  await expect(activity).toContainText("Bought 0.00200 BTC at 100.00");
  const pause = page.getByRole("button", { name: "Pause buying" });
  const resume = page.getByRole("button", { name: "Resume" });
  const close = page.getByRole("button", { name: "Close position" });
  const kill = page.getByRole("button", { name: "Kill switch" });
  await expect(resume).toBeHidden();
  await pause.click();
  await expect(bot).toContainText("Paused by you");
  await expect(resume).toBeVisible();
  await expect(pause).toBeHidden();
  await close.click();
  await expect(activity).toContainText("Closing the position at market (by you)");
  await expect(activity).toContainText("Sold 0.00200 BTC");
  // Nothing left to sell: the engine says so, and the button follows.
  await expect(close).toBeDisabled();
  await expect(close).toHaveAttribute("title", "no free position to close");
  await resume.click();
  await expect(activity).toContainText("Resumed by you");
  page.once("dialog", (dialog) => void dialog.accept());
  await kill.click();
  await expect(bot).toContainText("Stopped by you (kill switch)");
  for (const button of [kill, close]) await expect(button).toBeDisabled();
  await page.getByRole("button", { name: "Finish now" }).click();
  await expect(page.locator("#metrics")).toContainText("Simulated fills2");
});

test("cancels a resting order by hand", async ({ page }) => {
  const transcript = await readTranscript();
  // threshold_maker: the same strategy with a post-only bid that rests in the book.
  await startLive(page, { ...transcript, connections: [transcript.connections[0]!.slice(0, 1)], dropFirst: false, gapMs: 100 },
    (await threshold()).replace('type = "threshold"', 'type = "threshold_maker"'));
  const orders = page.locator("#live-orders");
  await expect(orders).toContainText("#1");
  await orders.getByRole("button", { name: "Cancel" }).click();
  await expect(page.locator("#live-activity")).toContainText("Cancelling order #1 (by you)");
  await expect(orders).toBeHidden();
});

test("runs variants side by side and compares them while they trade", async ({ page }) => {
  const variants = await readFile(fileURLToPath(new URL("../../examples/threshold-compare.toml", import.meta.url)), "utf8");
  await startLive(page, { ...(await readTranscript()), dropFirst: false, gapMs: 150 }, undefined, variants);
  const table = page.locator("#live-variants-table");
  await expect(table.locator("tbody tr")).toHaveCount(3);
  await expect(table).toContainText("standard fees (baseline)");
  // Bought at 100.00 and sold at 102.50 in every variant; only the fees differ.
  await expect(table).toContainText("+0.00500000"); // zero fees
  await expect(table).toContainText("+0.00459500"); // standard fees
  await expect(page.locator("#live-compare-chart canvas").first()).toBeVisible();
  // Show another variant in detail.
  await table.getByRole("row", { name: /zero fees/ }).click();
  await expect(page.locator("#live-result-title")).toHaveText("Result · zero fees");
  await expect(page.locator("#live-result")).toContainText("+0.0050 USDT");
  await page.getByRole("button", { name: "Finish now" }).click();
  await expect(page.locator("#research-summary")).toContainText("run live side by side");
  await expect(page.locator("#research-table")).toContainText("zero fees");
  await expect(page.locator("#comparison-chart canvas").first()).toBeVisible();
});

test("checks a live run against other execution assumptions", async ({ page }) => {
  await startLive(page, { ...(await readTranscript()), dropFirst: false, gapMs: 150 });
  await expect(page.locator("#live-activity")).toContainText("Sold 0.00200 BTC at 102.50");
  await page.getByRole("button", { name: "Finish now" }).click();
  await expect(page.locator("#metrics")).toContainText("+0.00459500 USDT");
  const check = page.getByRole("button", { name: "Check against execution assumptions" });
  await expect(check).toBeEnabled();
  await check.click();
  await expect(page.locator("#status")).toContainText("Comparison complete");
  // "as run" replays the recording with the run's own settings: the live result again.
  const table = page.locator("#research-table");
  await expect(table).toContainText("as run");
  await expect(table.getByRole("row", { name: /as run/ })).toContainText("+0.00459500");
  await expect(table.getByRole("row", { name: /fees: 0.2% taker/ })).toContainText("-0.00040500");
  await expect(page.locator("#research-summary")).toContainText("under other execution assumptions");
});
