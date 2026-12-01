#include <tickforge/execution/risk.hpp>
#include <tickforge/core/amounts.hpp>
#include <stdexcept>

namespace tickforge::execution {
namespace {
constexpr std::int64_t minute_ns = 60000000000;
std::string trigger_text(RiskTrigger trigger) { return std::string(trigger_name(trigger)); }
} // namespace

std::string_view trigger_name(RiskTrigger trigger)
{
    switch (trigger) {
    case RiskTrigger::max_loss: return "max_loss";
    case RiskTrigger::max_drawdown: return "max_drawdown";
    case RiskTrigger::order_rate: return "order_rate";
    case RiskTrigger::manual: return "manual";
    case RiskTrigger::none: break;
    }
    return "none";
}

void validate_limits(const RiskLimits& limits)
{
    if (limits.max_loss_quote < 0 || limits.max_drawdown_quote < 0 || limits.max_orders_per_minute < 0)
        throw std::invalid_argument("risk limits must not be negative");
}

RiskGuard::RiskGuard(RiskLimits limits, std::int64_t initial_equity_quote)
    : limits_(limits), day_start_(initial_equity_quote), peak_(initial_equity_quote)
{
    validate_limits(limits);
    if (initial_equity_quote < 0) throw std::invalid_argument("initial equity must not be negative");
}

RiskSnapshot RiskGuard::snapshot() const
{
    return {day_start_, peak_, day_, state_, trigger_, trigger_equity_};
}

void RiskGuard::restore(const RiskSnapshot& state)
{
    if (state.day_start_equity_quote < 0 || state.peak_equity_quote < 0)
        throw std::invalid_argument("restored risk equities must not be negative");
    if (state.trigger_equity_quote && *state.trigger_equity_quote < 0)
        throw std::invalid_argument("restored risk trigger equity must not be negative");
    const bool valid_pair =
        (state.state == TradingState::normal && state.trigger == RiskTrigger::none && !state.trigger_equity_quote) ||
        (state.state == TradingState::reduce_only &&
         (state.trigger == RiskTrigger::max_loss || state.trigger == RiskTrigger::max_drawdown ||
          state.trigger == RiskTrigger::manual)) ||
        (state.state == TradingState::halted &&
         (state.trigger == RiskTrigger::order_rate || state.trigger == RiskTrigger::manual));
    if (!valid_pair) throw std::invalid_argument("inconsistent restored risk state and trigger");
    day_start_ = state.day_start_equity_quote;
    peak_ = state.peak_equity_quote;
    day_ = state.utc_day;
    day_reset_pending_ = false;
    state_ = state.state;
    trigger_ = state.trigger;
    triggered_ns_.reset();
    trigger_equity_ = state.trigger_equity_quote;
}

void RiskGuard::enter(TradingState state, RiskTrigger trigger, std::optional<std::int64_t> equity)
{
    state_ = state;
    trigger_ = trigger;
    triggered_ns_ = now_ns_;
    trigger_equity_ = equity;
}

void RiskGuard::manual(TradingState state)
{
    if (state == TradingState::normal) throw std::logic_error("a manual control pauses or stops");
    enter(state, RiskTrigger::manual, last_equity_);
}

void RiskGuard::resume_manual()
{
    if (state_ != TradingState::reduce_only || trigger_ != RiskTrigger::manual)
        throw std::logic_error("only a manual pause can be lifted");
    state_ = TradingState::normal;
    trigger_ = RiskTrigger::none;
    triggered_ns_.reset();
    trigger_equity_.reset();
}

void RiskGuard::observe(std::int64_t now_ns, std::optional<std::int64_t> equity_quote, std::int64_t unix_ns)
{
    if (now_ns < now_ns_) throw std::runtime_error("risk time must not go backwards");
    now_ns_ = now_ns;
    const std::int64_t current_day = (unix_ns > 0 ? unix_ns : now_ns) / day_ns;
    if (!day_) {
        day_ = current_day;
    } else if (current_day > *day_) {
        day_ = current_day;
        day_reset_pending_ = true;
    }
    // Without a trusted valuation nothing can be judged or reset; wait for a valid equity.
    if (!equity_quote) return;
    const auto equity = *equity_quote;
    last_equity_ = equity;
    if (equity > peak_) peak_ = equity;
    if (day_reset_pending_) {
        day_reset_pending_ = false;
        day_start_ = equity;
        if (state_ == TradingState::reduce_only && trigger_ == RiskTrigger::max_loss) {
            state_ = TradingState::normal;
            trigger_ = RiskTrigger::none;
            triggered_ns_.reset();
            trigger_equity_.reset();
        }
    }
    if (state_ != TradingState::normal) return;
    // Equity may be far below zero only in theory; signed arithmetic keeps it checked.
    if (limits_.max_loss_quote > 0 && signed_subtract(day_start_, equity) >= limits_.max_loss_quote)
        enter(TradingState::reduce_only, RiskTrigger::max_loss, equity);
    else if (limits_.max_drawdown_quote > 0 && signed_subtract(peak_, equity) >= limits_.max_drawdown_quote)
        enter(TradingState::reduce_only, RiskTrigger::max_drawdown, equity);
}

std::optional<std::string> RiskGuard::admit(const Order& order)
{
    if (limits_.max_orders_per_minute > 0 && state_ != TradingState::halted) {
        while (!recent_requests_.empty() && recent_requests_.front() <= now_ns_ - minute_ns) recent_requests_.pop_front();
        recent_requests_.push_back(now_ns_);
        if (static_cast<std::int64_t>(recent_requests_.size()) > limits_.max_orders_per_minute)
            enter(TradingState::halted, RiskTrigger::order_rate, last_equity_);
    }
    if (state_ == TradingState::halted)
        return "risk: trading halted (" + trigger_text(trigger_) + ")";
    if (state_ == TradingState::reduce_only && order.side == Side::buy)
        return "risk: reduce-only after " + trigger_text(trigger_) + "; buys are blocked";
    return std::nullopt;
}

} // namespace tickforge::execution
