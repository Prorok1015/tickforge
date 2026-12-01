# Browser-only research workspace

The web client uses the existing C++ replay and simulation engine, compiled to
WebAssembly. A Web Worker reads selected Tickforge CSV recordings and editable
TOML configuration. The workspace runs replay, scenario comparison, and parameter
search. Reports can be opened or exported as JSON. Scenario and eligible search
candidate configurations can be loaded into replay or downloaded as TOML.
User recordings and configurations stay in browser memory.
The browser application lives in the top-level `web/` directory and uses the
shared C++ libraries from `src/`: `web/engine/` is the C++ bridge compiled to
`tickforge-research.mjs`/`.wasm`, and `web/ui/` is the TypeScript interface built with
Vite.

The sections of the page never talk to workers themselves: they ask a `Backend`
(`src/backend/backend.ts`) for research runs, live runs, and recordings, and get report
format v1, LiveView panels, and recording summaries back. `LocalBackend` runs it all in
this browser. A tickforge server can later be another backend with the same data, for
accounts given access to it; a guest always has the local one. Only the config check
while typing stays in the browser whatever the backend.

## Build and run

Activate an Emscripten SDK with a C++20 standard library that supports
`std::format`, and install Node.js 20 or newer. From the repository root, build the
engine; CMake writes it and the sample inputs to `out/build/web/web/public`:

```sh
emcmake cmake -S . -B out/build/web -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/build/web
```

Then build and serve the interface. Vite uses the engine directory as its public
assets; set `TICKFORGE_ENGINE_DIR` if the engine was built elsewhere:

```sh
cd web/ui
npm ci
npm run dev        # development server with reload, http://localhost:5173
npm run build      # type check and production build into web/ui/dist
npm run preview    # serve the production build, http://localhost:4173
```

Open the workspace, choose **Load sample**, and
select **Run replay**. The sample should produce four market events, two fills,
an ending equity of `100.00179800 USDT`, and P&L of `+0.00179800 USDT`.
The HTTP server only serves static assets.

Switch to **Compare scenarios** to compare the three fee assumptions against
the standard-fee baseline. In **Parameter search**, the sample supplies a separate
held-out recording. Candidates are ranked on the training data. Test metrics
are displayed separately. The workspace rejects identical files and overlapping
recording ranges when timestamps are available.

The browser accepts built-in strategy policies configured through TOML. To
verify the research bridge on the native toolchain, configure a native build with
`-DTICKFORGE_BUILD_WEB_REPLAY_CHECK=ON` and run `ctest -R web_ --output-on-failure`.
To test the interface in a real browser, build the engine and the interface, then
run the Playwright suite (`npx playwright install chromium` once):

```sh
cd web/ui
npm run build
npm run e2e
```

The workspace has five sections. **Research** runs replay, comparison, and search
and shows the results. **Live** runs paper trading on the public Binance stream (see
below). **Recordings** keeps market recordings in this browser. **Strategies** lists ready configurations of the built-in
strategies (`web/examples/catalog.json`) with what each needs; *Open in Research*
puts the config into the editor. **Reports** keeps the last 20 runs of this browser
in IndexedDB, newest first, to reopen, export as JSON, or delete; it can also open a
report file.

While a run goes on, the engine posts its progress from the Web Worker: the share of
the recording read, while replaying, comparing scenarios, training candidates, or
testing the leaders. The page shows it as a progress bar and a status line; **Stop**
ends the workers at once.

### Large recordings

Recordings of hundreds of megabytes stay out of memory:

- Workers read a chosen file or a library recording in place through Emscripten's
  `WORKERFS`; it is never copied into the page or the engine. Reads go through a
  1 MiB buffer (`RecordingFile`), since every read is a slice of the browser file.
- Comparisons and searches run all their candidates in one pass over a recording
  (`research::run_streamed`): events are read once, in batches of 16384, and each run
  takes a whole batch while its books are warm in the cache. Memory holds the runs
  and one batch, not the recording. The results are those of `run_strategy` over a
  loaded session, which the native commands use.
