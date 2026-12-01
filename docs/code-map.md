# Code map

The filesystem follows the production CMake targets. Each target owns a directory
and its own `CMakeLists.txt`; the root only selects options, compiler requirements,
source subdirectories, and tests. Header include paths identify their owner, for
example `<tickforge/core/events.hpp>`.

```text
tickforge/
  CMakeLists.txt                    project options and subdirectories
  CMakePresets.json                 shared Windows / Linux / WSL build profiles
  cmake/ProjectOptions.cmake        compiler capability check and warnings helper
  cmake/CollectLicenses.cmake       automatic target-graph third-party license collector
  third_party/
    tomlplusplus/                  INTERFACE target tomlplusplus: vendored toml++ v3.4.0 header (MIT)
    nlohmann_json/                 INTERFACE target nlohmann_json: vendored nlohmann/json v3.11.3 header (MIT)
    wamr/                          library: wamr_vmlib (vendored WAMR v2.4.6 interpreter, Apache-2.0)
  runtimes/                        prebuilt guest WASM runtimes (*.wasm + *.toml manifests) and sources (src/)
  sdk/                             strategy SDKs, IDE stubs, and templates for python/, lua/, go/, rust/, and cpp/
  src/
    CMakeLists.txt                  component build order
    core/                          library: tickforge_core
      CMakeLists.txt
      include/tickforge/core/       public domain/session headers
      src/                         implementations
    accounting/                    library: tickforge_accounting (balances/reserves/PnL)
      CMakeLists.txt
      include/tickforge/accounting/
      src/
    execution/                     library: tickforge_execution (simulation/orders)
      CMakeLists.txt
      include/tickforge/execution/
      src/
    strategy/                      library: tickforge_strategy (decision policies)
      CMakeLists.txt
      include/tickforge/strategy/   Strategy interface and actions, View, shared rules, policy configs
      src/                         rules, threshold*, mean_reversion*, cross_arb, lead_lag policies
    wasm/                          library: tickforge_wasm (isolated WebAssembly & script runtime sandbox)
      CMakeLists.txt
      include/tickforge/wasm/       WasmEngine, WasmModule, WasmStrategy, RuntimeResolver
      src/                         WAMR host ABI bindings, memory/param guards, runtime discovery
    engine/                        library: tickforge_engine (the shared per-event loop)
      CMakeLists.txt
      include/tickforge/engine/     Session, SessionConfig, SessionObserver, ObserverFanout, Mark
      src/
    scenario/                      library: tickforge_scenario
      CMakeLists.txt
      include/tickforge/scenario/   validated TOML scenarios and session factory
      src/                         config parsing, overrides, built-in and guest strategy selection
    research/                      library: tickforge_research (offline search and comparison)
      CMakeLists.txt
      include/tickforge/research/   experiment settings, evaluation metrics, grid, ranking,
                                   StrategyRun and run_streamed (many runs in one pass)
      src/
    report/                        library: tickforge_report (report format v1, CLI and web)
      CMakeLists.txt
      include/tickforge/report/     ReplayJournal observer, replay body, envelope, JSON
      src/                         report assembly and a standalone SHA-256
    live_view/                     library: tickforge_live_view (live session panels, terminal and web)
      CMakeLists.txt
      include/tickforge/live_view/  LiveView observer: result, bot, market, wallet, activity as data
      src/                         the panel content and its phrases
    console/                       library: tickforge_console
      CMakeLists.txt
      include/tickforge/console/    public presentation headers
      src/screen.cpp               terminal setup, frame drawing, and restoration
      src/                         formatting and replay reporting
    adapters/                      venue adapters, each owning its target
      CMakeLists.txt
      binance/
        CMakeLists.txt             adds protocol/ and live/
        protocol/                  library: tickforge_binance_protocol (native and browser)
          CMakeLists.txt
          include/tickforge/adapters/binance/
          src/                     Binance JSON and FeedCore (no network, no files)
        live/                      optional library: tickforge_binance
          CMakeLists.txt
          include/tickforge/adapters/binance/
          src/                     native TLS/WebSocket driver around FeedCore
    app/                           executable: tickforge
      CMakeLists.txt
      main.cpp                     entry point
      cli.cpp, cli.hpp             argument dispatch, usage, and exit codes
      commands.hpp                 command declarations
      replay_command.cpp           replay command
      capture_command.cpp          capture command / disabled-feature error
      paper_command.cpp            offline paper trading command: replay -> engine
      live_command.cpp             forward paper trading: live feed (+ recording) -> engine
      live_dashboard.*             full-screen live view: draws LiveView with ANSI; forwards to the journal
      paper_journal.*              journal observer: console lines, totals, markouts, reports
      session_state.*              atomic TOML persistence and recovery for `--state`
      optimize_command.cpp         offline parameter search: search file, run metrics, reports
      compare_command.cpp          offline scenario comparison: assumptions file, diagnostics, reports
      paper_reporter.*             virtual-order/account journal
      paper_tui.*                  interactive replay summary and order inspection
      paper_export.*               machine-readable order/fill/markout/summary CSV reports
      paper_diagnostics.*          fill evidence counts and post-fill markouts (report-only)
  web/                             executable: tickforge_web (Emscripten research module)
    CMakeLists.txt
    engine/replay.cpp              replay, compare, optimize, and validate entry points
    engine/experiments.cpp         browser compare and optimize reports
    engine/progress.*              progress posted from inside a running engine call
    engine/live.*                  live paper trading API (tickforge_live_*): FeedCore, variants (StrategyRun), recorder
    engine/recordings.cpp          summary of a recording for the library (events, duration, gaps by BookTracker, complete)
    examples/                      web-only samples and catalog.json for the Strategies section
    ui/                            TypeScript + Vite interface (npm project)
      src/main.ts                  page: inputs, runs, results, reports
      src/backend/backend.ts       Backend: where the engine runs (research, live runs, recordings)
      src/backend/local.ts         LocalBackend: this browser (Web Workers, OPFS, the run kept across reloads)
      src/engine/protocol.ts       typed messages between the page and the engine worker
      src/engine/worker.ts         Web Worker hosting the engine module for a run or a search step
      src/engine/search-pool.ts    a parameter search split over several workers
      src/engine/validator.ts      long-lived worker checking configs while they are typed
      src/engine/live-worker.ts    live run driver: WebSocket, fetch, clocks, timers -> engine; recording to OPFS
      src/engine/opfs.ts           the OPFS "recordings" directory: new recordings, uploads
      src/engine/recordings-worker.ts  library worker: list with engine summaries (WORKERFS), upload, delete
      src/live.ts                  Live section: start/finish a run, draw the LiveView panels
      src/live-charts.ts           live price and equity charts, merged from series deltas
      src/recordings.ts            Recordings section: the library, gaps, replay in Research, download, delete
      src/browser-health.ts        plain words for how the browser treated a live run
      src/series.ts                report series to chart rows: buckets, gaps, drawdown
      src/charts.ts                price, equity, and comparison charts (TradingView Lightweight Charts)
      src/research-charts.ts       parameter heat map and train vs held-out scatter
      src/drafts.ts                unsaved editor contents in local storage
      src/history.ts               the last runs, kept in IndexedDB for the Reports section
      e2e/                         Playwright tests against the production build
                                   (fake-binance.ts: a local stand-in exchange for live tests)
  tests/
    CMakeLists.txt
    core/                          session, synchronization, and book contracts
    accounting/                    ledger, PnL valuation, and checked money arithmetic
    execution/                     fills, virtual liquidity, and risk
    strategy/                      decisions and confirmed-inventory behavior
    wasm/                          sandbox ABI, trap handling, memory bounds, runtime discovery
    engine/                        loop order, determinism, scripted orders
    research/                      grid order, thread-independent results, ranking
    report/                        SHA-256 vectors and the report envelope
    console/                       exact decimal display
    adapters/binance/              Binance-shaped JSON and FeedCore inputs (no network)
    app/                           CLI integration checks
```

