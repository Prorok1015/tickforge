# TickForge Python Strategy SDK (Zero-Toolchain)

`tickforge` ships with an embedded WebAssembly Python runtime (`runtimes/python.wasm` + `runtimes/python.toml`).
You do **not** need Python, Cargo, or a C++ compiler installed to write and run `.py` strategies.

## IDE Autocomplete (VS Code / PyCharm / Cursor)

`sdk/python/tf.pyi` provides PEP 561 type stubs and docstrings for `import tf`, wired automatically via `pyrightconfig.json` and `.vscode/settings.json`. If you keep strategies in an external folder outside the workspace, add `sdk/python` to `python.analysis.extraPaths` (or copy `tf.pyi` next to your `.py` script).

## Quick Start

1. Write a `.py` file defining `def init():` (optional) and `def on_market(inst):`:

```python
import tf

def init():
    global buy_below, sell_above, qty, budget
    buy_below = tf.param_f64("buy_below")
    sell_above = tf.param_f64("sell_above")
    qty = tf.param_f64("quantity")
    budget = tf.param_f64("buy_budget")
    tf.set_status(f"waiting: buy <= {buy_below:.2f}, sell >= {sell_above:.2f}")

def on_market(inst):
    if not tf.book_available(inst) or tf.open_order_count() > 0:
        return
    held = tf.available("BTC")
    ask = tf.best_ask(inst)
    bid = tf.best_bid(inst)
    if held == 0.0 and tf.buys_allowed() and ask > 0.0 and ask <= buy_below:
        tf.buy_market(inst, qty, min(budget, tf.available("USDT")))
    elif held > 0.0 and tf.sells_allowed() and bid >= sell_above:
        tf.sell_market(inst, min(qty, held))
```

2. Point a TOML config at your `.py` file:

```toml
[strategy]
file = "my_strategy.py"
buy_below = "100.00"
sell_above = "102.00"
quantity = "0.002"
buy_budget = "1"
```

3. Run with `tickforge strategy`, `tickforge live`, `tickforge optimize`, or `tickforge compare`:

```sh
tickforge strategy examples/threshold-market.csv --config examples/python-strategy.toml
```

## `tf` Module Reference

### Config Parameters (call in `init()` — unread TOML keys are rejected!)
- `tf.param_str(key, default=...)` / `tf.param(key, default=...)` -> `str`
- `tf.param_int(key, default=...)` / `tf.param_i64(key, default=...)` -> `int`
- `tf.param_float(key, default=...)` / `tf.param_f64(key, default=...)` -> `float`
- `tf.param_duration_ns(key, default=...)` -> `int` (parses `"60s"`, `"5min"`, `"100ms"`, `"500ns"`)
- `tf.param_ppm(key, default=...)` -> `int` (parses `"0.15%"` -> `1500` ppm)

### Instruments & Fees
- `tf.instrument_count()` -> `int`, `tf.target_instrument()` -> `int`, `tf.find_instrument(symbol)` -> `int`
- `tf.instrument_price_scale(inst)`, `tf.instrument_qty_scale(inst)`, `tf.instrument_quote_scale(inst)` -> `int`
- `tf.instrument_price_tick_atoms(inst)`, `tf.instrument_qty_step_atoms(inst)` -> `int`
- `tf.fee_ppm()`, `tf.maker_fee_ppm()` -> `int`

### Market State & Wallet
- `tf.now_ns()` -> `int` (monotonic elapsed nanoseconds; no system clock)
- `tf.ordinal()` -> `int`
- `tf.book_available(inst=0)` -> `bool`
- `tf.best_bid(inst=0)`, `tf.best_ask(inst=0)`, `tf.best_bid_qty(inst=0)`, `tf.best_ask_qty(inst=0)` -> `float`
- `tf.best_bid_atoms(inst=0)`, `tf.best_ask_atoms(inst=0)`, `tf.best_bid_qty_atoms(inst=0)`, `tf.best_ask_qty_atoms(inst=0)` -> `int`
- `tf.buys_allowed()`, `tf.sells_allowed()` -> `bool`
- `tf.available(asset)` -> `float`, `tf.available_atoms(asset)` -> `int`, `tf.cost_basis(asset)` -> `float`
- `tf.open_order_count()`, `tf.open_order_id(i)`, `tf.open_order_side(i)`, `tf.open_order_instrument(i)`, `tf.open_order_price(i)`, `tf.open_order_qty(i)`

### Orders & Diagnostics
- `tf.buy_market(inst, qty, max_spend, signal=tf.SIGNAL_BUY)` -> `order_id`
- `tf.sell_market(inst, qty, signal=tf.SIGNAL_TAKE_PROFIT)` -> `order_id`
- `tf.buy_limit(inst, qty, price, post_only=True, signal=tf.SIGNAL_BUY)` -> `order_id`
- `tf.sell_limit(inst, qty, price, post_only=True, signal=tf.SIGNAL_TAKE_PROFIT)` -> `order_id`
- `tf.place_market(inst, side, qty, max_spend, signal=0)` / `tf.place_market_atoms(...)`
- `tf.place_limit(inst, side, qty, price, post_only=True, signal=0)` / `tf.place_limit_atoms(...)`
- `tf.cancel(order_id)` -> `bool`
- `tf.notice(text)` / `tf.set_status(text)` / `tf.fail(text)`