- A parameter search is split over several workers, like `optimize --threads`: one
  checks the recordings and tells the grid size, each trains candidates
  `i % workers`, and one ranks every result and tests the leaders in one pass. The
  engine ranks, so the report does not depend on how the work was split. The page
  uses up to eight workers, one fewer than the processor's cores.
- The engine hashes inputs for the report's provenance while reading them in pieces.
- A worker's WebAssembly memory may grow to 4 GiB. Past that, the run reports that
  the engine ran out of memory, with what to try, instead of a bare `std::bad_alloc`.

On a 101 MB training and a 67 MB held-out hour of BTCUSDT, a 36-candidate search took
13 s in Chromium with eight workers (the native `optimize` takes 17 s on one thread,
8 s on eight), and replaying the 101 MB hour 2.4 s; both reports equal the native
engine's.

Inputs are checked while they are typed. A long-lived worker keeps the engine
loaded and asks it to parse the strategy config against the recording's instruments
(read from the first 64 KiB of the file, its header) and the comparison or search
file, without running anything. The message names the key, as the CLI does
(`config strategy.window: …`), and appears under the field it concerns. Unsaved
editor contents are kept in the browser's local storage and restored on the next
visit.

## Report format, version 1

Every report the workspace produces, exports, or opens is JSON with one envelope:

```json
{
  "format": "tickforge-report",
  "version": 1,
  "kind": "replay",
  "engine": { "version": "0.1.0" },
  "inputs": {
    "recording": { "name": "threshold-market.csv", "bytes": 512, "sha256": "…" },
    "config": { "name": "strategy.toml", "bytes": 640, "sha256": "…" }
  },
  "home_asset": "USDT"
}
```

- `kind` is `replay`, `compare`, `optimize`, or `live`; the remaining fields depend on
  it. A replay has `events`, `requests`, `symbols`, `balances`, `orders`, `fills`,
  `equity`, and `pnl`; comparisons and searches have `rows`. A live run has a replay's
  body; its `inputs` name only the config, since nothing was read from a file, and a
  live run in the browser also has `browser` (see Limits), whose `away` lists the
  stretches when its page was closed or reloaded, its exact settings under `config`,
  and the name of its recording under `recording`. A comparison of a recording that
  holds manual commands says how many it skipped under `skipped_controls`.
- Money, prices, and quantities are exact decimal strings; fills also carry the
  integer atoms (`price_atoms`, `quantity_atoms`, `fee_atoms`).
- A value that does not exist is an absent key, never a placeholder: without a
  trusted bid there is no `equity` or `pnl`.
- Orders carry `type`, `limit_price` (limit orders), `submitted_ns`, and
  `reported_ns`; fills carry `executed_ns`. All are session (elapsed) nanoseconds.
- A replay has `series` for charts, in whole seconds of session time `t`:
  - `prices`: one entry per instrument with one-second candles of the mid price
    (`open`, `high`, `low`, `close`; one more decimal when the mid falls between
    ticks) and the closing trusted `bid`, the price equity is valued at;
  - `equity`: equity, total `pnl`, and `unrealized` PnL at the end of each second,
    sampled only while every book is trusted, so a stale mark is never drawn;
  - `initial_equity`, the start of the drawdown peak, and `start_unix_ns`, the first
    event's receive time that labels the axis.
  A comparison row carries the same `series` without `prices`: each scenario's
  equity. A search report adds `grid`: every candidate in rank order with `rank`,
  `eligible`, `score`, `train`, `round_trips`, and `parameters`, but no test result,
  since only the leaders are checked on the held-out recording.
  A row exists only for seconds with a value. `gaps` lists the stretches without a
  trusted book (`from`, and `to` unless it lasted to the end); a second with neither
  a row nor a gap was quiet, and its value carries over. Series are optional: an older
  report without them is still version 1 and opens without charts.
- `inputs` lists everything the run read (`recording`, `config`, and `research` or
  `holdout` when used) with its size and SHA-256, so a report can be traced to its
  exact inputs and the run repeated. The engine produces the report body; the page
  adds `inputs`.