Public headers describe how another target can use a component. Implementations
live under that component's `src/`. The executable's private headers stay beside
its implementation because no other target consumes them. Test groups also have
local `CMakeLists.txt` files and link only the component they exercise.

## Build dependencies

An arrow means **uses / links to**, not event flow:

```mermaid
flowchart TD
    App["app: tickforge"] --> Core["core: tickforge_core"]
    App --> Console["console: tickforge_console"]
    App --> Execution["execution: tickforge_execution"]
    App --> Accounting["accounting: tickforge_accounting"]
    App --> Strategy["strategy: tickforge_strategy"]
    App --> Engine["engine: tickforge_engine"]
    App --> Research["research: tickforge_research"]
    App --> Scenario["scenario: tickforge_scenario"]
    App --> Report["report: tickforge_report"]
    Report --> Scenario
    Web["web: tickforge_web"] --> Scenario
    Web --> Report
    Web --> Research
    Web --> Toml
    Scenario --> Engine
    Scenario --> Toml
    Scenario --> Wasm["wasm: tickforge_wasm"]
    Wasm --> Core
    Wasm --> Strategy
    Wasm --> Wamr["third_party/wamr: wamr_vmlib"]
    Wasm --> Toml["third_party/tomlplusplus: tomlplusplus"]
    Research --> Core
    Research --> Scenario
    Research --> Toml
    Engine --> Execution
    Engine --> Strategy
    Engine --> Accounting
    Engine --> Core
    Strategy --> Accounting
    Strategy --> Core
    Execution --> Accounting
    Execution --> Core
    Accounting --> Core
    App -. "capture enabled" .-> Live["adapters/binance/live: tickforge_binance"]
    App -. "capture enabled" .-> Protocol["adapters/binance/protocol: tickforge_binance_protocol"]
    Console --> Core
    Live --> Protocol
    Live --> Core
    Live --> Console
    Live --> External["Boost.Beast / OpenSSL / Threads"]
    Protocol --> Core
    Protocol --> Json["third_party/nlohmann_json"]
```

