---
title: Automatic strategies in offline paper trading
---

# Automatic strategies in offline paper trading

Run from the repository root with your actual executable path:

```sh
out/build/wsl-live-local/tickforge strategy examples/threshold-market.csv --config examples/threshold.toml
```

In Visual Studio, use a WSL startup item with the same target/working directory as
paper trading and these arguments:

```json
"args": ["strategy", "examples/threshold-market.csv", "--config", "examples/threshold.toml"]
```

This is a deterministic teaching example. Thresholds are experimental inputs,
not a prediction or evidence of profitability. The command replays a file as fast
as possible; it does not trade on the live network stream. Live capture can produce
the input file for a later experiment. The summary reports realized/unrealized PnL
using the rules in [paper trading](paper-trading.md); the policy itself does not use PnL.

## Components and event order

```mermaid
flowchart LR
    Replay[core: replay] --> App[app: paper_session]
    App --> Sim[execution: Simulator]
    Sim --> View[Current quotes and availability]
    Account[accounting: Account] --> View
    View --> Strategy[strategy: Strategy / Threshold]
    Strategy --> Request[Order proposal]
    Request --> Manager[execution: OrderManager]
    Manager --> Sim
    Manager --> Account
    Manager --> Journal[app: paper_reporter]
```

For each event the app first updates the simulator, then builds a value snapshot
of current bid/ask, availability, event time, confirmed balances, and the position
(cost basis and realized PnL). Bid/ask are the best levels still executable for
this account: recorded size minus liquidity consumed by earlier virtual orders. The view
also carries the account risk state (`buys_allowed`, `sells_allowed`, see
[risk limits](paper-trading.md#risk-limits)); the threshold policy proposes no buy in
reduce-only and nothing when halted. The view also lists the account's **open
orders** (in flight or resting) with their filled quantity and whether a cancel was
requested. The app invokes `Strategy::on_market` once per event and carries out the
returned **actions** in order:

| Action | Meaning |
| --- | --- |
| `Place{order, signal}` | submit a market or limit order through the risk/reservation/execution path |
| `Cancel{order_id}` | request a cancel; it may arrive after the order filled |
| `Notice{text}` | explain a decision in the journal (for example a cooldown start) |

The journal prints the triggering event and signal before each request, then fills,
fees, and resulting balances. The next decision sees the confirmed result, including
partial fills, resting orders, or rejected requests.

`strategy/strategy.hpp` defines that interface and value snapshot. It has no file,
console, socket, or simulator dependency. `rules.hpp/.cpp` holds the rules both
policies share: break-even selling with ledger-identical rounding, the stop-loss
trigger, the post-stop cooldown, and the usable-quote check. `threshold.*` implements
the market-order policy, `threshold_maker.*` the limit-order policy, and
`mean_reversion.*` the policy relative to a moving average. `tickforge_strategy` has its own directory and CMake
target and depends only on core types and accounting balances. The application
assembles these components; changing a strategy does not change the ledger.

## Two policies: `threshold` and `threshold_maker`

`[strategy] type` selects one of two classes with the same configuration keys. They
differ in logic rather than in a parameter, so they are separate classes instead of one
class with a flag; their shared rules live in `rules.*`.

| | `threshold` | `threshold_maker` |
| --- | --- | --- |
| Entry | market buy when ask <= `buy_below` | post-only limit bid at min(`buy_below`, best bid), resting |
| Exit | market sell when bid >= `sell_above` and not at a loss | post-only limit ask at max(`sell_above`, break-even after the maker fee, best bid + 1 tick) |
| Fees | taker on every fill | maker on resting fills |
| Partial entry | the remainder is cancelled at once | a still-resting bid is cancelled once any BTC is held |
| Stop-loss | market sell | cancel the resting ask first (its BTC is reserved), then market sell |
| State | balances only | balances plus its open orders |

The maker never chases: a resting order stays until it fills, the position changes, or
the risk guard cancels it. The bid is never above the best bid and the ask never at or
below it, so post-only never refuses. One tick is one price atom (0.01 USDT, the
BTCUSDT tick). Every fill of the maker waits for real trades to reach it through the
[queue model](paper-trading.md#limit-orders-and-the-queue-model), so the maker fills
less often and at worse moments (adverse selection) than its prices suggest.

## Running multiple strategies on one account (`[[strategies]]`)

A single `[strategy]` table trades with the entire `[account]` balance. To run a
portfolio of independent policies on one venue account without letting them overwrite
each other's positions, cost basis, or resting orders, define `[[strategies]]` tables
instead (`examples/multi-strategy.toml`):

```toml
[account]
usdt = "1000"

[execution]
fee = "0.075%"
maker_fee = "0.02%"
stp = "cancel_taker"     # "cancel_taker" (default), "cancel_maker", or "cancel_both"
quantity_step = "0.00001"
max_order = "0.01"
max_position = "0.02"
stale_after = "5s"

[risk]
max_loss = "15"
max_drawdown = "25"
max_orders_per_minute = 60

[[strategies]]
id = "mr_taker"
usdt = "400"
max_position = "0.005"   # optional per-strategy BTC cap
type = "mean_reversion"
window = "5min"
entry_below = "0.15%"
take_profit = "0.30%"
quantity = "0.001"
buy_budget = "90"
risk.max_loss = "5"
risk.max_orders_per_minute = 20

[[strategies]]
id = "mr_maker"
usdt = "500"
type = "mean_reversion_maker"
window = "15min"
entry_below = "0.12%"
reprice = "0.05%"
take_profit = "0.25%"
quantity = "0.001"
buy_budget = "90"
risk.max_loss = "5"
```

- **Capital allocation & sub-ledgers.** Each `[[strategies]]` entry carries a unique
  lowercase `id` and dedicated starting `usdt` (plus optional `btc` and `btc_cost`). The
  sum of allocated capital must not exceed `[account]`; any remainder stays in the
  account's unallocated reserve. Every strategy's `View` sees **only its own sub-ledger**
  and **only its own open orders**, while `engine::Session` assigns unique account-wide
  order IDs and evaluates strategies strictly in declaration order.
- **Two-level risk quarantine.** Each order first passes its strategy's own `RiskGuard`
  (`risk.*`) and optional `max_position`. If a strategy hits `max_loss`, `max_drawdown`,
  or `max_orders_per_minute`, only that strategy enters `reduce-only` or `halted` (and
  only its forbidden resting orders are cancelled); sibling strategies keep trading and
  the quarantined strategy does not consume the account-level rate limit. Orders that
  pass the strategy guard are then checked against the shared `[risk]` guard and
  `execution.max_position`.
- **Self-trade prevention (`execution.stp`).** Because all strategies share one venue
  account and simulator book, an aggressive or crossing order from one strategy is
  checked against resting opposite limit orders of sibling strategies (after consuming
  stranger depth `queue_ahead` ahead of our resting order at that price):
  `cancel_taker` (default) keeps the resting maker order and cancels the incoming
  remainder (`self_trade`); `cancel_maker` cancels the resting order and lets the
  incoming order continue; `cancel_both` cancels both.
- **Overrides, search, and comparison.** `--set` addresses individual entries by `id`,
  for example `--set strategies.mr_maker.entry_below=0.18%` or
  `--set strategies.mr_maker.risk.max_loss=3`, so `strategy`, `live`, `optimize`
  (`examples/search-multi-strategy.toml`), and `compare` work with multi-strategy
  configs directly.

## Relative policies: `mean_reversion` and `mean_reversion_maker`

The threshold policies need absolute prices in the config. Choosing them is manual
fitting to one session, and they do not carry over: a price range that suited one hour
may never be reached in the next. `mean_reversion` (market orders) and
`mean_reversion_maker` (resting post-only limit orders) have no absolute prices at all;
they learn their reference from the market while they run (`examples/mean-reversion.toml`
and `examples/mean-reversion-maker.toml`):

```toml
[strategy]
type = "mean_reversion" # or "mean_reversion_maker"
window = "10min"        # average of the mid price over this much recent time; also the warm-up
entry_below = "0.15%"   # buy when the price is this far below the average
reprice = "0.05%"       # mean_reversion_maker only: re-quote a resting bid once entry drifts by >= this much (0% = off)
take_profit = "0.3%"    # sell when the price is this far above the purchase price, never at a loss
quantity = "0.001"
buy_budget = "90"
stop_loss = "0.5%"      # optional, default 0% (off)
cooldown = "60s"        # optional, default 0s; requires a stop-loss
max_gap = "10s"         # optional, default 10s
```

- **Reference.** Once per second of session time the policy samples the mid price
  `(bid + ask) / 2`; the reference is the average of the last `window` of samples.
  Sampling by time, not per event, keeps a burst of a thousand updates from outweighing
  a quiet minute. A second without any event repeats the last mid, because no event
  means an unchanged book. The current price joins the average before the decision, so
  a sudden drop must exceed `entry_below` against an average that already includes it.
- **Warm-up.** Until the window is full it only watches: no buys. A stretch longer than
  `max_gap` without a usable quote (no trusted book, a reconnect) clears the history,
  and the warm-up starts again, because the old average may no longer describe the
  market. Shorter gaps repeat the last mid.
- **Entry (`mean_reversion` vs `mean_reversion_maker`).** Flat, warm, and not in a
  cooldown: `mean_reversion` sends a market buy when the best ask is at least
  `entry_below` below the average. `mean_reversion_maker` instead rests a `post_only`
  limit buy at `min(entry_price, best_bid)` and leaves it undisturbed to preserve queue
  priority until the desired bid drifts by at least `reprice` (default `0.05%`; `0%`
  disables drift repricing) or warm-up / buy permission is lost.
- **Exit.** `mean_reversion` mirrors `threshold` (market stop-loss first, else market
  sale once the bid is `take_profit` above cost and covers the taker fee).
  `mean_reversion_maker` mirrors `threshold_maker`: cancels any partial-entry bid, rests
  a `post_only` ask at `max(cost * (1 + take_profit), break-even after maker_fee,
  best_bid + 1 tick)`, and on stop-loss cancels the resting ask before selling at market.
  Exits do not need the average, so they continue through a warm-up.
- **Weakness.** In a long trend down, the average follows the price down, and the
  policy keeps finding "dips" while the position does not recover. The stop-loss and
  the cooldown are its protection.

Window, entry, and take-profit are still parameters someone chooses. Unlike absolute
prices they transfer between sessions, which makes them worth searching offline on
recordings and checking on other recordings.

## Cross-pair strategies: `cross_arb` and `lead_lag`

When a session records or streams multiple Spot pairs simultaneously (`instruments = [...]`),
strategies receive `View::markets` (executable bid/ask and availability for every
`InstrumentId`) and `View::assets` (the confirmed multi-asset spot wallet).

### Triangular cross-currency arbitrage (`cross_arb`)

`cross_arb` (`examples/triangular-arb.toml`) monitors three Spot books forming a currency
triangle `(Q, A, B)` — `anchor = A/Q` (e.g. `BTCUSDT`), `target = B/Q` (e.g. `ETHUSDT`),
and `cross = B/A` (e.g. `ETHBTC`):

- **Forward cycle (`Q -> A -> B -> Q`):** buy `anchor` at ask -> buy `cross` at ask -> sell `target` at bid.
- **Reverse cycle (`Q -> B -> A -> Q`):** buy `target` at ask -> sell `cross` at bid -> sell `anchor` at bid.
- **Honest spot leg execution:** Spot accounts cannot naked-short intermediate coins. Each
  leg submits a market order sized from confirmed wallet inventory (`View::assets`) and
  venue `LOT_SIZE` / `NOTIONAL` filters. Legs 2 and 3 spend only what the previous leg
  added to the wallet (measured against the balance before that leg), so holdings of `A`
  or `B` outside the cycle are never traded; a leg 1 that did not fill (for example,
  rejected by risk) ends the cycle with a notice instead of converting older holdings. With zero order latency all three legs execute
  sequentially on the triggering event; with `order_latency > 0`, legs 2 and 3 wait for
  prior fills to settle, exposing real leg-risk in `compare`.

### Cross-pair impulse (`lead_lag`)

`lead_lag` (`examples/lead-lag.toml`) watches `leader` (e.g. `BTCUSDT`) and trades
`follower` (e.g. `SOLUSDT`):

- Samples both mid prices once per second over `window` (with `max_gap` warm-up reset).
- Enters `follower` at market when `leader` rallies by at least `signal` over `window`
  and leads `follower` by at least `lag`.
- Exits `follower` on `take_profit` (never below fee-adjusted cost), `stop_loss` (with
  optional `cooldown`), or `max_hold` time-stop (when profitable after fees).

Single-pair policies (`threshold*`, `mean_reversion*`) can also run inside a multi-pair
`[[strategies]]` portfolio by setting `instrument = "ETHUSDT"` on their entry.

## WebAssembly & Script Strategies (No C++ Recompile Needed)

In addition to built-in C++ policies (`type = "..."`), `[strategy]` and `[[strategies]]`
can load sandboxed WebAssembly modules or plain-text scripts powered by drop-in guest
runtimes under `runtimes/`:

- **`file = "path"` (auto-detected):** if the file begins with the `\0asm` magic header (and
  `runtime` is omitted), `tickforge` executes it directly as a compiled WASM strategy
  module (`examples/wasm-strategy.toml`). Otherwise, it treats the file as a script and
  resolves a guest runtime by extension (`examples/python-strategy.toml`).
- **`wasm = "path.wasm"` (explicit binary):** requires the `\0asm` header and forbids `runtime`.
- **`script = "path"` (explicit script):** always loads via a guest runtime even when
  accompanied by an explicit `runtime = "path/to/runtime.wasm"`.
- **`max_memory_kb` (optional):** linear memory limit in KiB (default `4096` for direct WASM,
  or the runtime manifest's `default_memory_kb` — `8192` for Python, Lua, and Go scripts; compiled
  standard Go `wasip1` modules typically set `max_memory_kb = 16384`).
- **`instrument` (optional):** scopes a single-pair WASM/script strategy inside a multi-pair
  session (`tf.target_instrument()` / `tf_target_instrument()`).

### Zero-hardcode runtime discovery (`runtimes/`)

When `runtime` is omitted for a script, `tickforge` scans `TICKFORGE_RUNTIMES_DIR`,
`./runtimes`, `<executable_dir>/runtimes`, and `<config_dir>/runtimes` in order:

1. Any `*.toml` manifest (`version = 1`, `name`, `wasm`, `extensions = [".py"]`, optional
   `default_memory_kb`) matching the script's lowercase extension selects that guest runtime.
   Duplicate extensions in the same directory fail fast.
2. Fallback convention: if no manifest matches, `<dir>/<ext_without_dot>.wasm` is used if
   present (for example `.lua` -> `lua.wasm`).

Shipped zero-toolchain runtimes:
- **Python (`runtimes/python.toml` + `runtimes/python.wasm`):** `.py` scripts (`sdk/python/`)
- **Lua (`runtimes/lua.toml` + `runtimes/lua.wasm`):** `.lua` scripts (`sdk/lua/`)
- **Go (`runtimes/go.toml` + `runtimes/go.wasm`):** `.go` scripts (`sdk/go/` — the same code also compiles via `GOOS=wasip1 GOARCH=wasm go build -buildmode=c-shared` or TinyGo)

### Sandbox guarantees & Host ABI

WAMR builds with `WAMR_BUILD_LIBC_WASI=0` and exposes only sealed, deterministic
`wasi_snapshot_preview1` stubs (so compiled Go `wasip1` modules work without touching host
clocks, entropy, filesystem, sockets, or environment variables, and `proc_exit` traps cleanly).
Every custom parameter placed inside `[strategy]` or `[[strategies]]` (such as `buy_below` or
`window`) is passed as text and tracked during `tf_init()`: **any config key that the guest
does not read fails validation at startup**, catching typos immediately before replay or live
trading.

Guest modules export `tf_init() -> i32` and `tf_on_market(inst: i32) -> i32` (plus optional
`_initialize() -> ()` and `tf_set_next_order_id(i64) -> ()`) and import the
`env` host ABI (`tf_param_*`, `tf_now_ns`, `tf_ordinal`, `tf_book_available`, exact integer
`*_atoms` and scaled `*_f64` prices/quantities/balances, `tf_place_market_*`,
`tf_place_limit_*`, `tf_cancel_order`, `tf_open_order_*`, `tf_notice`, `tf_set_status`, and
`tf_fail`). Ready-to-build starter SDKs live in [`sdk/python/`](../sdk/python/README.md),
[`sdk/lua/`](../sdk/lua/README.md), [`sdk/go/`](../sdk/go/README.md),
[`sdk/rust/`](../sdk/rust/README.md), and [`sdk/cpp/`](../sdk/cpp/README.md).

## Configuration

The [TOML config](paper-trading.md#config-file-toml-version-1) uses the same
`[account]` and `[execution]` tables as scripted experiments. Instead of
`[[orders]]` it has one `[strategy]` table (`examples/threshold.toml`):

```toml
[strategy]
type = "threshold"
buy_below = "100.00"   # buy when the best ask is at or below
sell_above = "102.00"  # sell when the best bid is at or above
quantity = "0.002"     # BTC per request
buy_budget = "10"      # USDT per buy, including fees
stop_loss = "0%"       # optional, default 0% (off)
cooldown = "0s"        # optional, default 0s; requires a stop-loss
```

The example means buy when ask <= 100.00 USDT, sell when bid >= 102.00 USDT,
request 0.002 BTC, and spend at most 10 USDT per buy including fees. Buy price must
be positive and below sell price. Quantity must be positive and aligned with the
execution quantity step; budget must be positive. Risk limits still apply. Any value
can be varied per run, for example `--set strategy.stop_loss=0.2%`. The `paper`
command rejects a `[strategy]` table, and `strategy` requires one.

When flat, the policy proposes a buy at or below the threshold. When holding BTC,
it proposes a sale at or above the other threshold, capped by the configured lot,
available inventory, and the size of the best executable bid, then rounded down to
the quantity step. Capping by the best bid keeps the whole sale at the checked price
instead of slipping to lower levels.

A sale is also proposed only if it does not realize a loss: proceeds after the sale
fee must cover the sold share of the cost basis. With average cost `A` and fee rate
`f`, this means roughly `bid * (1 - f) >= A`. The check uses the same integer
rounding as the simulator and ledger (proceeds down, fee up, sold cost up), so the
decision and the accounting agree on break-even cases. The fee rate is taken from the
`config` row. Without a stop-loss, the consequence is visible in experiments: after a
price drop the policy holds BTC indefinitely.

## Stop-loss

The optional `stop_loss` percentage (`"0%"` or absent disables it) exits a
losing position. When held BTC valued at the best executable bid is at least that
far below its cost basis, the policy sells the position at market:

```text
held BTC * bid <= cost basis * (1 - stop_loss)
```

The limit rounds up, so rounding never delays the stop. The stop takes priority over
the sell threshold and skips the break-even check and the best-bid size cap: it
prefers leaving to waiting, accepting slippage. The configured lot still caps the
request. The journal labels it `STOP-LOSS`. The realized loss is usually larger than
the stop distance: add the exit fee, slippage, and the gap between events.

Two consequences matter when choosing the value:

- The cost basis already includes the buy fee, and a fresh position is valued at the
  bid, below the ask it was bought at. Right after a buy the position is therefore
  "down" by roughly the buy fee plus the spread. A stop narrower than that fires
  immediately after every purchase.
- Without a cooldown, the policy is flat after a stop and buys again on the next
  event while ask <= the buy threshold. A stop close to the entry price turns a
  sideways market into repeated buy/stop round trips, each paying two fees.

On a private 15-minute BTCUSDT recording with 0.1% fees, a 0.1% stop without a
cooldown produced dozens of such round trips and lost tens of USDT on a 0.01 BTC lot,
while a 0.2% stop triggered rarely. Recordings are not in Git; the effect is
reproduced by the synthetic CLI test, where the policy stops out and immediately rebuys.

## Cooldown after a stop-loss

The optional `cooldown` duration pauses new **buys** after a stop-loss
exit. It requires a stop-loss; a cooldown without one is rejected because it would
silently do nothing. Design choices:

- **Recorded time, not event count.** Event rates follow market activity: a fast
  market would make an event-count pause shortest exactly when it matters most. The
  pause uses `receive_elapsed_ns`, the recorded monotonic offset, so replay remains
  deterministic. Exchange timestamps are missing for snapshots and need not increase;
  the computer's current clock has no relation to a replayed session.
- **Only after a stop-loss.** After a take-profit sale `ask > bid >= sell threshold >
  buy threshold`, so an immediate rebuy is impossible anyway.
- **Only buys wait.** Stops and take-profit sales are never delayed: blocking a stop
  would defeat its purpose.
- **Started by confirmed balances.** Proposing a stop starts nothing: the order may be
  rejected or fill partially, and the stop then retries. The pause starts at the
  first event whose view shows no BTC after a stop proposal, even if quotes are
  unavailable at that moment. Otherwise a long series of rejected stops could use up
  the pause before the exit actually happened. Because the view follows the event
  that executed the stop, the pause starts one event after the fill.

The journal prints `Cooldown | event #N | ... no buys until elapsed=T ns`. On the same
private recordings, a 30 or 120 second cooldown cut the 0.1% stop's round trips
several times and reduced its loss accordingly. The results remained negative: the
cooldown limits repeated entries but cannot make a stop narrower than fee plus spread
useful. It does not top up
a partial buy. Inventory below one step remains as dust. Open reservations block
decisions. Missing, stale, invalid, or crossed quotes produce no order.

Decisions are per recorded event, including trades. Rejected or cancelled buys
can be retried on later events with new IDs while the condition holds. Virtual
depth remains depleted until the simulator observes a replenishing level update
or snapshot. There is no cooldown, price slippage limit, or guaranteed execution
price: the threshold triggers a market order, which may cross further depth.
The budget caps buy spending. These assumptions must be considered when comparing
sessions with different event rates or depth coverage.

## Verified synthetic example

The first snapshot offers only 0.001 BTC, so the requested 0.002 BTC buy is partial.
A reset blocks decisions, and a later snapshot allows selling the 0.001 BTC
actually held. The final trade triggers no order. Add `--summary-only` for a compact
report with the replay identity, result, order outcomes, and any fill warning about
market-data gaps. Use `--tui` in an interactive terminal to open the replay summary
after the run. Enter `o` to list order reports, a row number to inspect fills, `s`
to return to the summary, or `q` to exit. With redirected input or output, `--tui`
prints the compact summary. Expected result excerpt:

```text
SESSION SUMMARY | simulated trading
  Net P&L        +0.001798 USDT
  Ending equity  100.001798 USDT
  Realized       +0.001798 USDT
  Unrealized     +0 USDT

EXECUTION
  Paper complete | 2 requests | 0 rejected | 2 fills | fees=0.000202 USDT
  Order outcomes | 1 fully filled | 1 partially filled (remainder cancelled) | 0 cancelled without fills
```

Tests verify break-even selling, stop-loss triggering and priority, decisions after
partial/rejected execution, invalid data, reserves, quantity steps, unavailable
funds, invalid configuration, and exact deterministic
CLI output on two runs. The strategy receives no future events; the app provides
one snapshot only after the current event has been applied.