- The CLI writes the same format: `tickforge paper|strategy SESSION --config FILE
  --report-json FILE.json` (a new file only). Its `inputs` names the recording and
  config by file name and adds `overrides`, the `--set` values in order. The
  `web_replay_cli_parity` check requires the CLI and web reports, without `inputs`, to
  be the same JSON.
- **Open JSON** accepts only this format and version; anything else is refused
  with a message instead of being shown half-read.

## Charts

A replay with `series` shows two charts with one time axis; scrolling or zooming
one moves the other.

- **Price**: candles of the mid price with the trusted bid as a thin line. Fills sit
  at their price: buys under it, sells over it, arrows for taker and circles (`M`)
  for maker fills. Limit orders are dashed lines at their limit price from
  submission to their last report (the first 150 are drawn). A square marks where
  the book stopped being trusted between two values.
- **Equity, P&L, and drawdown**: equity, closed (realized) and open (unrealized) P&L,
  and the drawdown, `equity − peak`, where the peak is the highest equity up to that
  moment, starting from the initial equity. Using only the past keeps it free of
  look-ahead. **Max drawdown** in the metrics is the deepest point, exact, with its
  share of the peak it fell from.

A comparison shows the equity of every scenario on one chart, the baseline drawn
thicker: where the curves part shows when an assumption starts to matter.

A parameter search shows two views:

- **Training score by parameter**: a heat map over two parameters that vary (picked
  in the menus), coloured by score, green for gains and red for losses. With more
  parameters, each cell shows its best candidate and the note says how many were
  folded. The first-ranked cell is outlined; candidates with too few round trips are
  striped and faint but keep their colour, so a plateau of good neighbours and a lone
  spike look different.
- **Train against held-out P&L**: one point per shown candidate on equal axes with the
  `test = train` diagonal. Points well under it did well on train only, which is
  what overfitting looks like. Candidates with the same results share a point.

The engine samples once per second. **Auto** groups the seconds into the smallest
interval (1 s, 5 s, 15 s, 30 s, 1 min, …) that gives about one candle per three pixels;
the interval menu picks one directly. Candles keep their open, high, low, and close;
equity keeps the last value and the deepest drawdown of each interval. A quiet
interval carries the last value; one after a stretch without a trusted book stays
empty, so lines break rather than show values nobody saw.

The charts use [TradingView Lightweight Charts™](https://www.tradingview.com/)
(Apache-2.0), Copyright © TradingView, Inc. Its license asks for an attribution
notice and a link on the page; the page shows both.

## Live paper trading

**Live** runs a strategy on the public Binance Spot depth and trade stream, with
simulated execution and virtual funds: no keys, no account, no orders. Choose the
markets (comma-separated symbols), a duration, and a strategy config (*Use the
Research config* copies the one from Research), then **Start**. **Finish now** ends
the run early as planned: every book is reset with `shutdown` and the report opens in
Research and is kept in Reports.

The browser is one more driver of the engine's feed logic, not a second
implementation of it:

- A dedicated worker (`src/engine/live-worker.ts`) owns what only a browser can do:
  the WebSocket to `data-stream.binance.vision`, `fetch` to `data-api.binance.vision`
  (both serve browsers), the clocks, and the timers.
- Every received text goes to the engine (`web/engine/live.cpp`, `tickforge_live_*`)
  with the time it arrived. There `FeedCore` — the same C++ as the native `live`
  command (`src/adapters/binance/protocol`) — parses it, numbers the event, keeps the
  books synchronized, and decides which depth snapshot to fetch, when the feed is
  stale, how long to wait before reconnecting, and when to give up. The engine
  session trades on the events exactly as in a replay.
- Times cross as decimal nanosecond strings: the wall clock (`Date.now()`) labels
  events, and `performance.now()` since the start is the session's monotonic time,
  like the native `steady_clock`. Large texts (a 5000-level snapshot is several
  hundred kilobytes) are copied to the WebAssembly heap, not passed on its small stack.
- The worker sends the state four times a second; the page redraws only then, never
  once per event. The panels — result, bot (or strategies), market, wallet, activity —
  are the engine's `LiveView` (`src/live_view`), the same content the terminal
  dashboard of `tickforge live` draws; the page only turns each line's tone into a
  color. The market panel shows ten levels per side with our resting orders marked.
- The charts (price candles with our fills and resting orders, equity, P&L, and
  drawdown) use the per-second series of the report journal, so they match the chart
  of the finished report. Each state carries only what is new: series rows from the
  last one the page has (that second may have gone on), new order reports and fills.
  Charts redraw once a second and follow the whole run until the reader scrolls or
  zooms one; **Follow the session** returns to the whole run.

### How much the result depends on the execution model

A live report offers **Check against execution assumptions**: the run's recording goes
to a comparison in Research with the run's exact settings (the report keeps them under
`config`, and its recording under `recording`) and
`web/examples/assumptions-sensitivity.toml`. Its baseline, "as run", has no overrides,
so it is the live run again; the other scenarios replay the same market with a
250 ms link, the `proportional` and `trade_through` queue models, and a higher taker
fee. A result that vanishes under stricter assumptions says more about the simulation
than about the strategy. A comparison skips a recording's manual commands (they
belong to the run that was steered) and says how many under `skipped_controls`; then
"as run" is the market without them.