- `core` uses the C++ standard library only. It has no terminal or network dependency.
- `console` publicly depends on `core` because its public functions/classes use core
  types such as `OrderBook` and `BookTracker`.
- `accounting` publicly depends on core order/fill types. It does not depend on an
  execution implementation or a venue. `execution` depends on accounting and core;
  only the app assembles it with presentation and a replay/scenario.
- `adapters/binance/protocol` publicly depends on `core` because its normalization API and
  `FeedCore` return core events; JSON stays private. It has no network or file access, so
  every transport driver can use it.
- `adapters/binance/live` publicly depends on `core` for its event callbacks and privately
  on `protocol`, `console` (capture diagnostics), and Boost/OpenSSL. It does not expose
  JSON/Boost/OpenSSL types.
- `app` privately links the components it calls. Its capture feature switch is
  contained in `capture_command.cpp`.
- `scenario` owns experiment config validation and session construction for the CLI
  and browser. Its browser build uses guest configuration headers and built-in policies.
- `report` owns the report format v1: its `ReplayJournal` observer collects orders
  and fills, `replay_body` builds the replay report, `seal` adds the envelope, and
  `input_file` hashes an input. The CLI (`--report-json`) and `web` both use it, so
  their reports are one schema. `series_since` gives a live reader only the rows it
  does not have yet.
- `live_view` decides what a live run shows — the result, what the bot does and why,
  the books with our orders, the wallet, recent activity — as plain data and phrases
  with a tone. The terminal dashboard and the browser only style it, so they show the
  same. It depends on `scenario` (and through it the engine) and nothing presentational.
- `web` runs recorded input through the shared replay and simulation libraries and
  returns report-format JSON with exact decimal and atomic strings to the UI. For live
  paper trading it links `adapters/binance/protocol`: the browser worker is one more
  driver of `FeedCore`, next to the native one.

In CMake, `PUBLIC` makes usage requirements available to consumers as well as the
target itself. `PRIVATE` keeps compile-time usage requirements within the target.
Static libraries can still require their private dependencies at final link time;
CMake carries that link requirement automatically.

## Core files

| Header / implementation | Responsibility |
| --- | --- |
| `instrument.hpp` / `.cpp` | `InstrumentId` (`uint16_t`), `InstrumentSpec` (venue, symbol, base/quote assets, decimal scales, tick/lot/`min_notional` filters, exact notional and implied-price scaling), validation, and `btcusdt_legacy_spec()`. |
| `events.hpp` | Shared vocabulary: `InstrumentId`, times, trades, levels, snapshots, depth ranges, and local resets. `MarketEvent` holds one of these payloads. |
| `orders.hpp` / `amounts.hpp` / `amounts.cpp` | Shared order (market/limit, tagged with `InstrumentId`), fill (taker/maker), and execution-report types, and checked integer monetary arithmetic. |
| `order_book.hpp` / `.cpp` | Known price levels in ordered maps, absolute-size updates, best bid/ask, spread, and range validation. |
| `book_tracker.hpp` / `.cpp` | Decides when the book may be exposed. Buffers depth around REST snapshots, establishes a stream bridge, and hides quotes after resets/gaps. |
| `recorder.hpp` / `.cpp` | Writes a `v5` multi-instrument recording (or legacy `v4` header): normalized events in order, and a footer that marks successful completion. Into a new file (created exclusively, flushed after every row) or any text sink, such as the browser's buffer to OPFS. |
| `replay.hpp` / `.cpp` | Reads `SessionMetadata` and validates `v1`–`v5` sessions; invokes a callback once per event in recorded order. No sleeping or network access. `replay_unfinished` (only for continuing a run) reads a v5 session without its footer up to its last whole line. `RecordingFile` opens a recording for one pass with a 1 MiB read buffer (few slices of a browser file through WORKERFS). |
| `units.hpp` / `.cpp` | Exact parsing of human-readable prices, base/quote amounts (fixed or `InstrumentSpec`-scaled), percentages, and durations into integer atoms. No floating point and no silent rounding. |

