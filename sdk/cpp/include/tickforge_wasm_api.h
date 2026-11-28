#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __wasm__
#define TF_IMPORT(name) __attribute__((import_module("env"), import_name(#name)))
#define TF_EXPORT(name) __attribute__((export_name(#name)))
#else
#define TF_IMPORT(name)
#define TF_EXPORT(name)
#endif

enum tf_side {
    TF_SIDE_BUY = 0,
    TF_SIDE_SELL = 1,
};

enum tf_signal {
    TF_SIGNAL_NONE = 0,
    TF_SIGNAL_BUY = 1,
    TF_SIGNAL_TAKE_PROFIT = 2,
    TF_SIGNAL_STOP_LOSS = 3,
    TF_SIGNAL_ARB_LEG = 4,
};

// Metadata & Parameters
TF_IMPORT(tf_instrument_count) int32_t tf_instrument_count(void);
TF_IMPORT(tf_target_instrument) int32_t tf_target_instrument(void);
TF_IMPORT(tf_find_instrument) int32_t tf_find_instrument(const char* sym_ptr, int32_t sym_len);
TF_IMPORT(tf_instrument_price_scale) int64_t tf_instrument_price_scale(int32_t inst);
TF_IMPORT(tf_instrument_qty_scale) int64_t tf_instrument_qty_scale(int32_t inst);
TF_IMPORT(tf_instrument_quote_scale) int64_t tf_instrument_quote_scale(int32_t inst);
TF_IMPORT(tf_instrument_price_tick_atoms) int64_t tf_instrument_price_tick_atoms(int32_t inst);
TF_IMPORT(tf_instrument_qty_step_atoms) int64_t tf_instrument_qty_step_atoms(int32_t inst);
TF_IMPORT(tf_fee_ppm) int64_t tf_fee_ppm(void);
TF_IMPORT(tf_maker_fee_ppm) int64_t tf_maker_fee_ppm(void);

TF_IMPORT(tf_param_raw) int32_t tf_param_raw(const char* key_ptr, int32_t key_len, char* out_ptr, int32_t out_cap);
TF_IMPORT(tf_param_i64) int64_t tf_param_i64(const char* key_ptr, int32_t key_len, int64_t default_val);
TF_IMPORT(tf_param_f64) double tf_param_f64(const char* key_ptr, int32_t key_len, double default_val);
TF_IMPORT(tf_param_duration_ns) int64_t tf_param_duration_ns(const char* key_ptr, int32_t key_len, int64_t default_ns);
TF_IMPORT(tf_param_ppm) int64_t tf_param_ppm(const char* key_ptr, int32_t key_len, int64_t default_ppm);

// Market State
TF_IMPORT(tf_now_ns) int64_t tf_now_ns(void);
TF_IMPORT(tf_ordinal) int64_t tf_ordinal(void);
TF_IMPORT(tf_book_available) int32_t tf_book_available(int32_t inst);
TF_IMPORT(tf_best_bid_atoms) int64_t tf_best_bid_atoms(int32_t inst);
TF_IMPORT(tf_best_ask_atoms) int64_t tf_best_ask_atoms(int32_t inst);
TF_IMPORT(tf_best_bid_qty_atoms) int64_t tf_best_bid_qty_atoms(int32_t inst);
TF_IMPORT(tf_best_ask_qty_atoms) int64_t tf_best_ask_qty_atoms(int32_t inst);
TF_IMPORT(tf_best_bid_f64) double tf_best_bid_f64(int32_t inst);
TF_IMPORT(tf_best_ask_f64) double tf_best_ask_f64(int32_t inst);
TF_IMPORT(tf_best_bid_qty_f64) double tf_best_bid_qty_f64(int32_t inst);
TF_IMPORT(tf_best_ask_qty_f64) double tf_best_ask_qty_f64(int32_t inst);

// Wallet, Risk & Open Orders
TF_IMPORT(tf_buys_allowed) int32_t tf_buys_allowed(void);
TF_IMPORT(tf_sells_allowed) int32_t tf_sells_allowed(void);
TF_IMPORT(tf_asset_available_atoms) int64_t tf_asset_available_atoms(const char* name_ptr, int32_t name_len);
TF_IMPORT(tf_asset_available_f64) double tf_asset_available_f64(const char* name_ptr, int32_t name_len);
TF_IMPORT(tf_asset_cost_basis_f64) double tf_asset_cost_basis_f64(const char* name_ptr, int32_t name_len);
TF_IMPORT(tf_open_order_count) int32_t tf_open_order_count(void);
TF_IMPORT(tf_open_order_id) int64_t tf_open_order_id(int32_t idx);
TF_IMPORT(tf_open_order_side) int32_t tf_open_order_side(int32_t idx);
TF_IMPORT(tf_open_order_instrument) int32_t tf_open_order_instrument(int32_t idx);
TF_IMPORT(tf_open_order_price_f64) double tf_open_order_price_f64(int32_t idx);
TF_IMPORT(tf_open_order_qty_f64) double tf_open_order_qty_f64(int32_t idx);

// Actions & UI Status
TF_IMPORT(tf_place_market_atoms) int64_t tf_place_market_atoms(int32_t inst, int32_t side, int64_t qty_atoms,
                                                               int64_t max_spend_atoms, int32_t signal);
TF_IMPORT(tf_place_market_f64) int64_t tf_place_market_f64(int32_t inst, int32_t side, double qty,
                                                           double max_spend, int32_t signal);
TF_IMPORT(tf_place_limit_atoms) int64_t tf_place_limit_atoms(int32_t inst, int32_t side, int64_t qty_atoms,
                                                             int64_t price_atoms, int32_t post_only, int32_t signal);
TF_IMPORT(tf_place_limit_f64) int64_t tf_place_limit_f64(int32_t inst, int32_t side, double qty, double price,
                                                         int32_t post_only, int32_t signal);
TF_IMPORT(tf_cancel_order) int32_t tf_cancel_order(int64_t order_id);
TF_IMPORT(tf_notice) int32_t tf_notice(const char* ptr, int32_t len);
TF_IMPORT(tf_set_status) int32_t tf_set_status(const char* ptr, int32_t len);
TF_IMPORT(tf_fail) void tf_fail(const char* ptr, int32_t len);

// Required guest exports
TF_EXPORT(tf_init) int32_t tf_init(void);
TF_EXPORT(tf_on_market) int32_t tf_on_market(int32_t event_instrument);

#ifdef __cplusplus
}
#endif