A replay of the recording alone would only repeat the run: it is equal by
construction. Checking the queue and slippage models against real fills needs testnet
(stage E of the [platform plan](platform-plan.md)).

### Variants side by side

**Compare variants side by side** runs the scenarios of a comparison file (Research's
format: `[[scenario]]` with a name and overrides, one baseline) on the same live
stream. Each is a `research::StrategyRun` with its own session, journal, and LiveView,
fed the same events, so their metrics are the ones a comparison in Research computes.
The Live section shows a row per variant (P&L, against the baseline, round trips,
fills, state), a chart of every variant's equity, and the panels and charts of the
variant chosen in the table.

Manual commands go to every variant, each taking what applies to it (a paused variant
is not paused again; a variant without a position has nothing to close), and they are
recorded once. Cancelling one order is refused in a comparison, since every variant has
its own orders. A recorded command applies the same way in every replay
(`Session::apply_recorded`), so `tickforge strategy` with a variant's overrides on the
recording gives that variant's row. The run ends in a compare report (`"live": true`)
with the same rows as Research's comparison of its recording, as long as no command was
given by hand (Research replays the market only). A reload continues every variant.

### Manual control

The Live section can steer a run by hand: **Pause buying** (and **Resume**), **Close
position**, **Kill switch** (with a confirmation; it stops trading for the rest of the
session), and **Cancel** on each of our open orders. The page decides nothing: each
state says which commands the engine would refuse and why, so buttons are enabled and
titled from that, and a command goes to the engine as an intent. The engine
(`Session::control`) checks it again, records an accepted one in the session (format
v6, after the last market event), then applies it; a refused one changes nothing.
Pause and the kill switch are the risk states `reduce_only` and `halted` with the
trigger `manual`, so the report tells them from a loss limit; a manual close is an
order with the signal `manual_close`: our resting sells on that market are withdrawn
first, and once their cancels are confirmed (at once, or after the report latency on a
later event) the whole position is sold at market. The activity says what was done, the same lines
the terminal dashboard prints. Replaying the recording, in the browser or with
`tickforge strategy`, applies the commands at the same point, and a reload keeps
them.

### Reloads and other tabs

