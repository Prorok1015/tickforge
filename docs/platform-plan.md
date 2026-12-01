# Platform plan: web workspace, server, testnet, and measurements

This plan turns the browser research prototype into the main way of working with
tickforge: watch and record the market, run strategies live on paper, and research
them, all from one web interface. It then moves execution onto a Linux server for
testnet trading and real latency measurements. Each stage lands as small commits
with tests, as the rest of the project.

## Decisions

- **One interface, two modes.** *In the browser*: the C++ engine compiled to
  WebAssembly runs research and live paper trading with nothing installed.
  *Server*: a native `tickforge` on a Linux host does the same work at full speed
  and is the only place that can talk to an exchange account; the browser is its
  console. Real latency measurements only make sense on the server: browsers
  throttle background tabs and add millisecond timer jitter.
- **Market data may come straight from the exchange; orders may not.** Binance's
  public REST hosts (`data-api.binance.vision`, `testnet.binance.vision`) answer with
  `Access-Control-Allow-Origin: *` and its WebSocket streams accept browser
  connections, so the browser can record and trade on paper by itself. The testnet
  order endpoint's CORS preflight allows only `GET`, `HEAD`, and `OPTIONS`, so order
  submission needs the server. API keys never reach the browser.
- **Scope.** Real order submission and trading keys remain outside the project scope
  (see `AGENTS.md`) until the user explicitly widens it. Stage E starts only after
  that decision, for testnet keys held on the server only. Production is a separate,
  later decision (stage G).
- **Local first; the server is another backend.** The page asks a `Backend` for all
  work (research, live runs, recordings) and gets the same data model back. Today
  there is one, the browser itself. The server (stage D) waits until access is
  designed: the web client may be public, but a server and its keys must serve only
  accounts given access to it, behind authentication on the server. Guests get the
  local backend only. Meanwhile the in-tab paper-trading tool grows (stage C2) so the
  server later only adds a backend, not a rework.
- **Frontend stack.** TypeScript and Vite instead of hand-written modules;
  TradingView `lightweight-charts` (Apache-2.0) for price charts and `uPlot` (MIT)
  for curves and heat maps. No heavy UI framework.

## Stage 0: debts

