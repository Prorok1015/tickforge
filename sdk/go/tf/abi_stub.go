//go:build !wasm

package tf

import "unsafe"

// Pure-Go no-op stubs so host IDEs (gopls) provide error-free autocomplete
// without requiring GOOS=wasip1 GOARCH=wasm to be set globally.

func hostInstrumentCount() int32                                         { return 0 }
func hostTargetInstrument() int32                                        { return 0 }
func hostFindInstrument(unsafe.Pointer, int32) int32                     { return -1 }
func hostInstrumentPriceScale(int32) int64                               { return 0 }
func hostInstrumentQtyScale(int32) int64                                 { return 0 }
func hostInstrumentQuoteScale(int32) int64                               { return 0 }
func hostInstrumentPriceTickAtoms(int32) int64                           { return 0 }
func hostInstrumentQtyStepAtoms(int32) int64                             { return 0 }
func hostFeePpm() int64                                                  { return 0 }
func hostMakerFeePpm() int64                                             { return 0 }
func hostParamRaw(unsafe.Pointer, int32, unsafe.Pointer, int32) int32    { return -1 }
func hostParamI64(unsafe.Pointer, int32, int64) int64                    { return 0 }
func hostParamF64(unsafe.Pointer, int32, float64) float64                { return 0 }
func hostParamDurationNs(unsafe.Pointer, int32, int64) int64             { return 0 }
func hostParamPpm(unsafe.Pointer, int32, int64) int64                    { return 0 }
func hostNowNs() int64                                                   { return 0 }
func hostOrdinal() int64                                                 { return 0 }
func hostBookAvailable(int32) int32                                      { return 0 }
func hostBestBidAtoms(int32) int64                                       { return 0 }
func hostBestAskAtoms(int32) int64                                       { return 0 }
func hostBestBidQtyAtoms(int32) int64                                    { return 0 }
func hostBestAskQtyAtoms(int32) int64                                    { return 0 }
func hostBestBidF64(int32) float64                                       { return 0 }
func hostBestAskF64(int32) float64                                       { return 0 }
func hostBestBidQtyF64(int32) float64                                    { return 0 }
func hostBestAskQtyF64(int32) float64                                    { return 0 }
func hostBuysAllowed() int32                                             { return 0 }
func hostSellsAllowed() int32                                            { return 0 }
func hostAssetAvailableAtoms(unsafe.Pointer, int32) int64                { return 0 }
func hostAssetAvailableF64(unsafe.Pointer, int32) float64                { return 0 }
func hostAssetCostBasisF64(unsafe.Pointer, int32) float64                { return 0 }
func hostOpenOrderCount() int32                                          { return 0 }
func hostOpenOrderID(int32) int64                                        { return 0 }
func hostOpenOrderSide(int32) int32                                      { return -1 }
func hostOpenOrderInstrument(int32) int32                                { return -1 }
func hostOpenOrderPriceF64(int32) float64                                { return 0 }
func hostOpenOrderQtyF64(int32) float64                                  { return 0 }
func hostPlaceMarketAtoms(int32, int32, int64, int64, int32) int64       { return -1 }
func hostPlaceMarketF64(int32, int32, float64, float64, int32) int64     { return -1 }
func hostPlaceLimitAtoms(int32, int32, int64, int64, int32, int32) int64 { return -1 }
func hostPlaceLimitF64(int32, int32, float64, float64, int32, int32) int64 {
	return -1
}
func hostCancelOrder(int64) int32               { return 0 }
func hostNotice(unsafe.Pointer, int32) int32    { return 0 }
func hostSetStatus(unsafe.Pointer, int32) int32 { return 0 }
func hostFail(unsafe.Pointer, int32)            {}
