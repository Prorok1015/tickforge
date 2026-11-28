# Beginner's User Guide: From Zero to Your First Strategy

This guide walks you step by step through setting up `tickforge`, understanding how it simulates markets, running your first live paper-trading bot, and testing whether a strategy actually survives fees and latency.

No prior knowledge of the codebase, no exchange account, and **no API keys** are required.

---

## 1. Installation & Build

`tickforge` targets **Linux** (Ubuntu on native Linux or **WSL2** on Windows is recommended for live Binance streaming). Native Windows builds are also supported for offline replay, `optimize`, and `compare`.

### Step 1.1: Install system packages (Ubuntu / WSL2)

Open an Ubuntu / WSL2 terminal and install the C++20 toolchain plus TLS/WebSocket headers:

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build ca-certificates \
    libboost-dev libssl-dev nlohmann-json3-dev
```

> **Compiler requirement:** GCC 13+ (Ubuntu 24.04 ships GCC 13/14/15) or Clang 17+ with C++20 `std::format` support. Check yours with `g++ --version`.

### Step 1.2: Build `tickforge` with live streaming enabled

From the repository root:

```bash
cmake -S . -B build-live -G Ninja -DCMAKE_BUILD_TYPE=Release -DTICKFORGE_ENABLE_LIVE=ON
cmake --build build-live -j
ctest --test-dir build-live --output-on-failure
```

All 18 automated tests should pass in a few seconds (no internet connection is needed for tests). Create local folders for your private market recordings and CSV reports (both are ignored by Git):

```bash
mkdir -p recordings reports
```

> **Windows / Offline-only build:** If you don't want to install Boost/OpenSSL yet, omit `-DTICKFORGE_ENABLE_LIVE=ON`. Everything except `capture` and `live` works out of the box.

---

## 2. Core Concepts in 2 Minutes

Before writing a config, here are four design rules that make `tickforge` behave differently from toy backtesters:

1. **Zero real-money risk:** `tickforge` only reads public market data (`data-api.binance.vision` / `data-stream.binance.vision`). All orders, fills, and balances live inside a local simulator.
2. **Decimals in `.toml` configs are always quoted strings:** write `fee = "0.075%"` and `quote = "1000"`, **not** `0.075`. Binary floats (`0.1 + 0.2 != 0.3`) cause rounding drift; `tickforge` parses strings directly into exact 64-bit integer atoms and rejects unquoted floats with a clear message.
3. **Unknown config keys fail fast:** a typo like `stop_los = "1%"` immediately aborts startup instead of silently leaving your stop-loss turned off.
4. **Venue rules come from the exchange automatically:** when you trade `SOLUSDT`, `XRPUSDT`, or `ETHBTC`, `tickforge` fetches (and saves into `.csv` recordings) the exact tick size, lot step, and minimum notional (`5 USDT`, `0.0001 BTC`, etc.) from Binance `/api/v3/exchangeInfo`.

---

## 3. Tutorial: Create Your First Strategy

Let's configure a **Mean Reversion** strategy on **`SOLUSDT`**. Instead of hardcoding fixed dollar prices (which stop working as soon as SOL moves \$2), `mean_reversion` learns a rolling average price from the live stream, buys dips below that average, and sells on a bounce.

Create a file named `first-strategy.toml` in the project folder:

```toml
version = 1
instrument = "SOLUSDT"

[account]
quote = "500"                # Virtual starting cash: 500 USDT

[execution]
fee = "0.075%"               # Taker fee (market orders)
maker_fee = "0.02%"          # Maker fee (resting limit orders)
queue_model = "conservative" # Resting orders wait behind full visible book depth
max_order = "5"              # Safety cap: at most 5 SOL per order
max_position = "5"           # Safety cap: at most 5 SOL held in total
stale_after = "5s"           # Pause execution if order book updates stop for 5s

[risk]
max_loss = "10"              # If daily equity drops by 10 USDT -> sells only (reduce-only)
max_drawdown = "15"          # If equity drops 15 USDT from peak -> sells only
max_orders_per_minute = 30   # Circuit breaker: >30 orders/min -> halt everything

