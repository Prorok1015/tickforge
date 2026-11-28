// Package tf provides the deterministic TickForge strategy Host ABI for both
// compiled Go WebAssembly modules (GOOS=wasip1 GOARCH=wasm) and zero-toolchain
// .go scripts executed inside runtimes/go.wasm.
package tf

import "unsafe"

// Order sides.
const (
	Buy  = 0
	Sell = 1
)

// Strategy decision signals.
const (
	SignalNone       = 0
	SignalBuy        = 1
	SignalTakeProfit = 2
	SignalStopLoss   = 3
	SignalArbLeg     = 4
)

func strPtr(s string) (unsafe.Pointer, int32) {
	if len(s) == 0 {
		return nil, 0
	}
	return unsafe.Pointer(unsafe.StringData(s)), int32(len(s))
}

func boolI32(b bool) int32 {
	if b {
		return 1
	}
	return 0
}

// --- Session Metadata & Fees ---

// InstrumentCount returns the number of instruments in the current session (1..N).
func InstrumentCount() int32 { return hostInstrumentCount() }

// TargetInstrument returns the pinned target instrument index (0..N-1), or 0 in single-pair sessions.
func TargetInstrument() int32 { return hostTargetInstrument() }

// FindInstrument returns the instrument index (0..N-1) for symbol (e.g. "BTCUSDT"), or -1 if absent.
func FindInstrument(symbol string) int32 {
	p, n := strPtr(symbol)
	return hostFindInstrument(p, n)
}

// InstrumentPriceScale returns price atoms per 1.0 quote unit (10^price_decimals).
func InstrumentPriceScale(inst int32) int64 { return hostInstrumentPriceScale(inst) }

// InstrumentQtyScale returns quantity atoms per 1.0 base unit (10^quantity_decimals).
func InstrumentQtyScale(inst int32) int64 { return hostInstrumentQtyScale(inst) }

// InstrumentQuoteScale returns quote atoms per 1.0 quote unit (10^quote_decimals).
func InstrumentQuoteScale(inst int32) int64 { return hostInstrumentQuoteScale(inst) }

// InstrumentPriceTickAtoms returns the minimum price tick size in price atoms.
func InstrumentPriceTickAtoms(inst int32) int64 { return hostInstrumentPriceTickAtoms(inst) }

// InstrumentQtyStepAtoms returns the effective minimum quantity step size in quantity atoms.
func InstrumentQtyStepAtoms(inst int32) int64 { return hostInstrumentQtyStepAtoms(inst) }

// FeePpm returns the configured taker fee in parts per million (1000 ppm = 0.10%).
func FeePpm() int64 { return hostFeePpm() }

// MakerFeePpm returns the configured maker fee in parts per million (200 ppm = 0.02%).
func MakerFeePpm() int64 { return hostMakerFeePpm() }

// --- Strategy Config Parameters (read during tf_init) ---

// Param reads a string parameter from [strategy] / [[strategies]].
// If omitted and no default is provided, the strategy fails immediately.
func Param(key string, defaultVal ...string) string {
	return ParamStr(key, defaultVal...)
}

// ParamStr reads a string parameter from [strategy] / [[strategies]].
// If omitted and no default is provided, the strategy fails immediately.
func ParamStr(key string, defaultVal ...string) string {
	kp, kn := strPtr(key)
	rawLen := hostParamRaw(kp, kn, nil, 0)
	if rawLen < 0 {
		if len(defaultVal) > 0 {
			return defaultVal[0]
		}
		Fail("missing required parameter '" + key + "'")
		return ""
	}
	if rawLen == 0 {
		return ""
	}
	buf := make([]byte, rawLen)
	hostParamRaw(kp, kn, unsafe.Pointer(&buf[0]), rawLen)
	return string(buf)
}

// ParamInt reads an integer parameter from [strategy] / [[strategies]].
func ParamInt(key string, defaultVal ...int) int {
	if len(defaultVal) > 0 {
		return int(ParamI64(key, int64(defaultVal[0])))
	}
	return int(ParamI64(key))
}

// ParamI64 reads a 64-bit integer parameter from [strategy] / [[strategies]].
func ParamI64(key string, defaultVal ...int64) int64 {
	kp, kn := strPtr(key)
	if hostParamRaw(kp, kn, nil, 0) < 0 {
		if len(defaultVal) > 0 {
			return defaultVal[0]
		}
		Fail("missing required parameter '" + key + "'")
		return 0
	}
	return hostParamI64(kp, kn, 0)
}

