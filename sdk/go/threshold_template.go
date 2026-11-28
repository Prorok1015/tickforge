package main

import (
	"fmt"
	"math"
	"tickforge_strategy/tf"
)

var (
	buyBelow   float64
	sellAbove  float64
	qty        float64
	budget     float64
	baseAsset  = "BTC"
	quoteAsset = "USDT"
)

//go:wasmexport tf_init
func tf_init() int32 {
	buyBelow = tf.ParamF64("buy_below")
	sellAbove = tf.ParamF64("sell_above")
	qty = tf.ParamF64("quantity")
	budget = tf.ParamF64("buy_budget")
	baseAsset = tf.ParamStr("base_asset", "BTC")
	quoteAsset = tf.ParamStr("quote_asset", "USDT")

	if buyBelow <= 0.0 || sellAbove <= buyBelow || qty <= 0.0 || budget <= 0.0 {
		tf.Fail("invalid thresholds: require 0 < buy_below < sell_above, quantity > 0, buy_budget > 0")
		return -1
	}

	tf.SetStatus(fmt.Sprintf("ready: buy <= %.2f, sell >= %.2f", buyBelow, sellAbove))
	return 0
}

//go:wasmexport tf_on_market
func tf_on_market(inst int32) int32 {
	if !tf.BookAvailable(inst) || tf.OpenOrderCount() > 0 {
		return 0
	}

	held := tf.Available(baseAsset)
	ask := tf.BestAsk(inst)
	bid := tf.BestBid(inst)

	if held == 0.0 && tf.BuysAllowed() && ask > 0.0 && ask <= buyBelow {
		cash := tf.Available(quoteAsset)
		spend := math.Min(budget, cash)
		if spend > 0.0 {
			tf.BuyMarket(inst, qty, spend)
			tf.SetStatus(fmt.Sprintf("bought near %.2f", ask))
		}
	} else if held > 0.0 && tf.SellsAllowed() && bid >= sellAbove {
		sellQty := math.Min(qty, held)
		if sellQty > 0.0 {
			tf.SellMarket(inst, sellQty)
			tf.SetStatus(fmt.Sprintf("sold near %.2f", bid))
		}
	}
	return 0
}

func main() {}
