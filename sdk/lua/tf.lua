---@meta
--- LuaLS type definitions for the embedded TickForge Lua host table (`tf`).
--- Provided automatically at runtime by `runtimes/lua.wasm`.

---@class tf
---@field BUY integer
---@field SELL integer
---@field SIGNAL_NONE integer
---@field SIGNAL_BUY integer
---@field SIGNAL_TAKE_PROFIT integer
---@field SIGNAL_STOP_LOSS integer
---@field SIGNAL_ARB_LEG integer
tf = {}

---Number of instruments in the current session (`1..N`).
---@return integer
function tf.instrument_count() end

---Pinned target instrument index (`0..N-1`), or `0` in single-pair sessions.
---@return integer
function tf.target_instrument() end

---Return instrument index (`0..N-1`) for `symbol` (e.g. `'BTCUSDT'`), or `-1` if absent.
---@param symbol string
---@return integer
function tf.find_instrument(symbol) end

---@param inst? integer
---@return integer
function tf.instrument_price_scale(inst) end

---@param inst? integer
---@return integer
function tf.instrument_qty_scale(inst) end

---@param inst? integer
---@return integer
function tf.instrument_quote_scale(inst) end

---@param inst? integer
---@return integer
function tf.instrument_price_tick_atoms(inst) end

---@param inst? integer
---@return integer
function tf.instrument_qty_step_atoms(inst) end

---Configured taker fee in parts per million (`1000` ppm = `0.10%`).
---@return integer
function tf.fee_ppm() end

---Configured maker fee in parts per million (`200` ppm = `0.02%`).
---@return integer
function tf.maker_fee_ppm() end

---Read a string parameter from `[strategy]` / `[[strategies]]`.
---@param key string
---@param default? string
---@return string
function tf.param(key, default) end

---@param key string
---@param default? string
---@return string
function tf.param_str(key, default) end

---@param key string
---@param default? string
---@return string
function tf.param_raw(key, default) end

---Read an integer parameter from `[strategy]` / `[[strategies]]`.
---@param key string
---@param default? integer
---@return integer
function tf.param_int(key, default) end

---@param key string
---@param default? integer
---@return integer
function tf.param_i64(key, default) end

---Read a decimal parameter as `number`.
---@param key string
---@param default? number
---@return number
function tf.param_float(key, default) end

---@param key string
---@param default? number
---@return number
function tf.param_f64(key, default) end

---Read a duration parameter (`'500ms'`, `'10s'`, `'5min'`) in nanoseconds.
---@param key string
---@param default? integer
---@return integer
function tf.param_duration_ns(key, default) end

---Read a percentage parameter (`'0.15%'` -> `1500` ppm) in parts per million.
---@param key string
---@param default? integer
---@return integer
function tf.param_ppm(key, default) end

---Monotonic elapsed session time in nanoseconds.
---@return integer
function tf.now_ns() end

---1-based ordinal of the current market event.
---@return integer
function tf.ordinal() end

---`true` when the order book for `inst` is synchronized and not stale.
---@param inst? integer
---@return boolean
function tf.book_available(inst) end

---Best executable bid price in decimal quote units.
---@param inst? integer
---@return number
function tf.best_bid(inst) end

---Best executable ask price in decimal quote units.
---@param inst? integer
---@return number
function tf.best_ask(inst) end

---@param inst? integer
---@return number
function tf.best_bid_qty(inst) end

---@param inst? integer
---@return number
function tf.best_ask_qty(inst) end

---@param inst? integer
---@return integer
function tf.best_bid_atoms(inst) end

---@param inst? integer
---@return integer
function tf.best_ask_atoms(inst) end

---@param inst? integer
---@return integer
function tf.best_bid_qty_atoms(inst) end

---@param inst? integer
---@return integer
function tf.best_ask_qty_atoms(inst) end

---@return boolean
function tf.buys_allowed() end

---@return boolean
function tf.sells_allowed() end

---Unreserved wallet balance of `asset` (e.g. `'USDT'`, `'BTC'`) in decimal units.
---@param asset string
---@return number
function tf.available(asset) end

---@param asset string
---@return integer
function tf.available_atoms(asset) end

---Total cost basis of held `asset` in the account's home currency.
---@param asset string
---@return number
function tf.cost_basis(asset) end

---@return integer
function tf.open_order_count() end

---@param index? integer
---@return integer
function tf.open_order_id(index) end

---@param index? integer
---@return integer
function tf.open_order_side(index) end

---@param index? integer
---@return integer
function tf.open_order_instrument(index) end

---@param index? integer
---@return number
function tf.open_order_price(index) end

---@param index? integer
---@return number
function tf.open_order_qty(index) end

---Queue a market BUY order capped by `qty` (base) and `max_spend` (quote).
---@param inst integer
---@param qty number
---@param max_spend number
---@param signal? integer
---@return integer order_id
function tf.buy_market(inst, qty, max_spend, signal) end

---Queue a market SELL order for `qty` base units.
---@param inst integer
---@param qty number
---@param signal? integer
---@return integer order_id
function tf.sell_market(inst, qty, signal) end

---Queue a limit BUY order.
---@param inst integer
---@param qty number
---@param price number
---@param post_only? boolean
---@param signal? integer
---@return integer order_id
function tf.buy_limit(inst, qty, price, post_only, signal) end

---Queue a limit SELL order.
---@param inst integer
---@param qty number
---@param price number
---@param post_only? boolean
---@param signal? integer
---@return integer order_id
function tf.sell_limit(inst, qty, price, post_only, signal) end

---@param inst integer
---@param side integer
---@param qty number
---@param max_spend number
---@param signal? integer
---@return integer order_id
function tf.place_market(inst, side, qty, max_spend, signal) end

---@param inst integer
---@param side integer
---@param qty_atoms integer
---@param max_spend_atoms integer
---@param signal? integer
---@return integer order_id
function tf.place_market_atoms(inst, side, qty_atoms, max_spend_atoms, signal) end

---@param inst integer
---@param side integer
---@param qty number
---@param price number
---@param post_only? boolean
---@param signal? integer
---@return integer order_id
function tf.place_limit(inst, side, qty, price, post_only, signal) end

---@param inst integer
---@param side integer
---@param qty_atoms integer
---@param price_atoms integer
---@param post_only? boolean
---@param signal? integer
---@return integer order_id
function tf.place_limit_atoms(inst, side, qty_atoms, price_atoms, post_only, signal) end

---@param order_id integer
---@return boolean
function tf.cancel(order_id) end

---@param text string
---@return integer
function tf.notice(text) end

---@param text string
---@return integer
function tf.set_status(text) end

---@param text? string
function tf.fail(text) end