`OrderBook` answers **what levels are known?** `BookTracker` answers **can consumers
use those levels now?** This distinction prevents a REST snapshot from looking
usable before its relationship to the live stream has been verified.

## Venue adapter files

Each venue owns its targets, include path, and namespace. Binance uses
`tickforge_binance_protocol` and `tickforge_binance`, `<tickforge/adapters/binance/...>`, and
`tickforge::adapters::binance`. This keeps venue-specific parsers from colliding
when another exchange is added. `TICKFORGE_ENABLE_LIVE` remains the existing build
option for public network capture; it is not a target or an abstract source API.

Replay remains in `core` as session-file I/O. Network adapters and replay produce
the same `MarketEvent` types; a common virtual source interface is not implemented.

`binance_protocol.hpp/.cpp` translates Binance JSON into shared events and checks
decimal precision, tick/quantity steps, symbols, IDs, and timestamps. It contains
no sockets, making its inputs easy to test with synthetic JSON.

`feed_core.hpp/.cpp` declares `FeedCore`, the feed's logic without a transport (the
"sans-I/O" pattern). A driver hands it every received text with the time it was received
(`ReceiveTime`: wall clock and elapsed monotonic time); `FeedCore` numbers the events,
hands each one out before its `BookTracker` applies it (so a driver records first), keeps
the books, chooses the next REST snapshot (one at a time), decides staleness (more than
five seconds without depth on an instrument), the reconnect backoff, the retry budgets of
one recovery, and the resets (`connecting`, `stale_depth`, `disconnect`, `shutdown`). The
native driver and the browser driver run this same code, so the same received texts give
the same events.

`live_feed.hpp` declares `run_multi_feed` and `run_feed`: the public combined stream
across one or more Spot symbols as pushed market events, each recorded first (optionally)
and then handed to a caller's handler, plus status notes. `capture.hpp` declares `capture`,
which runs `run_multi_feed` with recording, a once-per-second book view, and a no-op handler.
Both are implemented in `live_feed.cpp`, the native driver: its private `HttpsGet` handles
REST transport (`exchangeInfo` and the depth snapshots `FeedCore` asks for), `StreamSocket`
handles the combined depth/trade WebSocket, and `Feed` owns the clocks, the watchdog,
retry and deadline timers, signals, the recording file, and the book display, and passes
every input to `FeedCore`. There is one application event loop.

## Console and application files

`console.hpp/.cpp` contains reusable exact decimal formatting, book/status text,
and checked console writes. `replay_reporter.hpp/.cpp` prints an event, updates its
`BookTracker`, counts event types/warnings, and prints the final replay summary.
Its per-event overloads make the handling of each payload explicit.

The application call chain is deliberately small:

```mermaid
flowchart LR
    Main["main.cpp"] --> CLI["cli.cpp: app::run"]
    CLI --> Replay["replay_command.cpp"]
    CLI --> Capture["capture_command.cpp"]
    Replay --> Reader["core: replay"]
    Reader --> Reporter["console: ReplayReporter"]
    Capture --> Adapter["adapters::binance::capture"]
```

`main.cpp` delegates. `cli.cpp` checks command shape and duration, shows usage,
dispatches, and maps failures to exit codes. `replay_command.cpp` opens the file
and connects `replay` to `ReplayReporter`. `capture_command.cpp` calls the optional
adapter, or reports that capture was not enabled in this build.

## Data flow

Capture and replay use the same event types and the same book-tracking code, but
they have separate instances of the state:

```mermaid
flowchart LR
    Binance["Binance REST + WebSocket"] --> Decode["Binance adapter: normalize JSON"]
    Decode --> Event["MarketEvent"]
    Event --> Write["SessionRecorder"]
    Write --> File["session.csv"]
    Event --> LiveBook["BookTracker: live instance"]
    File --> Read["replay"]
    Read --> ReplayBook["BookTracker: reporter instance"]
    LiveBook --> Quotes["usable bid / ask / spread"]
    ReplayBook --> Quotes
```

