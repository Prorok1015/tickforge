-- Zero-toolchain Lua threshold strategy example (`examples/lua_dip_buyer.lua`),
-- executed inside the embedded WebAssembly Lua runtime (`runtimes/lua.wasm`).

local buy_below = 0.0
local sell_above = 0.0
local qty = 0.0
local budget = 0.0
local stop_loss_ppm = 0

function init()
    buy_below = tf.param_f64("buy_below")
    sell_above = tf.param_f64("sell_above")
    qty = tf.param_f64("quantity")
    budget = tf.param_f64("buy_budget")
    stop_loss_ppm = tf.param_ppm("stop_loss", 0)

    if buy_below <= 0.0 or sell_above <= buy_below or qty <= 0.0 or budget <= 0.0 or stop_loss_ppm < 0 then
        tf.fail("invalid thresholds: require 0 < buy_below < sell_above, quantity > 0, buy_budget > 0")
    end
    tf.set_status("lua dip buyer ready")
end

function on_market(inst)
    if not tf.book_available(inst) or tf.open_order_count() > 0 then
        return
    end

    local held = tf.available("BTC")
    local ask = tf.best_ask(inst)
    local bid = tf.best_bid(inst)

    if held == 0.0 and tf.buys_allowed() and ask > 0.0 and ask <= buy_below then
        local spend = math.min(budget, tf.available("USDT"))
        if spend > 0.0 then
            tf.notice("BUY ask threshold reached")
            tf.buy_market(inst, qty, spend, tf.SIGNAL_BUY)
        end
    elseif held > 0.0 and tf.sells_allowed() and bid > 0.0 then
        if stop_loss_ppm > 0 then
            local cost = tf.cost_basis("BTC")
            local mark_val = held * bid
            if cost > 0.0 and mark_val * 1000000.0 <= cost * (1000000.0 - stop_loss_ppm) then
                tf.notice("STOP_LOSS bid below cost floor")
                tf.sell_market(inst, held, tf.SIGNAL_STOP_LOSS)
                return
            end
        end
        if bid >= sell_above then
            tf.notice("SELL bid threshold reached")
            tf.sell_market(inst, math.min(qty, held), tf.SIGNAL_TAKE_PROFIT)
        end
    end
end
