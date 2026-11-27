#pragma once
#include <tickforge/strategy/rules.hpp>
#include <tickforge/strategy/strategy.hpp>
#include <deque>
#include <optional>
#include <string>

namespace tickforge::strategy {

// Cross-pair Lead-Lag strategy: watches `leader` (e.g. BTCUSDT) and trades `follower`
// (e.g. SOLUSDT or XRPUSDT) when `leader` rallies by at least `signal_ppm` over `window_ns`
// and leads `follower` by at least `lag_ppm`. Exits `follower` on `take_profit` (never
// below fee-adjusted cost), `stop_loss`, or optional `max_hold_ns` time-stop.
struct LeadLagConfig {
    InstrumentId leader_id = 0;
    InstrumentId follower_id = 1;
    InstrumentSpec leader_spec;
    InstrumentSpec follower_spec;
    std::int64_t window_ns = 10000000000;
    std::int64_t signal_ppm = 1500;
    std::int64_t lag_ppm = 1000;
    std::int64_t take_profit_ppm = 2000;
    std::int64_t quantity_atoms = 0;
    std::int64_t buy_budget_quote_atoms = 0;
    std::int64_t fee_ppm = 0;
    std::int64_t stop_loss_ppm = 0;
    std::int64_t cooldown_ns = 0;
    std::int64_t max_hold_ns = 0;
    std::int64_t max_gap_ns = 10000000000;
};

void validate_config(const LeadLagConfig& config);

class LeadLag final : public Strategy {
public:
    static constexpr std::int64_t sample_ns = 1000000000;
    explicit LeadLag(LeadLagConfig config);
    std::vector<Action> on_market(const View& view) override;
    void set_next_order_id(std::int64_t next_id) override { if (next_id > next_id_) next_id_ = next_id; }
    std::string status() const override;
    bool warm() const { return leader_mid2_.size() == window_samples_; }
    std::optional<std::int64_t> leader_return_ppm() const;
    std::optional<std::int64_t> follower_return_ppm() const;
private:
    void push_sample(std::int64_t now_ns, std::int64_t l_mid2, std::int64_t f_mid2);
    LeadLagConfig config_;
    std::size_t window_samples_ = 1;
    StopCooldown cooldown_;
    std::deque<std::int64_t> leader_mid2_, follower_mid2_;
    std::optional<std::int64_t> last_slot_, last_usable_ns_, last_l_mid2_, last_f_mid2_, entry_ns_;
    bool announced_warm_ = false;
    std::int64_t next_id_ = 1;
    std::int64_t last_ordinal_ = 0;
};

} // namespace tickforge::strategy
