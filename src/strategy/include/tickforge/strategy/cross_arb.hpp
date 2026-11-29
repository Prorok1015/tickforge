#pragma once
#include <tickforge/strategy/rules.hpp>
#include <tickforge/strategy/strategy.hpp>
#include <optional>
#include <string>

namespace tickforge::strategy {

// Three-book cross-currency arbitrage (`Q <-> A <-> B <-> Q`, for example
// anchor = BTCUSDT (`A/Q`), target = ETHUSDT (`B/Q`), cross = ETHBTC (`B/A`)).
// Evaluates both cycles net of 3x taker fee and executes leg-by-leg as confirmed
// spot inventory arrives in `view.assets` (no naked shorting, honest leg-risk).
struct CrossArbConfig {
    InstrumentId anchor_id = 0; // A / Q (e.g. BTCUSDT)
    InstrumentId target_id = 1; // B / Q (e.g. ETHUSDT)
    InstrumentId cross_id = 2;  // B / A (e.g. ETHBTC)
    InstrumentSpec anchor_spec;
    InstrumentSpec target_spec;
    InstrumentSpec cross_spec;
    std::int64_t trade_quote_atoms = 0; // Q budget per cycle (e.g. 50 USDT)
    std::int64_t min_edge_ppm = 0;      // signed net edge threshold after 3x taker fee
    std::int64_t fee_ppm = 0;           // taker fee per leg
    std::int64_t cooldown_ns = 0;       // optional pause after completing a cycle
};

void validate_config(const CrossArbConfig& config);

class CrossArb final : public Strategy {
public:
    explicit CrossArb(CrossArbConfig config);
    std::vector<Action> on_market(const View& view) override;
    void set_next_order_id(std::int64_t next_id) override { if (next_id > next_id_) next_id_ = next_id; }
    std::string status() const override;
    std::size_t completed_cycles() const { return cycles_; }
    std::optional<std::int64_t> last_forward_edge_ppm() const { return fwd_edge_ppm_; }
    std::optional<std::int64_t> last_reverse_edge_ppm() const { return rev_edge_ppm_; }
private:
    enum class Phase {
        idle,
        fwd_leg2_buy_cross,
        fwd_leg3_sell_target,
        rev_leg2_sell_cross,
        rev_leg3_sell_anchor,
    };
    Order next_order(InstrumentId inst, Side side, std::int64_t qty, std::int64_t max_spend);
    CrossArbConfig config_;
    Phase phase_ = Phase::idle;
    std::int64_t next_id_ = 1;
    std::int64_t last_ordinal_ = 0;
    std::optional<std::int64_t> cooldown_until_;
    std::optional<std::int64_t> fwd_edge_ppm_, rev_edge_ppm_;
    std::optional<double> last_target_mid_, last_implied_mid_;
    std::size_t cycles_ = 0;
    // Available amount of the asset the next leg spends, taken before the leg that
    // produces it: a leg trades only what the cycle itself produced, never holdings.
    std::int64_t leg_baseline_ = 0;
};

} // namespace tickforge::strategy
