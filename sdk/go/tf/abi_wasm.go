//go:build wasm

package tf

import "unsafe"

//go:wasmimport env tf_instrument_count
func hostInstrumentCount() int32

//go:wasmimport env tf_target_instrument
func hostTargetInstrument() int32

//go:wasmimport env tf_find_instrument
func hostFindInstrument(symPtr unsafe.Pointer, symLen int32) int32

//go:wasmimport env tf_instrument_price_scale
func hostInstrumentPriceScale(inst int32) int64

//go:wasmimport env tf_instrument_qty_scale
func hostInstrumentQtyScale(inst int32) int64

//go:wasmimport env tf_instrument_quote_scale
func hostInstrumentQuoteScale(inst int32) int64

//go:wasmimport env tf_instrument_price_tick_atoms
func hostInstrumentPriceTickAtoms(inst int32) int64

//go:wasmimport env tf_instrument_qty_step_atoms
func hostInstrumentQtyStepAtoms(inst int32) int64

//go:wasmimport env tf_fee_ppm
func hostFeePpm() int64

//go:wasmimport env tf_maker_fee_ppm
func hostMakerFeePpm() int64

//go:wasmimport env tf_param_raw
func hostParamRaw(keyPtr unsafe.Pointer, keyLen int32, outPtr unsafe.Pointer, outCap int32) int32

//go:wasmimport env tf_param_i64
func hostParamI64(keyPtr unsafe.Pointer, keyLen int32, defaultVal int64) int64

//go:wasmimport env tf_param_f64
func hostParamF64(keyPtr unsafe.Pointer, keyLen int32, defaultVal float64) float64

//go:wasmimport env tf_param_duration_ns
func hostParamDurationNs(keyPtr unsafe.Pointer, keyLen int32, defaultNs int64) int64

//go:wasmimport env tf_param_ppm
func hostParamPpm(keyPtr unsafe.Pointer, keyLen int32, defaultPpm int64) int64

//go:wasmimport env tf_now_ns
func hostNowNs() int64

//go:wasmimport env tf_ordinal
func hostOrdinal() int64

//go:wasmimport env tf_book_available
func hostBookAvailable(inst int32) int32

//go:wasmimport env tf_best_bid_atoms
func hostBestBidAtoms(inst int32) int64

//go:wasmimport env tf_best_ask_atoms
func hostBestAskAtoms(inst int32) int64

//go:wasmimport env tf_best_bid_qty_atoms
func hostBestBidQtyAtoms(inst int32) int64

//go:wasmimport env tf_best_ask_qty_atoms
func hostBestAskQtyAtoms(inst int32) int64

//go:wasmimport env tf_best_bid_f64
func hostBestBidF64(inst int32) float64

//go:wasmimport env tf_best_ask_f64
func hostBestAskF64(inst int32) float64

//go:wasmimport env tf_best_bid_qty_f64
func hostBestBidQtyF64(inst int32) float64

//go:wasmimport env tf_best_ask_qty_f64
func hostBestAskQtyF64(inst int32) float64

//go:wasmimport env tf_buys_allowed
func hostBuysAllowed() int32

//go:wasmimport env tf_sells_allowed
func hostSellsAllowed() int32

//go:wasmimport env tf_asset_available_atoms
func hostAssetAvailableAtoms(namePtr unsafe.Pointer, nameLen int32) int64

//go:wasmimport env tf_asset_available_f64
func hostAssetAvailableF64(namePtr unsafe.Pointer, nameLen int32) float64

//go:wasmimport env tf_asset_cost_basis_f64
func hostAssetCostBasisF64(namePtr unsafe.Pointer, nameLen int32) float64

//go:wasmimport env tf_open_order_count
func hostOpenOrderCount() int32

//go:wasmimport env tf_open_order_id
func hostOpenOrderID(idx int32) int64

//go:wasmimport env tf_open_order_side
func hostOpenOrderSide(idx int32) int32

//go:wasmimport env tf_open_order_instrument
func hostOpenOrderInstrument(idx int32) int32

//go:wasmimport env tf_open_order_price_f64
func hostOpenOrderPriceF64(idx int32) float64

//go:wasmimport env tf_open_order_qty_f64
func hostOpenOrderQtyF64(idx int32) float64

//go:wasmimport env tf_place_market_atoms
func hostPlaceMarketAtoms(inst, side int32, qtyAtoms, maxSpendAtoms int64, signal int32) int64

//go:wasmimport env tf_place_market_f64
func hostPlaceMarketF64(inst, side int32, qty, maxSpend float64, signal int32) int64

//go:wasmimport env tf_place_limit_atoms
func hostPlaceLimitAtoms(inst, side int32, qtyAtoms, priceAtoms int64, postOnly, signal int32) int64

//go:wasmimport env tf_place_limit_f64
func hostPlaceLimitF64(inst, side int32, qty, price float64, postOnly, signal int32) int64

//go:wasmimport env tf_cancel_order
func hostCancelOrder(orderID int64) int32

//go:wasmimport env tf_notice
func hostNotice(ptr unsafe.Pointer, length int32) int32

//go:wasmimport env tf_set_status
func hostSetStatus(ptr unsafe.Pointer, length int32) int32

//go:wasmimport env tf_fail
func hostFail(ptr unsafe.Pointer, length int32)
