# tickforge

A C++20 crypto market research and paper-trading engine for Linux/WSL with live Binance Spot streaming, realistic order-book execution simulation, and deterministic offline replay.

> **100% Simulation Only:** `tickforge` connects only to public market-data endpoints, requires **no API keys or exchange accounts**, and never sends real orders. All balances and trades are virtual.

New to the project? Jump straight to the **[5-Minute Quick Start](#5-minute-quick-start)** or follow the step-by-step **[Beginner's User Guide](docs/user-guide.md)** to configure and test your first strategy from scratch.

---

## What Can You Do With `tickforge`?

- **Stream & paper-trade any Binance Spot pair live (`live`):** watch live order books, virtual wallet balances, open orders, and PnL in an interactive terminal dashboard — on one pair (`BTCUSDT`, `SOLUSDT`, `XRPUSDT`, `ETHBTC`) or multiple pairs simultaneously (`BTCUSDT,ETHUSDT,ETHBTC`).
- **Record real market sessions & replay deterministically (`capture`, `replay`, `strategy`):** record live L2 depth updates and individual trades into self-contained `.csv` files (`v5` format with venue tick/lot/notional rules embedded), then replay strategies offline in milliseconds with byte-for-byte reproducibility.
- **Model realistic execution, not idealized backtests:** configurable taker/maker fees, order & report network latency, virtual liquidity depletion, resting `post_only` limit orders with conservative queue-position tracking (`conservative`, `proportional`, `trade_through`), self-trade prevention (`STP`), and post-fill **markouts** (1 s, 10 s, 60 s).
- **Trade single-pair, portfolio, and cross-currency strategies:**
  - `threshold` / `threshold_maker` — fixed price levels (market or resting post-only limit orders).
  - `mean_reversion` / `mean_reversion_maker` — dynamic moving-average dip-buying with warm-up and drift-bounded repricing.
  - `lead_lag` — cross-pair momentum impulse (e.g. `BTCUSDT` leading `SOLUSDT`).
  - `cross_arb` — 3-book triangular arbitrage across a cross currency (`USDT <-> BTC <-> ETH <-> USDT`).
  - `[[strategies]]` — run multiple isolated strategies on one account with separate sub-ledgers and per-strategy risk quarantines.
- **Write custom strategies in Python, Lua, Go, Rust, or C++ via the WebAssembly sandbox (`sdk/`, `runtimes/`):** drop in plain `.py` / `.lua` / `.go` scripts (powered by prebuilt `.wasm` guest runtimes with zero compilers required) or compile `.wasm` strategies from Go, Rust, or C++. Every script runs deterministically with OS clocks, filesystem, and network disabled and works seamlessly across `strategy`, `live`, `optimize`, `compare`, `--state`, and `[[strategies]]` portfolios.
- **Optimize & stress-test (`optimize`, `compare`):** run multi-threaded parameter grid searches with train/test splits and plateau scoring, then compare PnL across latency, fee, and queue-model scenarios.
- **Persist state across restarts (`--state`):** atomically checkpoint wallet balances, cost basis, risk guards, and resting limit orders to disk.

---

## 5-Minute Quick Start

### Option A: Prebuilt Release Binary (Zero Compilers Needed — Linux, macOS, Windows)

Download the archive for your platform (`linux-x86_64`, `linux-arm64`, `macos-arm64`, `macos-x86_64`, or `windows-x86_64`) from **GitHub Releases**, unpack it, and run Python, Lua, Go, or WASM strategies immediately without installing C++, Python, Go, or Rust toolchains:

```bash
tar -xzf tickforge-v0.1.0-linux-x86_64.tar.gz
cd tickforge-v0.1.0-linux-x86_64

# Replay an included Python strategy inside the embedded WebAssembly sandbox:
./tickforge strategy examples/threshold-market.csv --config examples/python-strategy.toml

# Or stream live Binance Spot quotes in the terminal dashboard:
./tickforge live --config examples/altcoin-maker.toml --duration 180
```

### Option B: Offline Source Build (Zero External Dependencies — Linux, WSL2, macOS, or Windows)

Use this mode to try offline replay, scripted orders, strategies, `optimize`, and `compare` immediately using the included synthetic market sessions. Requires a C++20 compiler with `<format>` support (GCC 13+, Clang 17+, or MSVC 2022+), CMake 3.20+, and Ninja.

```bash
# Ubuntu / WSL2 prerequisites (if not installed yet):
sudo apt-get update && sudo apt-get install -y build-essential cmake ninja-build

# Build and run the test suite:
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# Run an automatic strategy on an included synthetic session:
./build/tickforge strategy examples/threshold-market.csv --config examples/threshold.toml
```

### Option C: Live Source Build on Ubuntu / WSL2 (With Real-Time Binance Spot Feed)

Enabling `-DTICKFORGE_ENABLE_LIVE=ON` adds `capture` and `live` over public TLS/WebSocket streams.

```bash
# 1. Install dependencies (Ubuntu / Debian / WSL2):
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build ca-certificates \
    libboost-dev libssl-dev nlohmann-json3-dev

# 2. Configure, build, and verify:
cmake -S . -B build-live -G Ninja -DCMAKE_BUILD_TYPE=Release -DTICKFORGE_ENABLE_LIVE=ON
cmake --build build-live -j
ctest --test-dir build-live --output-on-failure

# 3. Launch the live full-screen paper-trading dashboard on XRPUSDT for 3 minutes:
mkdir -p recordings reports
./build-live/tickforge live --config examples/altcoin-maker.toml --duration 180
```

Press **`Ctrl+C`** at any time to stop cleanly, cancel/checkpoint orders, and print the session summary.

---

## CLI Command Reference

Run `./build-live/tickforge` with no arguments to see usage at any time:

| Command | Purpose | Example |
| --- | --- | --- |
| `replay` | Inspect a recorded `.csv` session and verify book synchronization & feed gaps | `tickforge replay examples/synthetic-book.csv` |
| `paper` | Run a fixed schedule of scripted `[[orders]]` / `[[cancels]]` on a recording | `tickforge paper examples/synthetic-book.csv --config examples/paper-orders.toml` |
| `strategy` | Run `[strategy]` or `[[strategies]]` offline on a recorded `.csv` session | `tickforge strategy recordings/sol.csv --config my-bot.toml` |
| `capture` | Record live public Binance Spot depth & trades (`1..N` pairs) to a new `.csv` file | `tickforge capture recordings/sol.csv 300 --symbol SOLUSDT` |
| `live` | Paper-trade `[strategy]` or `[[strategies]]` on the live Binance feed (dashboard or `--plain`) | `tickforge live --config my-bot.toml --duration 600 --record recordings/run1.csv` |
| `optimize` | Multi-threaded parameter search on `--train` sessions, evaluated on `--test` sessions | `tickforge optimize --config examples/mean-reversion.toml --search examples/search-mean-reversion.toml --train recordings/s1.csv` |
| `compare` | Compare named execution/fee/latency scenarios across one or more recordings | `tickforge compare --config examples/mean-reversion.toml --assumptions examples/assumptions-spot.toml --session recordings/s1.csv` |

Useful flags across trading commands:
- `--set KEY=VALUE` (repeatable) — override any config parameter from the CLI, e.g. `--set execution.fee=0.05% --set strategy.take_profit=0.4%`.
- `--report PREFIX` — write machine-readable CSV journals (`PREFIX-orders.csv`, `-fills.csv`, `-markouts.csv`, `-summary.csv`, plus `-strategies.csv` for portfolios). Never overwrites existing files.
- `--report-json FILE.json` (`paper`, `strategy`) — write one report in the web workspace's format v1, with input hashes and overrides. Never overwrites an existing file.
- `--state FILE.toml` — save and restore wallet balances, cost basis, risk state, and resting limit orders across runs.

---

## Configure Your First Strategy in 60 Seconds

Strategies are configured in plain [TOML](https://toml.io/) files. Note that **decimal numbers are written as quoted strings** (`"0.20%"`, `"1000"`) so `tickforge` can parse them into exact 64-bit integer atoms without binary floating-point rounding errors.

Create a file named `my-sol-bot.toml`:

```toml
version = 1
instrument = "SOLUSDT"       # Binance Spot pair (decimals & lot filters are fetched automatically)

[account]
quote = "500"                # Start with 500 virtual USDT

[execution]
fee = "0.075%"               # Taker fee assumption
maker_fee = "0.02%"          # Maker fee for resting limit orders
queue_model = "conservative" # Strict queue priority simulation
max_order = "5"              # Max 5 SOL per single order
max_position = "10"          # Max 10 SOL held at once
stale_after = "5s"           # Block trading if depth feed stalls for > 5 seconds

[risk]
max_loss = "10"              # Enter reduce-only (sells only) if daily loss reaches 10 USDT
max_drawdown = "15"          # Enter reduce-only if equity drops 15 USDT from session peak
max_orders_per_minute = 30   # Halt trading if order rate exceeds 30 requests/min

[strategy]
type = "mean_reversion"      # Also try "mean_reversion_maker" for post-only limit orders
window = "2min"              # Learn rolling mid-price average over 2 minutes before buying
entry_below = "0.15%"        # Buy when best ask drops 0.15% below the 2-min average
take_profit = "0.25%"        # Sell when best bid is >= 0.25% above cost (and covers fees)
stop_loss = "0.60%"          # Emergency market exit if position value drops 0.60% below cost
cooldown = "30s"             # Pause new buys for 30s after a stop-loss
quantity = "0.5"             # Order size: 0.5 SOL
buy_budget = "120"           # Max USDT reserved per buy (including fees)
```

Run it live on Binance Spot (WSL / Linux):

```bash
./build-live/tickforge live --config my-sol-bot.toml --duration 300 \
    --record recordings/sol-run1.csv --report reports/sol-run1
```

Then replay that exact recorded market offline with a different parameter or fee assumption:

```bash
./build-live/tickforge strategy recordings/sol-run1.csv --config my-sol-bot.toml \
    --set strategy.type=mean_reversion_maker --set strategy.entry_below=0.10%
```

For a full walkthrough — reading the live dashboard, understanding why a strategy trades (or stays quiet), tuning parameters with `optimize`, and testing latency sensitivity with `compare` — read the **[Beginner's User Guide](docs/user-guide.md)**.

---

## Shipped Examples (`examples/`)

| File | What It Demonstrates |
| --- | --- |
| [`examples/threshold.toml`](examples/threshold.toml) | Minimal fixed-price `threshold` strategy (pairs with `examples/threshold-market.csv`) |
| [`examples/python-strategy.toml`](examples/python-strategy.toml) | Zero-toolchain Python strategy ([`examples/python_dip_buyer.py`](examples/python_dip_buyer.py)) running inside `runtimes/python.wasm` |
| [`examples/go-strategy.toml`](examples/go-strategy.toml) | Zero-toolchain Go strategy ([`examples/go_dip_buyer.go`](examples/go_dip_buyer.go)) running inside `runtimes/go.wasm` (also compiles with `GOOS=wasip1 GOARCH=wasm`) |
| [`examples/wasm-strategy.toml`](examples/wasm-strategy.toml) | Compiled Rust WebAssembly strategy (`examples/rust_threshold.wasm` built from [`sdk/rust/`](sdk/rust/README.md)) |
| [`examples/mean-reversion.toml`](examples/mean-reversion.toml) | Rolling-average `mean_reversion` taker strategy on `BTCUSDT` |
| [`examples/mean-reversion-maker.toml`](examples/mean-reversion-maker.toml) | Post-only limit `mean_reversion_maker` with drift-bounded repricing |
| [`examples/altcoin-maker.toml`](examples/altcoin-maker.toml) | Non-BTC altcoin (`XRPUSDT`) with automatic 4-decimal tick and venue `min_notional` rules |
| [`examples/cross-ethbtc.toml`](examples/cross-ethbtc.toml) | Multi-strategy portfolio on a non-USDT cross pair (`ETHBTC`, settled in `BTC`) |
| [`examples/multi-strategy.toml`](examples/multi-strategy.toml) | Two isolated strategies (`[[strategies]]`) sharing one account with `STP` and sub-ledgers |
| [`examples/triangular-arb.toml`](examples/triangular-arb.toml) | 3-pair cross-currency arbitrage (`BTCUSDT` + `ETHUSDT` + `ETHBTC`, `type = "cross_arb"`) |
| [`examples/lead-lag.toml`](examples/lead-lag.toml) | 2-pair momentum impulse (`BTCUSDT` leader -> `SOLUSDT` follower, `type = "lead_lag"`) |
| [`examples/paper-orders.toml`](examples/paper-orders.toml) | Deterministic scripted market & limit orders (`[[orders]]` / `[[cancels]]`) |
| [`examples/search-mean-reversion.toml`](examples/search-mean-reversion.toml) | Parameter grid definition for `tickforge optimize` |
| [`examples/assumptions-spot.toml`](examples/assumptions-spot.toml) | Latency & fee stress-test scenarios for `tickforge compare` (`assumptions-maker.toml` for queue models) |

---

## Documentation

- **[Browser Research Workspace](docs/web-research.md)** - build the experimental browser-only replay client and follow the research roadmap.
- **[Platform Plan](docs/platform-plan.md)** - the approved path from the browser prototype to a web workspace, a server, testnet, and real measurements.

- **[Beginner's User Guide](docs/user-guide.md)** — step-by-step onboarding from installation to building, running, optimizing, and diagnosing your first strategy.
- **[Automatic Strategies](docs/strategies.md)** — detailed reference for built-in policies (`threshold*`, `mean_reversion*`, `cross_arb`, `lead_lag`), `[[strategies]]` portfolios, and WebAssembly / script strategies (`sdk/python`, `sdk/lua`, `sdk/go`, `sdk/rust`, `sdk/cpp`).
- **[Paper Trading & Execution Model](docs/paper-trading.md)** — TOML schema, integer-atom units, multi-asset accounting, queue models, latency, risk guards, markouts, CSV schemas, and `--state` persistence.
- **[Live Capture & Forward Trading](docs/live-capture.md)** — Binance REST/WebSocket synchronization, multi-symbol streams, reconnect recovery, and live terminal UI.
- **[Parameter Optimization](docs/optimization.md)** — `optimize` search grids, train/test separation, and plateau selection.
- **[Scenario Comparison](docs/comparison.md)** — `compare` assumptions files, baseline `dPnL`, and fill-quality tables.
- **[Session File Formats](docs/session-format.md)** — `v1`–`v5` CSV session headers, timestamps, and integrity rules.
- **[Visual Studio + WSL Setup](docs/visual-studio-wsl.md)** — CMake presets (`CMakePresets.json`) and debugging in WSL2 / Windows.
- **[Code Map & Component Architecture](docs/code-map.md)** — CMake target boundaries, header layout, and data flow.

---

## Architecture & Engineering Principles

```text
Live Binance WS + REST ──> tickforge_binance ──> MarketEvent stream ──> SessionRecorder (.csv)
                                                         │
Recorded .csv session  ──> tickforge_core::replay ───────┴──> engine::Session
                                                                 ├── Simulator (per-pair books, queue, latency, STP)
                                                                 ├── Account (multi-asset wallet, sub-ledgers, PnL)
                                                                 ├── RiskGuard (daily max_loss, drawdown, rate halt)
                                                                 ├── Strategy (View -> Place / Cancel / Notice)
                                                                 └── OrderManager -> LiveDashboard / CSV Reports
```

- **Replay equals live:** `engine::Session` never reads the system clock; all decisions, latencies, warm-ups, and risk windows use recorded monotonic event timestamps. Replaying a `--record` file with the same config reproduces the live run identically.
- **No look-ahead:** strategies only see confirmed balances and executable book depth at the current event; post-fill markouts are computed strictly in the reporting layer.
- **Exact integer arithmetic:** prices, quantities, notionals, fees, and cross-currency cost-basis transfers use checked 64-bit integer atoms scaled by each pair's `InstrumentSpec`.

### Roadmap

- [x] **1. Public market data capture** (Binance Spot REST snapshot + `@depth@100ms` / `@trade` WebSocket, gap detection, bounded reconnects, single- & multi-symbol `v5` recordings).
- [x] **2. Deterministic offline replay** (versioned `v1`–`v5` sessions, monotonic replay clock, synchronization state verification).
- [x] **3. Paper trading & built-in strategies** (market & post-only limit strategies, multi-asset accounting, CSV journals, offline `optimize` parameter search).
- [x] **4. Realistic execution & risk** (order/report/cancel latency, conservative/proportional/trade-through queue models, markouts, `compare`, daily `max_loss`, `max_drawdown`, order-rate halt, `--state` persistence).
- [x] **5. Shared engine, live dashboard, portfolios & cross-pair trading** (`tickforge_engine`, full-screen `live` UI, `[[strategies]]` sub-ledgers + `STP`, arbitrary Spot pairs, multi-asset wallets, `cross_arb` & `lead_lag`).
- [ ] **6. Linux performance research** (stage-by-stage latency percentiles, hot-path memory layout, SPSC feed decoupling, CPU affinity).
- [ ] **7. Optional exchange testnet / live execution adapter** (isolated from public market data; client order IDs, reconciliation, strict risk gates).
- [ ] **8. Web workspace and server** (browser live paper trading and recording, charts, a native server for 24/7 work, then testnet and real latency measurements). See the [platform plan](docs/platform-plan.md).

## License

Licensed under the [Apache License, Version 2.0](LICENSE).