A recorded run survives its page: when the tab reloads or is closed and opened again,
the Live section picks the run up. The page keeps the run's description (config,
markets, planned end, recording, browser health) in local storage while it goes on.
The next page reads the recording without its footer up to its last whole line
(`replay_unfinished`: a row cut short by the reload is dropped), feeds it through a new
session exactly as the live run did — so balances, open orders, the strategy's own
state (averages, warm-up), the journal, and the panels are what they were — and
records on from there. The books are reset with `page_reload`, the feed connects
again, and the run continues to its planned end on the wall clock; a page opened after
that end only ends the run and gives its report. Session time goes on from the last
recorded event plus the time the page was away, so it never runs backwards, and the
recording stays one session that replays to the continued run's report. Resting
orders could not fill while nobody watched; when the book is back they join behind
visible depth, or fill if the price passed them, as after a native `--state` restart.

One tab owns the run: it holds a Web Lock while the run goes on, and the browser
releases it when the tab goes away. Another tab of the same browser says the run is
going on elsewhere and cannot start one. A run that was not recorded cannot be
continued; the page says so.

### Recordings

With **Record this session in the browser** (on by default), a live run is recorded in
session format v6 by the engine's `SessionRecorder` — the same code and the same
order as `tickforge live --record`: the venue's instruments in the header, then every
event before it takes effect, then the footer when the run ends. The worker appends
the recorded text to a file in the Origin Private File System (a `recordings`
directory private to this site in this browser) four times a second and flushes it
once a second. The file is named after its start (UTC) and its markets.

Replaying such a recording gives the live run's report again (only `kind` differs):
the recording holds exactly the events the engine saw, with their receive times and
resets. The native check (`ctest -R web_live`) and the Playwright suite both test this.

**Recordings** lists them, newest first, with the engine's summary: markets, start,
duration, events and trades, gaps, size, and whether the recording is complete. A gap
is a stretch where a book that was trusted stopped being trusted (a disconnect, a
stale feed, a sequence gap) until it was synchronized again, judged by the engine's
own `BookTracker`; the start before the first snapshot and the shutdown are not gaps.
The first gaps are listed with their market, session time, and reason; replays and
charts leave them blank. The engine reads each file in
place through Emscripten's `WORKERFS`, without copying it. A recording without its
footer — the tab closed or the run failed — is kept and marked incomplete: it can be
downloaded or deleted, but not replayed, as the CLI also refuses it. **Add a
recording file** copies a CSV into the library; **Replay in Research** selects a
recording there.

### Limits

Browser live mode is for paper trading and watching a strategy, not for measuring
latency; the page says so above the session form. Browsers slow down timers in
background tabs and may freeze them: the once-a-second staleness check and the planned
end can come late, and a frozen tab receives the messages that waited in a burst.
Receive times are when the browser handed a message to the page, on a clock it
coarsens. Real measurements need a server near the exchange (stage F of the
[platform plan](platform-plan.md)).

The worker measures how the browser treats a run instead of assuming: when the tab is
in the background (the page reports visibility changes) and how late its own
quarter-second timer fires; a timer a second or more late counts as a stall. The Live
section shows it during the run, and the live report keeps it under `browser`
(`hidden`, `background` spans in session nanoseconds, `late_max_ms`, `stalls`,
`stalled_ms`); Research shows it under the report's metrics.

Live tests never touch the network. `e2e/fake-binance.ts` is a local stand-in exchange
(HTTP and a minimal WebSocket server) that plays `tests/web/live-transcript.txt`; the
page connects to it with `?feed=http://127.0.0.1:PORT`, which accepts only a local
address. The native check (`ctest -R web_live`) drives the same API with the same
transcript.

## Roadmap

The [platform plan](platform-plan.md) describes the path from this prototype to
the main web workspace: browser live paper trading and recording, charts, a native
server, testnet, and real latency measurements.

Future work also includes local authoring and sandboxed execution of custom strategy
code. The compiled engine and the user strategy will be separate WebAssembly
modules; the browser runs the strategy module with its own WebAssembly engine, so
an instrumentation pass (gas metering) must keep the instruction budget of native
runs.

Future server phases can consume versioned strategy packages for Paper, Testnet,
and explicitly approved production execution. Those phases are outside this web
client milestone, along with exchange credentials, order submission, and server
compilation. Native strategy builds and Linux performance work are independent
follow-ups driven by measurements.
