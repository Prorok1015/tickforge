import tf

buy_below = 0.0
sell_above = 0.0
quantity = 0.0
buy_budget = 0.0
stop_loss_ppm = 0
base_asset = "BTC"
quote_asset = "USDT"


def init():
    global buy_below, sell_above, quantity, buy_budget, stop_loss_ppm, base_asset, quote_asset
    buy_below = tf.param_f64("buy_below")
    sell_above = tf.param_f64("sell_above")
    quantity = tf.param_f64("quantity")
    buy_budget = tf.param_f64("buy_budget")
    stop_loss_ppm = tf.param_ppm("stop_loss", 0)
    base_asset = tf.param_str("base_asset", "BTC")
    quote_asset = tf.param_str("quote_asset", "USDT")

    if buy_below <= 0.0 or sell_above <= buy_below or quantity <= 0.0 or buy_budget <= 0.0:
        tf.fail("invalid thresholds: require 0 < buy_below < sell_above, quantity > 0, buy_budget > 0")

    tf.set_status(f"waiting: buy <= {buy_below:.2f}, sell >= {sell_above:.2f}")


def on_market(inst):
    if not tf.book_available(inst) or tf.open_order_count() > 0:
        return

    held = tf.available(base_asset)
    ask = tf.best_ask(inst)
    bid = tf.best_bid(inst)

    if held == 0.0 and tf.buys_allowed() and ask > 0.0 and ask <= buy_below:
        cash = tf.available(quote_asset)
        spend = min(buy_budget, cash)
        if spend > 0.0:
            tf.buy_market(inst, quantity, spend)
            tf.set_status(f"holding target: bought near {ask:.2f}")
    elif held > 0.0 and tf.sells_allowed():
        cost = tf.cost_basis(base_asset)
        val = held * bid
        if stop_loss_ppm > 0 and cost > 0.0 and val <= cost * (1.0 - stop_loss_ppm / 1_000_000.0):
            sell_qty = min(quantity, held)
            tf.sell_market(inst, sell_qty, tf.SIGNAL_STOP_LOSS)
            tf.notice("python stop-loss triggered")
            tf.set_status(f"stopped out near {bid:.2f}")
        elif bid >= sell_above:
            sell_qty = min(quantity, held)
            fee_rate = tf.fee_ppm() / 1_000_000.0
            net_proceeds = sell_qty * bid * (1.0 - fee_rate)
            proportional_cost = cost * (sell_qty / held)
            if net_proceeds >= proportional_cost:
                tf.sell_market(inst, sell_qty, tf.SIGNAL_TAKE_PROFIT)
                tf.set_status(f"waiting: buy <= {buy_below:.2f}, sell >= {sell_above:.2f}")