A reset makes quotes unavailable. During startup, depth can arrive before the REST
snapshot: it is recorded and buffered. Once a snapshot and a bridging range agree,
quotes become usable. On replay the same recorded order reconstructs those same
availability transitions without needing future data.

## Market data versus order execution

A market-data adapter receives prices, trades, and book changes. The current
Binance adapter only reads public depth and metadata. It has no account access.

An order-execution adapter would send orders/cancellations and consume order-status
and fill reports. It is a separate responsibility, not implemented here. The paper
command uses an asynchronous execution interface: orders are submitted, and their
confirmed results are reported later. The
first implementation is a local simulator, driven by scripted requests or the
offline strategy command. A real venue execution adapter would require an explicit
later stage, authentication, reconciliation, and handling uncertain request results.
Do not add real execution to the public market-data adapter implicitly.

## Paper trading components

`accounting/account.hpp/.cpp` owns single-pair USDT/BTC and multi-asset spot wallets
(`Account(instruments, home_asset, initial_assets)` with cross-currency cost-basis
transfer), named per-strategy sub-ledgers (`allocate` / `allocate_assets`), order
reservations, receipt deduplication, average cost basis, realized PnL, and recoverable
`AccountSnapshot` reconciliation.
`accounting/valuation.hpp/.cpp` marks a single-pair or multi-asset account / sub-ledger
(`value_at`, `value_portfolio` via direct or two-hop bridge bids): market value,
unrealized/total PnL, equity, and average cost. They are pure functions of the ledger.
`execution/execution.hpp` defines the asynchronous interface (`submit`, then
`take_reports` with execution and report times), per-instrument venue accessors, queue
models, and self-trade prevention (`cancel_taker`, `cancel_maker`, `cancel_both`).
`simulator.hpp/.cpp` maintains one `BookState` (`BookTracker` + virtual liquidity +
resting limit orders) per `InstrumentId` while sharing one global latency queue and fill
ID sequence across the session.
`risk.hpp/.cpp` (`RiskGuard`) tracks equity against UTC daily `max_loss`, session
`max_drawdown`, and `max_orders_per_minute` limits and escalates normal -> reduce-only
-> halted. `order_manager.hpp/.cpp` checks optional per-strategy risk/position limits
before the shared account guard, reserves funds in the owning sub-ledger, and submits
or cancels; `collect()` later validates confirmed reports (open ones carry partial
fills) and commits them to the account.

`research/search.hpp` supports offline parameter search and scenario comparison (see
[optimization](optimization.md) and [scenario comparison](comparison.md)). It knows nothing about
strategies or configs: `evaluate_matrix` runs any `(item, session)` matrix across
worker threads and returns results in deterministic `[item][session]` order, so the
thread count never changes the outcome. `grid` and `rank` order parameter-search
candidates by training results only, with a minimum number of round trips and
optionally a plateau score (the average with grid neighbours); test recordings are
never used to choose. The app's `optimize_command.cpp` reads the search file, runs
the grid, prints the leading candidates, and writes the candidates table and the
chosen config. `compare_command.cpp` reads named `[[scenario]]` profiles, evaluates
every `(scenario, session)` pair with full fill-source and markout diagnostics, prints
performance and execution tables with `dPnL` against a baseline, and writes scenario
and per-run CSV reports.

`engine/session.hpp` is the loop every mode shares, supporting scripted `[[orders]]`,
a single `[strategy]`, or multiple isolated `StrategySlot`s (`[[strategies]]`) with
account-wide order IDs and recoverable `SessionState` snapshots. `Session::on_event`
takes one pushed market event and runs simulator -> confirmed reports -> valuation ->
per-strategy and account risk -> strategy slots in declaration order -> orders;
`submit`/`cancel` accept scripted requests between events and `finish` ends the market
data. It reads no clock: all time comes from event receive offsets, so replaying a
recorded session with the same config reproduces a run exactly. It prints nothing; a
`SessionObserver` receives market, report, request, risk, strategy-risk, signal, cancel,
and notice callbacks, and the app's observers turn them into the console journal,
totals, markouts, and CSV reports (`-orders.csv`, `-fills.csv`, `-markouts.csv`,
`-strategies.csv`, `-summary.csv`).

