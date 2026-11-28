#include "include/tickforge_wasm_api.h"

namespace {
double g_buy_below = 0.0;
double g_sell_above = 0.0;
double g_qty = 0.0;
double g_budget = 0.0;

constexpr int32_t str_len(const char* s)
{
    int32_t n = 0;
    while (s[n] != '\0') ++n;
    return n;
}
} // namespace

extern "C" int32_t tf_init(void)
{
    if (tf_param_raw("buy_below", 9, nullptr, 0) < 0 ||
        tf_param_raw("sell_above", 10, nullptr, 0) < 0 ||
        tf_param_raw("quantity", 8, nullptr, 0) < 0 ||
        tf_param_raw("buy_budget", 10, nullptr, 0) < 0) {
        const char* msg = "missing required threshold parameter";
        tf_fail(msg, str_len(msg));
        return -1;
    }
    g_buy_below = tf_param_f64("buy_below", 9, 0.0);
    g_sell_above = tf_param_f64("sell_above", 10, 0.0);
    g_qty = tf_param_f64("quantity", 8, 0.0);
    g_budget = tf_param_f64("buy_budget", 10, 0.0);
    const char* st = "cpp wasm ready";
    tf_set_status(st, str_len(st));
    return 0;
}

extern "C" int32_t tf_on_market(int32_t inst)
{
    if (!tf_book_available(inst) || tf_open_order_count() > 0) return 0;
    const double held = tf_asset_available_f64("BTC", 3);
    const double ask = tf_best_ask_f64(inst);
    const double bid = tf_best_bid_f64(inst);

    if (held == 0.0 && tf_buys_allowed() && ask > 0.0 && ask <= g_buy_below) {
        const double cash = tf_asset_available_f64("USDT", 4);
        const double spend = cash < g_budget ? cash : g_budget;
        if (spend > 0.0) tf_place_market_f64(inst, TF_SIDE_BUY, g_qty, spend, TF_SIGNAL_BUY);
    } else if (held > 0.0 && tf_sells_allowed() && bid >= g_sell_above) {
        const double sell_qty = held < g_qty ? held : g_qty;
        if (sell_qty > 0.0) tf_place_market_f64(inst, TF_SIDE_SELL, sell_qty, 0.0, TF_SIGNAL_TAKE_PROFIT);
    }
    return 0;
}