// ParamFloat reads a decimal parameter from [strategy] / [[strategies]] as float64.
func ParamFloat(key string, defaultVal ...float64) float64 {
	return ParamF64(key, defaultVal...)
}

// ParamF64 reads a decimal parameter from [strategy] / [[strategies]] as float64.
func ParamF64(key string, defaultVal ...float64) float64 {
	kp, kn := strPtr(key)
	if hostParamRaw(kp, kn, nil, 0) < 0 {
		if len(defaultVal) > 0 {
			return defaultVal[0]
		}
		Fail("missing required parameter '" + key + "'")
		return 0.0
	}
	return hostParamF64(kp, kn, 0.0)
}

// ParamDurationNs reads a duration parameter ("500ms", "10s", "5min") as nanoseconds.
func ParamDurationNs(key string, defaultVal ...int64) int64 {
	kp, kn := strPtr(key)
	if hostParamRaw(kp, kn, nil, 0) < 0 {
		if len(defaultVal) > 0 {
			return defaultVal[0]
		}
		Fail("missing required parameter '" + key + "'")
		return 0
	}
	return hostParamDurationNs(kp, kn, 0)
}

// ParamPpm reads a percentage parameter ("0.15%" -> 1500 ppm) as parts per million.
func ParamPpm(key string, defaultVal ...int64) int64 {
	kp, kn := strPtr(key)
	if hostParamRaw(kp, kn, nil, 0) < 0 {
		if len(defaultVal) > 0 {
			return defaultVal[0]
		}
		Fail("missing required parameter '" + key + "'")
		return 0
	}
	return hostParamPpm(kp, kn, 0)
}

// --- Market State ---

// NowNs returns monotonic elapsed session time in nanoseconds (deterministic across replays).
func NowNs() int64 { return hostNowNs() }

// Ordinal returns the 1-based ordinal number of the current market event.
func Ordinal() int64 { return hostOrdinal() }

// BookAvailable returns true when the order book for inst is synchronized and not stale.
func BookAvailable(inst int32) bool { return hostBookAvailable(inst) != 0 }

// BestBid returns the best executable bid price in decimal quote units (0.0 if unavailable).
func BestBid(inst int32) float64 { return hostBestBidF64(inst) }

// BestAsk returns the best executable ask price in decimal quote units (0.0 if unavailable).
func BestAsk(inst int32) float64 { return hostBestAskF64(inst) }

// BestBidQty returns the available quantity at the best bid in decimal base units.
func BestBidQty(inst int32) float64 { return hostBestBidQtyF64(inst) }

// BestAskQty returns the available quantity at the best ask in decimal base units.
func BestAskQty(inst int32) float64 { return hostBestAskQtyF64(inst) }

// BestBidAtoms returns the best executable bid price in exact integer price atoms.
func BestBidAtoms(inst int32) int64 { return hostBestBidAtoms(inst) }

// BestAskAtoms returns the best executable ask price in exact integer price atoms.
func BestAskAtoms(inst int32) int64 { return hostBestAskAtoms(inst) }

// BestBidQtyAtoms returns the available quantity at the best bid in exact integer quantity atoms.
func BestBidQtyAtoms(inst int32) int64 { return hostBestBidQtyAtoms(inst) }

// BestAskQtyAtoms returns the available quantity at the best ask in exact integer quantity atoms.
func BestAskQtyAtoms(inst int32) int64 { return hostBestAskQtyAtoms(inst) }

// --- Wallet, Risk & Open Orders ---

// BuysAllowed returns true when risk guards allow opening/increasing positions.
func BuysAllowed() bool { return hostBuysAllowed() != 0 }

// SellsAllowed returns true when risk guards allow selling/closing positions.
func SellsAllowed() bool { return hostSellsAllowed() != 0 }

// Available returns the unreserved wallet balance of asset (e.g. "USDT", "BTC") in decimal units.
func Available(asset string) float64 {
	p, n := strPtr(asset)
	return hostAssetAvailableF64(p, n)
}

// AvailableAtoms returns the unreserved wallet balance of asset in exact integer atoms.
func AvailableAtoms(asset string) int64 {
	p, n := strPtr(asset)
	return hostAssetAvailableAtoms(p, n)
}

// CostBasis returns the total cost basis of held asset in the account's home currency.
func CostBasis(asset string) float64 {
	p, n := strPtr(asset)
	return hostAssetCostBasisF64(p, n)
}

// OpenOrderCount returns the number of currently active (in-flight or resting) orders.
func OpenOrderCount() int32 { return hostOpenOrderCount() }