[strategy]
type = "mean_reversion"      # Market-order dip buyer (or "mean_reversion_maker" for limit orders)
window = "60s"               # Rolling average window (also the initial warm-up time)
entry_below = "0.10%"        # Buy when the best ask is >= 0.10% below the 60s average
take_profit = "0.20%"        # Sell when the best bid is >= 0.20% above our average buy cost
stop_loss = "0.50%"          # Cut losses at market if position value falls 0.50% below cost
cooldown = "30s"             # Wait 30s after a stop-loss before buying again
quantity = "0.5"             # Trade 0.5 SOL (~$35-$80 depending on SOL price)
buy_budget = "120"           # Max USDT to reserve per buy order
```

### Quick sanity check before choosing percentages

Always compare `take_profit` and `stop_loss` against **fees + spread**:
- A market buy + market sell pays `2 × 0.075% = 0.15%` in taker fees! `tickforge` never takes profit below fee-adjusted break-even, so if you set `take_profit = "0.05%"` with a `0.075%` fee, the bot will automatically wait until the price covers the round-trip fee (~`0.15%+`).
- Right after buying at the ask, your position is valued at the bid, already down by `1 buy fee + spread`. Keep `stop_loss` comfortably wider than `0.25%` so it doesn't trigger immediately on entry!

---

## 4. Run It Live in the Terminal Dashboard

Start a 5-minute (`300` seconds) live forward paper-trading session while recording the market stream and saving CSV reports:

```bash
./build-live/tickforge live \
    --config first-strategy.toml \
    --duration 300 \
    --record recordings/sol-first.csv \
    --report reports/sol-first
```

### How to read the full-screen live dashboard

From top to bottom, the screen shows five panels:

1. **`RESULT`** — your net PnL in `USDT` and `%` of starting capital, split into **closed trades** (realized) and **open position** (unrealized at the current best bid), plus total fees paid and completed round trips.
2. **`BOT` (or `STRATEGIES`)** — what the strategy is doing right now in plain English:
   - During the first 60 seconds: *`Learning the market before trading (warm-up)`* (`warming up: 24s of 60s`).
   - Once warm and flat: *`Waiting for a dip: buy at <= 72.05 · ask now 72.12 (0.07 above)`* plus the live 60-second moving average.
   - When holding inventory or resting a limit order: your target exit price or estimated queue position (`about 12.40 SOL in the queue ahead of us`).
3. **`MARKET`** — live L2 order book depth around the spread with visual size bars (and `◀ our bid` / `◀ our ask` markers when running a `*_maker` strategy).
4. **`WALLET`** — total, free, and reserved balances for each asset (`USDT`, `SOL`, etc.) and your fee-inclusive average entry price.
5. **`ACTIVITY`** — timestamped log of connection status, signals, fills, cancels, and risk events.

> **Tip — Why didn't my bot make any trades yet?**
> Check the **`BOT`** panel! First, wait for the `window` warm-up to finish. Second, if the market is calm and moving only `±0.03%` per minute while `entry_below = "0.20%"`, no dip was deep enough to trigger an entry. You can test tighter thresholds anytime with `--set strategy.window=20s --set strategy.entry_below=0.04%`.

> **Tip — Resuming across restarts (`--state`):**
> Add `--state recordings/sol-state.toml` to keep your virtual wallet, open positions, and resting limit orders alive across `Ctrl+C` restarts.

---

## 5. The Offline Research Loop (`capture` -> `strategy` -> `optimize` -> `compare`)

Live watching is great for intuition, but waiting in real time to test 20 ideas is slow. Because `--record recordings/sol-first.csv` saved every depth update and trade, you can now run **months of experiments in seconds** offline.

### Step 5.1: Record longer market sessions (`capture`)

You can also record pure market data without running a strategy:

```bash
# Single pair (10 minutes = 600s):
./build-live/tickforge capture recordings/sol-train.csv 600 --symbol SOLUSDT
./build-live/tickforge capture recordings/sol-test.csv 600 --symbol SOLUSDT

# Or multiple pairs simultaneously in one synchronized file:
./build-live/tickforge capture recordings/tri.csv 300 --symbol BTCUSDT,ETHUSDT,ETHBTC
```

### Step 5.2: Replay & experiment instantly with `--set` (`strategy`)

Test switching from market orders (`mean_reversion`) to post-only limit orders (`mean_reversion_maker`) on the exact same recording:

```bash
./build-live/tickforge strategy recordings/sol-first.csv \
    --config first-strategy.toml \
    --set strategy.type=mean_reversion_maker \
    --set strategy.reprice=0.05%
```

### Step 5.3: Search parameters systematically (`optimize`)

Create `search-sol.toml` defining the grid of parameters to test:

```toml
version = 1

[search]
min_round_trips = 2      # Ignore parameter combos that barely traded
selection = "plateau"    # Prefer stable regions (averages score with grid neighbours)
show = 10

[[parameter]]
key = "strategy.window"
values = ["30s", "60s", "180s"]

[[parameter]]
key = "strategy.entry_below"
values = ["0.08%", "0.15%", "0.25%"]

[[parameter]]
key = "strategy.take_profit"
values = ["0.15%", "0.25%", "0.40%"]
```

Run the search on `sol-train.csv` and evaluate top candidates out-of-sample on `sol-test.csv`:

```bash
./build-live/tickforge optimize \
    --config first-strategy.toml \
    --search search-sol.toml \
    --train recordings/sol-train.csv \
    --test recordings/sol-test.csv \
    --report reports/sol-opt
