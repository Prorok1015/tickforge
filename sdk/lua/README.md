# TickForge Lua Strategy SDK (Zero-Toolchain)

`tickforge` ships with an embedded WebAssembly Lua runtime (`runtimes/lua.wasm` + `runtimes/lua.toml`).
You do **not** need Lua, Cargo, or a C++ compiler installed to write and run `.lua` strategies.

## IDE Autocomplete (VS Code / Neovim LuaLS)

`sdk/lua/tf.lua` provides LuaLS (`---@meta`) annotations for the global `tf` table, wired automatically via `.luarc.json` at the workspace root. Opening any `.lua` strategy in VS Code with the **Lua (`sumneko.lua`)** extension gives full autocomplete and parameter types for `tf.*`.

## Quick Start

1. Copy `sdk/lua/threshold_template.lua` (or write a `.lua` file defining `function init()` and `function on_market(inst)`):

```lua
local buy_below, sell_above, qty, budget = 0.0, 0.0, 0.0, 0.0

function init()
    buy_below = tf.param_f64("buy_below")
    sell_above = tf.param_f64("sell_above")
    qty = tf.param_f64("quantity")
    budget = tf.param_f64("buy_budget")
    tf.set_status("watching thresholds")
end

function on_market(inst)
    if not tf.book_available(inst) or tf.open_order_count() > 0 then return end
    local held = tf.available("BTC")
    local ask = tf.best_ask(inst)
    local bid = tf.best_bid(inst)
    if held == 0.0 and tf.buys_allowed() and ask > 0.0 and ask <= buy_below then
        tf.buy_market(inst, qty, math.min(budget, tf.available("USDT")))
    elseif held > 0.0 and tf.sells_allowed() and bid >= sell_above then
        tf.sell_market(inst, math.min(qty, held))
    end
end
```

2. Point `[strategy] file = "my_strategy.lua"` in your TOML config and run:

```sh
tickforge strategy examples/threshold-market.csv --config my-lua.toml
```