// OpenOrderID returns the order ID of the open order at index.
func OpenOrderID(index int32) int64 { return hostOpenOrderID(index) }

// OpenOrderSide returns the side (Buy or Sell) of the open order at index.
func OpenOrderSide(index int32) int32 { return hostOpenOrderSide(index) }

// OpenOrderInstrument returns the instrument index of the open order at index.
func OpenOrderInstrument(index int32) int32 { return hostOpenOrderInstrument(index) }

// OpenOrderPrice returns the limit price of the open order at index in decimal quote units.
func OpenOrderPrice(index int32) float64 { return hostOpenOrderPriceF64(index) }

// OpenOrderQty returns the remaining unfilled quantity of the open order at index in decimal base units.
func OpenOrderQty(index int32) float64 { return hostOpenOrderQtyF64(index) }

// --- Order Submission & Diagnostics ---

// BuyMarket queues a market BUY order capped by qty (base) and maxSpend (quote).
func BuyMarket(inst int32, qty, maxSpend float64, signal ...int32) int64 {
	sig := int32(SignalBuy)
	if len(signal) > 0 {
		sig = signal[0]
	}
	return hostPlaceMarketF64(inst, Buy, qty, maxSpend, sig)
}

// SellMarket queues a market SELL order for qty base units.
func SellMarket(inst int32, qty float64, signal ...int32) int64 {
	sig := int32(SignalTakeProfit)
	if len(signal) > 0 {
		sig = signal[0]
	}
	return hostPlaceMarketF64(inst, Sell, qty, 0.0, sig)
}

// BuyLimit queues a limit BUY order (aligned down to tick/step).
func BuyLimit(inst int32, qty, price float64, postOnly bool, signal ...int32) int64 {
	sig := int32(SignalBuy)
	if len(signal) > 0 {
		sig = signal[0]
	}
	return hostPlaceLimitF64(inst, Buy, qty, price, boolI32(postOnly), sig)
}

// SellLimit queues a limit SELL order (aligned up to tick, down to step).
func SellLimit(inst int32, qty, price float64, postOnly bool, signal ...int32) int64 {
	sig := int32(SignalTakeProfit)
	if len(signal) > 0 {
		sig = signal[0]
	}
	return hostPlaceLimitF64(inst, Sell, qty, price, boolI32(postOnly), sig)
}

// PlaceMarket queues a market order (side = Buy or Sell).
func PlaceMarket(inst, side int32, qty, maxSpend float64, signal ...int32) int64 {
	sig := int32(SignalNone)
	if len(signal) > 0 {
		sig = signal[0]
	}
	return hostPlaceMarketF64(inst, side, qty, maxSpend, sig)
}

// PlaceMarketAtoms queues a market order in exact integer atoms.
func PlaceMarketAtoms(inst, side int32, qtyAtoms, maxSpendAtoms int64, signal ...int32) int64 {
	sig := int32(SignalNone)
	if len(signal) > 0 {
		sig = signal[0]
	}
	return hostPlaceMarketAtoms(inst, side, qtyAtoms, maxSpendAtoms, sig)
}

// PlaceLimit queues a limit order in decimal units.
func PlaceLimit(inst, side int32, qty, price float64, postOnly bool, signal ...int32) int64 {
	sig := int32(SignalNone)
	if len(signal) > 0 {
		sig = signal[0]
	}
	return hostPlaceLimitF64(inst, side, qty, price, boolI32(postOnly), sig)
}

// PlaceLimitAtoms queues a limit order in exact integer atoms.
func PlaceLimitAtoms(inst, side int32, qtyAtoms, priceAtoms int64, postOnly bool, signal ...int32) int64 {
	sig := int32(SignalNone)
	if len(signal) > 0 {
		sig = signal[0]
	}
	return hostPlaceLimitAtoms(inst, side, qtyAtoms, priceAtoms, boolI32(postOnly), sig)
}

// Cancel requests cancellation of orderID.
func Cancel(orderID int64) bool { return hostCancelOrder(orderID) != 0 }

// Notice emits a diagnostic notice line into the session journal.
func Notice(text string) int32 {
	p, n := strPtr(text)
	return hostNotice(p, n)
}

// SetStatus updates the live dashboard status text for this strategy.
func SetStatus(text string) int32 {
	p, n := strPtr(text)
	return hostSetStatus(p, n)
}

// Fail aborts the strategy immediately with an explicit error message.
func Fail(text string) {
	p, n := strPtr(text)
	hostFail(p, n)
}
