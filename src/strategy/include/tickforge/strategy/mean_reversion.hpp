#pragma once
#include <tickforge/strategy/rules.hpp>
#include <tickforge/strategy/strategy.hpp>
#include <deque>
#include <optional>
#include <string>

namespace tickforge::strategy {
struct MeanReversionConfig {
    std::int64_t window_ns;              // the average covers this much recent time; also the warm-up
    std::int64_t entry_below_ppm;        // buy when the price is this far below the average
    std::int64_t take_profit_ppm;        // sell when the price is this far above the average cost
    std::int64_t quantity_atoms;
    std::int64_t buy_budget_quote_atoms;
    std::int64_t quantity_step_atoms;    // copied from the execution settings
    std::int64_t fee_ppm;                // copied from the execution settings (taker)
    std::int64_t stop_loss_ppm = 0;
    std::int64_t cooldown_ns = 0;
    // A longer stretch without usable quotes clears the history: the warm-up restarts.
    std::int64_t max_gap_ns = 10000000000;
    std::int64_t maker_fee_ppm = 0;      // copied from the execution settings; used by mean_reversion_maker
    std::int64_t reprice_ppm = 500;      // maker only: drift before cancelling & re-quoting a resting bid (0 = off)
    InstrumentSpec instrument = btcusdt_legacy_spec();
};
void validate_config(const MeanReversionConfig& config);

// Shared 1-second mid-price moving average and warm-up tracker for relative policies
// (`mean_reversion` and `mean_reversion_maker`).
class MeanReversionBase : public Strategy {
public:
    static constexpr std::int64_t sample_ns = 1000000000;
    explicit MeanReversionBase(MeanReversionConfig config);
    std::string status() const override;
    void set_next_order_id(std::int64_t next_id) override { if (next_id > next_id_) next_id_ = next_id; }
    bool warm() const { return samples_.size() == window_samples_; }
    // Average mid price in price atoms (half ticks rounded down), once warm.
    std::optional<std::int64_t> average_price() const;
    // The highest price that satisfies `entry_below` against the average, once warm.
    std::optional<std::int64_t> entry_price() const;
protected:
    // Updates the 1 s mid window (or resets on a gap > max_gap) and appends warm-up notices.
    void update_window(const View& view, std::vector<Action>& actions);
    MeanReversionConfig config_;
    StopCooldown cooldown_;
    std::int64_t now_ns_ = 0;
    std::int64_t next_id_ = 1;
    std::int64_t last_ordinal_ = 0;
private:
    void sample(std::int64_t now_ns, std::int64_t mid2);
    std::size_t window_samples_;
    std::deque<std::int64_t> samples_; // bid + ask (twice the mid) per second
    std::int64_t sum_ = 0;
    std::optional<std::int64_t> last_slot_, last_usable_ns_, last_mid2_;
    bool announced_warm_ = false;
};

// Mean reversion with market orders and no absolute prices in its config. Once per
// second of session time it samples the mid price; the average of the last `window`
// of samples is its reference. Until the window is full it only watches (warm-up).
// Flat: buy when the best ask is entry_below below the average. Holding BTC: the same
// exits as Threshold, relative to the purchase instead of a fixed price: stop-loss
// at stop_loss below cost, otherwise sell once the bid is take_profit above the
// average cost and the sale covers the cost after its fee. Exits do not need the
// average, so they continue through a warm-up. Seconds without any event repeat the
// last mid: no event means an unchanged book. All time is event time.
class MeanReversion final : public MeanReversionBase {
public:
    using MeanReversionBase::MeanReversionBase;
    std::vector<Action> on_market(const View& view) override;
};
} // namespace tickforge::strategy