Both market sources push events to a handler: `core::replay` from a file and
`adapters::binance::run_feed` from the live stream (recording each event first when
asked). `paper_command.cpp` feeds a recording to the engine; `live_command.cpp` feeds
the live stream to the same engine, with `live_dashboard.*` as the observer in a
terminal: it forwards every callback to the journal and to a `live_view::LiveView`,
and draws the LiveView panels. `paper_journal.*` is the shared observer that prints the journal, counts
totals, measures markouts, and writes the reports for both. With `--report-json`,
an `engine::ObserverFanout` passes the same callbacks to the console journal and to
`report::ReplayJournal`.

The app's `paper_command.cpp` connects these pieces; `scenario/paper_scenario.*` reads the
TOML config (with `--set` overrides) into atoms using `core/units`,
experimental inputs, `paper_reporter.*` prints the operation journal, and
`paper_export.*` optionally writes the CSV reports. `paper_diagnostics.*` counts the
simulator's per-fill evidence (`execution::FillDiagnostic`: source, queue at entry,
level share, time since a data gap) and measures markouts from later trusted mids; it
lives in the app because it reads the future and must never feed a strategy. No new
network or console dependency is introduced into the ledger/execution libraries.
See [paper trading](paper-trading.md) for units, config syntax, assumptions,
example balances, PnL rules, and failure behavior.

`strategy/strategy.hpp` defines a decision interface returning actions (place,
cancel, notice) from a value snapshot of quotes, event time, availability, balances,
position, risk state, and open orders. The app fills the quotes from
`Simulator::executable_level`, which nets out virtual consumption. `rules.hpp/.cpp`
holds shared decision rules; `threshold.hpp/.cpp` (market orders),
`threshold_maker.hpp/.cpp` (resting limit orders), `mean_reversion.hpp/.cpp`
(market orders relative to a moving average, with a warm-up), and
`mean_reversion_maker.hpp/.cpp` (resting post-only limit orders relative to the same
moving average, with `reprice` drift tolerance) implement the policies. A policy may
describe what it is waiting for through `status()`, which the live view shows. The
engine invokes the policy after each simulator update and risk check, and submits its
actions through OrderManager; the scenario session factory builds the policy from the config.
`paper_scenario.*` validates either scripted `[[orders]]` or a `[strategy]` table.
See [strategies](strategies.md) for the event-flow diagram, input units, assumptions,
and a synthetic partial-buy/recovery/sell example. Strategy does not link execution,
console, or the Binance adapter; it cannot execute its own proposals.

`wasm/` (`tickforge_wasm`) implements `WasmStrategy`, a `strategy::Strategy` subclass backed
by an embedded WebAssembly Micro Runtime (`wamr_vmlib`, fast interpreter without libc-builtin,
`WAMR_BUILD_LIBC_WASI=0`, and sealed deterministic `wasi_snapshot_preview1` stubs so neither
direct `.wasm` modules nor compiled Go `wasip1` binaries can read wall clocks, OS entropy,
filesystems, or sockets, or write to the host console). Every call into a module runs under an
instruction budget counted by the interpreter (`WasmStrategyConfig::max_instructions_per_call`,
default 10^9): an endless or runaway loop ends the run with an error instead of hanging it, at
the same instruction on every run of a build (GCC/Clang and MSVC builds may differ by a few
instructions per call). The vendored fast interpreter carries one local patch so that MSVC's
switch dispatch counts instructions too. `WasmEngine` owns the module cache and a shared WAMR runtime that
serializes module loading and unloading. Module ownership keeps the runtime alive through
unload. Each `WasmModule` retains its bytecode buffer and synchronizes its own instance
lifecycle, so multi-threaded `optimize` and `compare` evaluate WASM and script strategies
deterministically across worker threads. `RuntimeResolver` scans
runtime directories (`TICKFORGE_RUNTIMES_DIR`, `./runtimes`, `<executable_dir>/runtimes`, and
`<config_dir>/runtimes`) for `*.toml` manifests (plus `<ext>.wasm` fallback) so arbitrary
guest script runtimes (such as `python.wasm`, `lua.wasm`, and `go.wasm`) can be dropped in
without recompiling C++.

## Working in stages

`AGENTS.md` records the project's layout and collaboration rules. Each completed
stage should finish with relevant checks, documentation updates, and a local Git
commit. Network access is not required for CTest. Publishing commits requires a
separate user request.

The executable remains at `build/tickforge` (or the existing configuration-specific
Windows output location), so the documented run commands do not change. After a
layout change, reconfigure CMake; it will discover the new target locations.
For IDE setup, preset selection, and GDB startup items, see
[Visual Studio + WSL](visual-studio-wsl.md).
