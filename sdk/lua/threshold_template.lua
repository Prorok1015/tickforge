-- Starter Lua threshold strategy template for TickForge (`runtimes/lua.wasm`).
-- No external Lua installation or compiler is needed.

local buy_below = 0.0
local sell_above = 0.0
local qty = 0.0
local budget = 0.0
local base_asset = "BTC"
local quote_asset = "USDT"

function init()
    buy_below = tf.param_f64("buy_below")
    sell_above = tf.param_f64("sell_above")
    qty = tf.param_f64("quantity")
    budget = tf.param_f64("buy_budget")
    base_asset = tf.param_str("base_asset", "BTC")
    quote_asset = tf.param_str("quote_asset", "USDT")

    if buy_below <= 0.0 or sell_above <= buy_below or qty <= 0.0 or budget <= 0.0 then
        tf.fail("invalid thresholds: require 0 < buy_below < sell_above, quantity > 0, buy_budget > 0")
    end
    tf.set_status("lua threshold ready")
end

function on_market(inst)
    if not tf.book_available(inst) or tf.open_order_count() > 0 then
        return
    end

    local held = tf.available(base_asset)
    local ask = tf.best_ask(inst)
    local bid = tf.best_bid(inst)

    if held == 0.0 and tf.buys_allowed() and ask > 0.0 and ask <= buy_below then
        local spend = math.min(budget, tf.available(quote_asset))
        if spend > 0.0 then
            tf.buy_market(inst, qty, spend, tf.SIGNAL_BUY)
        end
    elseif held > 0.0 and tf.sells_allowed() and bid >= sell_above then
        local sell_qty = math.min(qty, held)
        if sell_qty > 0.0 then
            tf.sell_market(inst, sell_qty, tf.SIGNAL_TAKE_PROFIT)
        end
    end
end
