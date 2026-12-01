#pragma once
#include <tickforge/core/orders.hpp>
#include <deque>
#include <optional>
#include <string>
#include <string_view>

namespace tickforge::execution {

// Account-level limits that apply to every strategy. Zero disables a limit.
struct RiskLimits {
    std::int64_t max_loss_quote = 0;      // equity below the session start by this much
    std::int64_t max_drawdown_quote = 0;  // equity below its session peak by this much
    std::int64_t max_orders_per_minute = 0; // requests in any 60 s of session time
};
void validate_limits(const RiskLimits& limits);

// normal -> reduce_only (losses: only sells, so a position can still be closed)
// any -> halted (runaway request rate: a sign of a broken strategy, so nothing trades).
// A new UTC calendar day resets the daily `max_loss` baseline (lifting `max_loss`
// reduce-only once a trusted equity is observed), while `max_drawdown` and `halted`
// remain in effect for the whole session.
enum class TradingState { normal, reduce_only, halted };
enum class RiskTrigger { none, max_loss, max_drawdown, order_rate, manual };
std::string_view trigger_name(RiskTrigger trigger); // "none", "max_loss", ...

struct RiskSnapshot {
    std::int64_t day_start_equity_quote = 0;
    std::int64_t peak_equity_quote = 0;
    std::optional<std::int64_t> utc_day;
    TradingState state = TradingState::normal;
    RiskTrigger trigger = RiskTrigger::none;
    std::optional<std::int64_t> trigger_equity_quote;
    bool operator==(const RiskSnapshot&) const = default;
};

class RiskGuard {
public:
    static constexpr std::int64_t day_ns = 86400000000000LL;
    // Initial equity: starting USDT plus the declared cost of starting BTC.
    RiskGuard(RiskLimits limits, std::int64_t initial_equity_quote);
    RiskSnapshot snapshot() const;
    void restore(const RiskSnapshot& state);
    // Advances session time; equity is given when a trusted valuation exists. When
    // unix_ns > 0 it determines the UTC calendar day (00:00 UTC boundary); otherwise
    // 24 h multiples of now_ns are used so synthetic sessions without Unix clocks work.
    void observe(std::int64_t now_ns, std::optional<std::int64_t> equity_quote, std::int64_t unix_ns = 0);
    // Pre-trade check for every request; counts it for the rate limit. Returns the
    // rejection reason, or nullopt to let the order continue to the other checks.
    std::optional<std::string> admit(const Order& order);
    // A person's control: pause (reduce_only) or stop (halted) with the trigger "manual".
    // A manual pause can be lifted; a stop lasts for the session. Callers check first.
    void manual(TradingState state);
    void resume_manual();
    TradingState state() const { return state_; }
    RiskTrigger trigger() const { return trigger_; }
    bool buys_allowed() const { return state_ == TradingState::normal; }
    bool sells_allowed() const { return state_ != TradingState::halted; }
    // Session time and equity (if known) when the current state was entered.
    std::optional<std::int64_t> triggered_ns() const { return triggered_ns_; }
    std::optional<std::int64_t> trigger_equity() const { return trigger_equity_; }
    std::int64_t day_start_equity() const { return day_start_; }
    std::int64_t peak_equity() const { return peak_; }
private:
    void enter(TradingState state, RiskTrigger trigger, std::optional<std::int64_t> equity);
    RiskLimits limits_;
    std::int64_t day_start_;
    std::int64_t peak_;
    std::int64_t now_ns_ = 0;
    std::optional<std::int64_t> day_;
    bool day_reset_pending_ = false;
    std::deque<std::int64_t> recent_requests_;
    TradingState state_ = TradingState::normal;
    RiskTrigger trigger_ = RiskTrigger::none;
    std::optional<std::int64_t> triggered_ns_, trigger_equity_, last_equity_;
};

} // namespace tickforge::execution
