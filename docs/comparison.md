# Scenario comparison

A backtest result rests on execution assumptions: taker and maker fees, order and
report delays, staleness thresholds, and risk limits. `compare` runs one strategy
(or one scripted order list) across named assumption profiles on the same recorded
sessions and shows how its PnL, fills, risk state, and post-fill markouts change.
Unlike [parameter search](optimization.md), it never ranks or selects a winner: it
keeps scenario order and measures `dPnL` against a chosen baseline.

```sh
./build/tickforge compare --config reports/search-best.toml \
    --assumptions examples/assumptions-spot.toml \
    --session recordings/hour-4.csv --session recordings/hour-5.csv \
    --threads 8 --report reports/search
```

`optimize` and `compare` use distinct `--report` suffixes (`-candidates.csv` and
`-best.toml` vs `-scenarios.csv` and `-runs.csv`), so they chain cleanly under one
prefix:

```sh
./build/tickforge optimize --config examples/mean-reversion.toml \
    --search examples/search-mean-reversion.toml \
    --train recordings/hour-1.csv --train recordings/hour-2.csv \
    --test recordings/hour-3.csv --report reports/run1 \
&& ./build/tickforge compare --config reports/run1-best.toml \
    --assumptions examples/assumptions-spot.toml \
    --session recordings/hour-3.csv --report reports/run1
```

| Flag | Meaning |
| --- | --- |
| `--config` | the base experiment (`[strategy]` or scripted `[[orders]]`) |
| `--assumptions` | named scenarios and optional baseline (below) |
| `--session` (repeatable, required) | recorded sessions every scenario runs on |
| `--set KEY=VALUE` (repeatable) | applied to the base config before every scenario |
| `--threads N` | parallel runs, 1..256; default one per hardware thread |
| `--report PREFIX` | writes `PREFIX-scenarios.csv` and `PREFIX-runs.csv` (new files only) |

## The assumptions file

```toml
version = 1

[compare]
baseline = "bnb-50ms"   # optional; defaults to the first [[scenario]]

[[scenario]]
name = "ideal"
execution.fee = "0%"
execution.maker_fee = "0%"
execution.order_latency = "0ms"
execution.report_latency = "0ms"

[[scenario]]
name = "bnb-50ms"
execution.fee = "0.075%"
execution.maker_fee = "0.075%"
execution.order_latency = "50ms"
execution.report_latency = "50ms"
```

Each `[[scenario]]` names one profile and overrides any scalar table values of the
base config (`execution.*`, including `execution.queue_model` for resting limit
orders, `risk.*`, or `strategy.*` / `account.*` for A/B checks), following the same
exact string-decimal rules as `--set`. See `examples/assumptions-spot.toml` for fee
and latency tiers and `examples/assumptions-maker.toml` for comparing `"proportional"`,
`"conservative"`, and `"trade_through"` queue models on maker strategies. An empty
`[[scenario]]` with only `name` runs the base config as written. Every scenario is
validated before any session is loaded; thread count never changes results.

> [!NOTE]
> If the base config sets `execution.maker_fee` explicitly, overriding only
> `execution.fee` in a scenario leaves `maker_fee` at the base value. Set both in
> scenarios when comparing fee tiers.

## Reading the results

Changing execution assumptions changes more than fee deductions: strategies see
confirmed balances after `report_latency` and check their own fee-adjusted cost
basis before selling, so higher fees or delays can also reduce trade count (`trips`)
or leave inventory open at the end of a session.

`compare` therefore prints two tables in scenario order:

1. **Performance and risk:** total `PnL` (realized plus unrealized at the last
   trusted bid), `dPnL` (`PnL` minus the baseline scenario), `fees`, `trips` (closed
   sells), `max DD` (worst single-session drawdown), `risk` (`normal`, or how many
   sessions reached `reduce-only` / `halted`), and the scenario's overrides.
2. **Execution and fill quality:** requests (`req`), rejections (`rej`), in-flight
   orders cancelled without a trusted book (`nobk`), fills by evidence source
   (`take`, `thru`, `cross`, `queue`; see [paper trading](paper-trading.md#fill-diagnostics-and-markouts)),
   fills within 1 s of a data gap (`gap`), maximum resting level share (`max shr`),
   and combined post-fill markouts at `1s`, `10s`, and `60s` in USDT.

`PREFIX-scenarios.csv` records one row per scenario with effective execution and
risk parameters and exact integer-atom totals across all sessions, including separate
`taker` and `maker` markout counts, quantities, and quote atoms. `PREFIX-runs.csv`
records the same metrics per `(scenario, session)` pair so single-session outliers
are visible.