- [x] Commit the extracted `tickforge_scenario` library and the browser workspace.
- [x] Refuse account-wide execution limits in multi-instrument configs.
- [ ] Publish the local commits (on the user's request).
- [ ] Find the cause of the occasional `strategy_cli` failure on native Windows
  ("Multi-pair --state part 2 restore failed", only in parallel CTest runs).
- [ ] Find why MSVC sometimes leaves `tickforge_core.lib` corrupt after an incremental
  build (`LNK1235: corrupt or invalid COFF symbol table`, seen twice after `core`
  changes); deleting the library and building again works.

## Stage A: web application foundation

- [x] Sections instead of one form: *Research* (with first steps on the first screen),
  *Strategies* (a catalog of ready configurations that open in Research), and
  *Reports* (the last 20 runs kept in the browser, to reopen, export, or delete).
- [ ] *Market (live)* and *Recordings* sections, and a first screen that offers to
  watch the BTCUSDT market; they arrive with stage C.
- [x] Progress while the engine runs: the share of the recording replayed, scenarios
  done, training candidates and test candidates done, posted by the engine from its
  worker during the call.
- [ ] Event stream from the engine (prices, fills, equity) for charts and live mode;
  lands with stages B and C.
- [x] A versioned web report format (`tickforge-report` version 1): format, version,
  kind, and engine version; absent keys for unavailable values; atoms next to decimal
  strings; SHA-256 of every input, so any report can be reproduced.
- [x] The same format from the CLI (`--report-json`), so CLI and web reports are one
  schema.
- [x] Config validation while typing through an exported `tickforge_validate`, with
  the exact key in the message; drafts kept in `localStorage`.
- [x] Browser end-to-end tests (Playwright) on synthetic data, next to the existing
  CLI parity tests; the interface is TypeScript built with Vite.

**Done when:** a new user can load the sample, run each mode, and read the results
without documentation; reports from the CLI and the web share one schema.

## Stage B: charts

- [x] Price: line or one-second candles, fills marked (buy/sell, maker/taker), resting
  orders as horizontal lines.
- [x] Equity: equity curve, closed vs open PnL, drawdown from the peak.
- [x] Scenario comparison: equity curves of all scenarios on one chart.
- [x] Parameter search: a heat map over two chosen parameters with ineligible
  candidates shaded, so plateaus and spikes are visible; train vs test scatter.
- [x] Downsampling (last value per pixel, per-second OHLC) so 500 000 events stay
  responsive.

## Stage C: working only from the browser

- [x] Browser live feed: WebSocket streams plus REST snapshots, synchronized by the
  same C++ `BookTracker` compiled to WebAssembly; events reach the engine one by
  one, as in the native `live` command.
  - [x] The feed logic (`FeedCore`: event numbering, books, snapshot requests,
    staleness, reconnect budgets) is separate from the native network driver, so the
    browser driver runs the same C++.
  - [x] Browser driver: WebSocket and `fetch` in a Worker, `FeedCore` in WebAssembly,
    a Live section with the books, account, and feed notes, and tests against a local
    fake exchange.
- [x] Browser live paper trading with the panels of the terminal view (result, bot,
  market, wallet, activity) and real charts. Both views draw one shared `LiveView`.
- [x] Browser recording into OPFS in session format v5; a recordings library (list,
  duration, gaps, download, upload); a test that replaying a browser recording
  reproduces the browser live run.
- [x] Scale to real recordings: read files from OPFS/`WORKERFS` without copies, an
  explicit memory limit with a clear error, progress, and a worker pool for the
  parameter search (results stay independent of how the work is split).
- [x] The interface states the limits of browser live mode (sleeping background
  tabs, timer jitter) and marks recording gaps; it is for paper trading and
  observation, not measurements. The worker measures background time and timer
  lateness and keeps them with the live report.

## Stage C2: the local paper-trading tool

- [x] A `Backend` interface between the page and the engine (`web/ui/src/backend`):
  research runs, live runs, and the recordings store. `LocalBackend` is today's
  browser engine (Web Workers, OPFS); the sections no longer touch workers.
- [x] A live run survives a reload of the tab: the next page rebuilds it from its
  recording (account, orders, strategy state) and continues it, the reload a
  `page_reload` gap; one tab owns the run (Web Locks).
- [x] Manual control of a live run: pause new orders, cancel an order, close the
  position, a kill switch (needed again for testnet). The engine decides
  (`Session::control_error` and `control`), recordings keep accepted commands
  (format v6), and every replay applies them at the same point.
- [x] Several live runs on one stream (one strategy, different parameters),
  compared while they run: the scenarios of a comparison file run side by side as
  `research::StrategyRun`s, commands go to all of them, and the run ends in a compare
  report equal to Research's comparison of its recording (without manual commands).
- [x] "Close position" with resting sells: our own sell orders on that market are
  withdrawn first, and once their cancels are confirmed (after the report latency) the
  whole position is sold at market.
- [x] Live against other execution assumptions (reframed: a replay of a live run's
  recording equals the run by construction, so "live against replay" would show two
  equal columns). A live report offers a check of its recording with the run's own
  settings ("as run") and a slower link, other queue models, and higher fees
  (`web/examples/assumptions-sensitivity.toml`). Checking the queue and slippage
  models against real fills needs testnet (stage E).

## Stage D: tickforge server (postponed until access is designed)

- [ ] Accounts, roles, and access on the server: the server backend is offered only
  to accounts given access; a guest has the local backend.

- [ ] A Linux daemon with HTTP and WebSocket (Boost.Beast, already a dependency):
  sessions (start, stop, state), recordings, configs, and a session event stream
  produced by the same `SessionObserver`, serialized as JSON.
- [ ] Server modes: 24/7 market recording, live paper trading, and multi-threaded
  replay, comparison, and search on large recordings.
- [ ] The web interface works *locally in the browser* or *connected to a server*
  with the same data model and report format.
- [ ] Single-user security: access through an SSH tunnel, or a token over TLS. No
  keys at this stage.
- [ ] Deployment as a systemd service or a container. The host region is chosen
  from measured latency to the exchange (stage F).

## Stage E: testnet execution (after the scope decision)

- [ ] A Binance Spot Testnet execution adapter: request signing, order placement and
  cancellation, and the user data stream turned into `ExecutionReport`s behind the
  existing asynchronous `Execution` interface.
- [ ] Reconciliation: open orders and balances are queried at start and after every
  disconnect; an unknown outcome stops trading instead of guessing.
- [ ] Safeguards: a kill switch in the interface, the existing risk limits, a maximum
  notional per order, a symbol allow-list, and a "show, don't send" dry-run mode.
- [ ] The key experiment: the same signals drive both the simulator and testnet, and
  their results are compared; the first real check of the queue and slippage models.

## Stage F: real measurements

- [ ] Timestamps along the whole path (data received, decision, order sent, exchange
  acknowledgement) with p50/p99/p99.9 histograms in the interface.
- [ ] Latency to the exchange measured from several regions; the host is chosen by
  the numbers.
- [ ] Optimizations driven by measurements, each with before and after numbers: an
  array-based order book instead of `std::map`, no allocations on the hot path, an
  SPSC queue between the network thread and the engine, CPU pinning. This is roadmap
  stage 6, Linux performance research.

Stage F needs no testnet: data and processing latency can be measured on the server
with paper trading.

## Stage G: production

Not planned for implementation. Prerequisites to settle first: an explicit decision
and scope change, an audit of the execution path, exchange-side limits, key storage
(KMS or a vault), and monitoring with alerts.

## Order

```text
0 Debts -> A Foundation -> B Charts ----------------+
                        -> C Browser live and rec. -+-> D Server -> F Measurements
                                                    +-> E Testnet (after the scope decision) -> G Production (separately)
```

After stage A, stages B and C can proceed in parallel.
