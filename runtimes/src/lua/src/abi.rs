#[link(wasm_import_module = "env")]
extern "C" {
    pub fn tf_instrument_count() -> i32;
    pub fn tf_target_instrument() -> i32;
    pub fn tf_find_instrument(sym_ptr: i32, sym_len: i32) -> i32;
    pub fn tf_instrument_price_scale(inst: i32) -> i64;
    pub fn tf_instrument_qty_scale(inst: i32) -> i64;
    pub fn tf_instrument_quote_scale(inst: i32) -> i64;
    pub fn tf_instrument_price_tick_atoms(inst: i32) -> i64;
    pub fn tf_instrument_qty_step_atoms(inst: i32) -> i64;
    pub fn tf_fee_ppm() -> i64;
    pub fn tf_maker_fee_ppm() -> i64;

    pub fn tf_param_raw(key_ptr: i32, key_len: i32, out_ptr: i32, out_cap: i32) -> i32;
    pub fn tf_param_i64(key_ptr: i32, key_len: i32, default_val: i64) -> i64;
    pub fn tf_param_f64(key_ptr: i32, key_len: i32, default_val: f64) -> f64;
    pub fn tf_param_duration_ns(key_ptr: i32, key_len: i32, default_ns: i64) -> i64;
    pub fn tf_param_ppm(key_ptr: i32, key_len: i32, default_ppm: i64) -> i64;
    pub fn tf_script_len() -> i32;
    pub fn tf_read_script(out_ptr: i32, out_cap: i32) -> i32;

    pub fn tf_now_ns() -> i64;
    pub fn tf_ordinal() -> i64;
    pub fn tf_book_available(inst: i32) -> i32;
    pub fn tf_best_bid_atoms(inst: i32) -> i64;
    pub fn tf_best_ask_atoms(inst: i32) -> i64;
    pub fn tf_best_bid_qty_atoms(inst: i32) -> i64;
    pub fn tf_best_ask_qty_atoms(inst: i32) -> i64;
    pub fn tf_best_bid_f64(inst: i32) -> f64;
    pub fn tf_best_ask_f64(inst: i32) -> f64;
    pub fn tf_best_bid_qty_f64(inst: i32) -> f64;
    pub fn tf_best_ask_qty_f64(inst: i32) -> f64;

    pub fn tf_buys_allowed() -> i32;
    pub fn tf_sells_allowed() -> i32;
    pub fn tf_asset_available_atoms(name_ptr: i32, name_len: i32) -> i64;
    pub fn tf_asset_available_f64(name_ptr: i32, name_len: i32) -> f64;
    pub fn tf_asset_cost_basis_f64(name_ptr: i32, name_len: i32) -> f64;
    pub fn tf_open_order_count() -> i32;
    pub fn tf_open_order_id(idx: i32) -> i64;
    pub fn tf_open_order_side(idx: i32) -> i32;
    pub fn tf_open_order_instrument(idx: i32) -> i32;
    pub fn tf_open_order_price_f64(idx: i32) -> f64;
    pub fn tf_open_order_qty_f64(idx: i32) -> f64;

    pub fn tf_place_market_atoms(
        inst: i32,
        side: i32,
        qty_atoms: i64,
        max_spend_atoms: i64,
        signal: i32,
    ) -> i64;
    pub fn tf_place_market_f64(
        inst: i32,
        side: i32,
        qty: f64,
        max_spend: f64,
        signal: i32,
    ) -> i64;
    pub fn tf_place_limit_atoms(
        inst: i32,
        side: i32,
        qty_atoms: i64,
        price_atoms: i64,
        post_only: i32,
        signal: i32,
    ) -> i64;
    pub fn tf_place_limit_f64(
        inst: i32,
        side: i32,
        qty: f64,
        price: f64,
        post_only: i32,
        signal: i32,
    ) -> i64;
    pub fn tf_cancel_order(order_id: i64) -> i32;
    pub fn tf_notice(ptr: i32, len: i32) -> i32;
    pub fn tf_set_status(ptr: i32, len: i32) -> i32;
    pub fn tf_fail(ptr: i32, len: i32);
}

pub fn fail(msg: &str) {
    let bytes = msg.as_bytes();
    unsafe { tf_fail(bytes.as_ptr() as i32, bytes.len() as i32) };
}
