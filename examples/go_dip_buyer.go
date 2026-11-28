package main

import (
	"fmt"
	"math"
	"tickforge_strategy/tf"
)

var (
	buyBelow    float64
	sellAbove   float64
	quantity    float64
	buyBudget   float64
	stopLossPpm int64
	baseAsset   = "BTC"
	quoteAsset  = "USDT"
)

//go:wasmexport tf_init
func tf_init() int32 {
	buyBelow = tf.ParamF64("buy_below")
	sellAbove = tf.ParamF64("sell_above")
	quantity = tf.ParamF64("quantity")
	buyBudget = tf.ParamF64("buy_budget")
	stopLossPpm = tf.ParamPpm("stop_loss", 0)
	baseAsset = tf.ParamStr("base_asset", "BTC")
	quoteAsset = tf.ParamStr("quote_asset", "USDT")

	if buyBelow <= 0.0 || sellAbove <= buyBelow || quantity <= 0.0 || buyBudget <= 0.0 {
		tf.Fail("invalid thresholds: require 0 < buy_below < sell_above, quantity > 0, buy_budget > 0")
		return -1
	}

	tf.SetStatus(fmt.Sprintf("waiting: buy <= %.2f, sell >= %.2f", buyBelow, sellAbove))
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
		spend := math.Min(buyBudget, cash)
		if spend > 0.0 {
			tf.BuyMarket(inst, quantity, spend)
			tf.SetStatus(fmt.Sprintf("holding target: bought near %.2f", ask))
		}
	} else if held > 0.0 && tf.SellsAllowed() {
		cost := tf.CostBasis(baseAsset)
		val := held * bid
		if stopLossPpm > 0 && cost > 0.0 && val <= cost*(1.0-float64(stopLossPpm)/1_000_000.0) {
			sellQty := math.Min(quantity, held)
			tf.SellMarket(inst, sellQty, tf.SignalStopLoss)
			tf.Notice("go stop-loss triggered")
			tf.SetStatus(fmt.Sprintf("stopped out near %.2f", bid))
		} else if bid >= sellAbove {
			sellQty := math.Min(quantity, held)
			feeRate := float64(tf.FeePpm()) / 1_000_000.0
			netProceeds := sellQty * bid * (1.0 - feeRate)
			proportionalCost := cost * (sellQty / held)
			if netProceeds >= proportionalCost {
				tf.SellMarket(inst, sellQty, tf.SignalTakeProfit)
				tf.SetStatus(fmt.Sprintf("waiting: buy <= %.2f, sell >= %.2f", buyBelow, sellAbove))
			}
		}
	}
	return 0
}

func main() {}