```

If an eligible candidate is found, `optimize` writes a ready-to-run **`reports/sol-opt-best.toml`**!

### Step 5.4: Stress-test execution assumptions (`compare`)

Does `sol-opt-best.toml` still make money if your network adds `50 ms` of order latency or if fee tiers change? Run `compare`:

```bash
./build-live/tickforge compare \
    --config reports/sol-opt-best.toml \
    --assumptions examples/assumptions-spot.toml \
    --session recordings/sol-test.csv \
    --report reports/sol-cmp
```

For maker strategies (`*_maker`), use `examples/assumptions-maker.toml` to compare `conservative`, `proportional`, and `trade_through` queue models. If a maker strategy makes money under `proportional` but loses heavily under `conservative` / `trade_through`, its apparent edge comes from optimistic queue fills rather than true alpha.

---

## 6. Reading CSV Reports & Diagnosing Strategy Quality

Passing `--report reports/sol-first` creates:
- **`reports/sol-first-summary.csv`** — key-value summary of all effective config inputs, trade counts, fees, markouts, ending wallet balances, realized/unrealized/total PnL, risk state, and `status,complete` on the final line.
- **`reports/sol-first-orders.csv`** — every submitted order (including rejected and cancelled orders), fill counts, fees, and post-order ledger state.
- **`reports/sol-first-fills.csv`** — every individual fill with price, quantity, fee, `maker`/`taker`, fill `source` (`take`, `queue`, `trade_through`, `book_cross`), queue size ahead at entry, and level share.
- **`reports/sol-first-markouts.csv`** — **post-fill price movement** at **1 s, 10 s, and 60 s** after each fill (positive = price moved in your favor after you traded; negative = adverse selection).

**How to use markouts:**
- **Negative 1 s maker markouts** mean your resting limit orders mostly get filled right as aggressive flow pushes through your level (*adverse selection*) — try widening `entry_below` or tightening `reprice`.
- **Positive markouts before fees, negative net PnL** mean your directional signal has genuine predictive power, but taker fees (`fee`) or spread costs are too high — try converting the entry to `mean_reversion_maker` (`maker_fee`) or targeting larger moves (`window` / `entry_below` / `take_profit`).

---

## 7. Next Steps: Portfolios & Cross-Pair Strategies

Once you are comfortable with a single strategy, explore multi-strategy and multi-pair setups shipped in `examples/`:

1. **Multi-strategy portfolio on one pair (`[[strategies]]`):**
   ```bash
   ./build-live/tickforge live --config examples/multi-strategy.toml --duration 180
   ```
   Runs `mr_taker` and `mr_maker` side by side on `BTCUSDT` with isolated sub-ledgers and self-trade prevention.

2. **Cross-pair impulse (`lead_lag` — `BTCUSDT` -> `SOLUSDT`):**
   ```bash
   ./build-live/tickforge live --config examples/lead-lag.toml --duration 180
   ```

3. **Three-pair cross-currency arbitrage (`cross_arb` — `BTCUSDT` + `ETHUSDT` + `ETHBTC`):**
   ```bash
   ./build-live/tickforge live --config examples/triangular-arb.toml --duration 180
   ```

4. **Writing custom strategies in Python, Lua, Go, Rust, or C++ (no C++ recompile needed):**
   `tickforge` includes an isolated WebAssembly sandbox (`WAMR`) and prebuilt guest runtimes under `runtimes/` (`python.wasm` for `.py` scripts, `lua.wasm` for `.lua` scripts, `go.wasm` for `.go` scripts):
   ```bash
   ./build-live/tickforge strategy examples/threshold-market.csv --config examples/python-strategy.toml
   ./build-live/tickforge strategy examples/threshold-market.csv --config examples/go-strategy.toml
   ./build-live/tickforge strategy examples/threshold-market.csv --config examples/wasm-strategy.toml
   ```
   Just point `[strategy] file = "my_bot.py"` (or `.lua` / `.go`) in TOML, read your parameters with `tf.param_f64(...)` / `tf.ParamF64(...)` during initialization, and submit orders from `on_market` / `tf_on_market` — `strategy`, `live`, `optimize`, `compare`, `--state`, and `[[strategies]]` portfolios all work identically to built-in C++ policies. See [`sdk/python/README.md`](../sdk/python/README.md), [`sdk/lua/README.md`](../sdk/lua/README.md), [`sdk/go/README.md`](../sdk/go/README.md), [`sdk/rust/README.md`](../sdk/rust/README.md), [`sdk/cpp/README.md`](../sdk/cpp/README.md), and [`docs/strategies.md`](strategies.md) for full details.

5. **Extending native built-in C++ strategies:**
   Check [`src/strategy/include/tickforge/strategy/strategy.hpp`](../src/strategy/include/tickforge/strategy/strategy.hpp) and [`docs/strategies.md`](strategies.md) — implement `Strategy::on_market(const View&)` returning `Place` / `Cancel` / `Notice` actions and wire its TOML keys in `src/app/paper_scenario.cpp`.
