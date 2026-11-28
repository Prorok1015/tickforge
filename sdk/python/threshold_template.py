import tf

buy_below = 0.0
sell_above = 0.0
qty = 0.0
budget = 0.0
base_asset = "BTC"
quote_asset = "USDT"


def init():
    global buy_below, sell_above, qty, budget, base_asset, quote_asset
    buy_below = tf.param_f64("buy_below")
    sell_above = tf.param_f64("sell_above")
    qty = tf.param_f64("quantity")
    budget = tf.param_f64("buy_budget")
    base_asset = tf.param_str("base_asset", "BTC")
    quote_asset = tf.param_str("quote_asset", "USDT")
    tf.set_status(f"ready: buy <= {buy_below:.2f}, sell >= {sell_above:.2f}")


def on_market(inst):
    if not tf.book_available(inst) or tf.open_order_count() > 0:
        return

    held = tf.available(base_asset)
    ask = tf.best_ask(inst)
    bid = tf.best_bid(inst)

    if held == 0.0 and tf.buys_allowed() and ask > 0.0 and ask <= buy_below:
        cash = tf.available(quote_asset)
        spend = min(budget, cash)
        if spend > 0.0:
            tf.buy_market(inst, qty, spend)
            tf.set_status(f"bought near {ask:.2f}")
    elif held > 0.0 and tf.sells_allowed() and bid >= sell_above:
        sell_qty = min(qty, held)
        if sell_qty > 0.0:
            tf.sell_market(inst, sell_qty)
            tf.set_status(f"sold near {bid:.2f}")
