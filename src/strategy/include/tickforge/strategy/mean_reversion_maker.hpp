#pragma once
#include <tickforge/strategy/mean_reversion.hpp>

namespace tickforge::strategy {

// Mean reversion with resting post-only limit orders for entries and exits, and no
// absolute prices in its config.
// - Flat, warm: rests a post-only limit buy at min(entry_price(), best_bid), keeping its
//   queue priority unless the desired bid drifts by at least `reprice_ppm` (0 = never
//   chase) or the moving average loses warm-up / buy permission.
// - Holding BTC: cancels any partial-entry bid, rests a post-only limit ask at
//   max(cost * (1 + take_profit), break-even after maker_fee, best_bid + 1 tick), and
//   exits at market on stop-loss (cancelling the resting ask first to free reserved BTC).
class MeanReversionMaker final : public MeanReversionBase {
public:
    using MeanReversionBase::MeanReversionBase;
    std::vector<Action> on_market(const View& view) override;
};

} // namespace tickforge::strategy
