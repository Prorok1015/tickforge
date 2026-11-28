mod tickforge;

use std::cell::RefCell;

struct StrategyState {
    buy_below: f64,
    sell_above: f64,
    quantity: f64,
    buy_budget: f64,
    stop_loss_ppm: i64,
    base_asset: String,
    quote_asset: String,
}

thread_local! {
    static STATE: RefCell<Option<StrategyState>> = const { RefCell::new(None) };
}

#[no_mangle]
pub extern "C" fn tf_init() -> i32 {
    let buy_below = match tickforge::param_f64("buy_below") {
        Ok(v) => v,
        Err(e) => {
            tickforge::fail(&e);
            return -1;
        }
    };
    let sell_above = match tickforge::param_f64("sell_above") {
        Ok(v) => v,
        Err(e) => {
            tickforge::fail(&e);
            return -1;
        }
    };
    let quantity = match tickforge::param_f64("quantity") {
        Ok(v) => v,
        Err(e) => {
            tickforge::fail(&e);
            return -1;
        }
    };
    let buy_budget = match tickforge::param_f64("buy_budget") {
        Ok(v) => v,
        Err(e) => {
            tickforge::fail(&e);
            return -1;
        }
    };
    let stop_loss_ppm = tickforge::param_ppm("stop_loss", 0);
    let base_asset = tickforge::param_str("base_asset").unwrap_or_else(|| "BTC".to_string());
    let quote_asset = tickforge::param_str("quote_asset").unwrap_or_else(|| "USDT".to_string());

    if buy_below <= 0.0 || sell_above <= buy_below || quantity <= 0.0 || buy_budget <= 0.0 {
        tickforge::fail("invalid threshold parameters: require 0 < buy_below < sell_above, quantity > 0, buy_budget > 0");
        return -1;
    }

    tickforge::set_status(&format!("waiting: buy <= {buy_below:.2}, sell >= {sell_above:.2}"));
    STATE.with(|s| {
        *s.borrow_mut() = Some(StrategyState {
            buy_below,
            sell_above,
            quantity,
            buy_budget,
            stop_loss_ppm,
            base_asset,
            quote_asset,
        });
    });
    0
}

#[no_mangle]
pub extern "C" fn tf_on_market(inst: i32) -> i32 {
    STATE.with(|cell| {
        let borrow = cell.borrow();
        let Some(st) = borrow.as_ref() else {
            return -1;
        };
        unsafe {
            if tickforge::tf_book_available(inst) == 0 || tickforge::tf_open_order_count() > 0 {
                return 0;
            }
            let held = tickforge::asset_available(&st.base_asset);
            let ask = tickforge::tf_best_ask_f64(inst);
            let bid = tickforge::tf_best_bid_f64(inst);

            if held == 0.0 && tickforge::tf_buys_allowed() != 0 && ask > 0.0 && ask <= st.buy_below {
                let cash = tickforge::asset_available(&st.quote_asset);
                let spend = st.buy_budget.min(cash);
                if spend > 0.0 {
                    tickforge::tf_place_market_f64(inst, tickforge::SIDE_BUY, st.quantity, spend, tickforge::SIGNAL_BUY);
                    tickforge::set_status(&format!("holding target: bought near {ask:.2}"));
                }
            } else if held > 0.0 && tickforge::tf_sells_allowed() != 0 {
                let cost = tickforge::asset_cost_basis(&st.base_asset);
                let val = held * bid;
                let stop_hit = st.stop_loss_ppm > 0
                    && cost > 0.0
                    && val <= cost * (1.0 - (st.stop_loss_ppm as f64) / 1_000_000.0);
                if stop_hit {
                    let qty = st.quantity.min(held);
                    tickforge::tf_place_market_f64(inst, tickforge::SIDE_SELL, qty, 0.0, tickforge::SIGNAL_STOP_LOSS);
                    tickforge::notice("wasm stop-loss triggered");
                } else if bid >= st.sell_above {
                    let fee_rate = (tickforge::tf_fee_ppm() as f64) / 1_000_000.0;
                    let net_proceeds = st.quantity.min(held) * bid * (1.0 - fee_rate);
                    let proportional_cost = cost * (st.quantity.min(held) / held);
                    if net_proceeds >= proportional_cost {
                        let qty = st.quantity.min(held);
                        tickforge::tf_place_market_f64(inst, tickforge::SIDE_SELL, qty, 0.0, tickforge::SIGNAL_TAKE_PROFIT);
                        tickforge::set_status(&format!("waiting: buy <= {:.2}, sell >= {:.2}", st.buy_below, st.sell_above));
                    }
                }
            }
        }
        0
    })
}
