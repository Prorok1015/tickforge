#pragma once
#include <tickforge/core/events.hpp>
#include <tickforge/accounting/account.hpp>
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/execution/order_manager.hpp>
#include <tickforge/execution/risk.hpp>
#include <tickforge/execution/simulator.hpp>
#include <tickforge/strategy/strategy.hpp>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace tickforge::engine {

struct SessionConfig {
    execution::PaperConfig execution;
    execution::RiskLimits risk;
    std::int64_t initial_quote_atoms = 0;
    std::int64_t initial_base_atoms = 0;
    std::int64_t initial_base_cost_atoms = 0; // declared cost of the initial BTC
    // Multi-asset spot wallet settings (active when `home_asset` is non-empty).
    std::string home_asset = {};
    std::map<std::string, accounting::InitialAsset, std::less<>> initial_assets = {};
    // For single-strategy mode: nullopt = multi-pair policy (receives all events);
    // set = single-pair policy pinned to this InstrumentId.
    std::optional<InstrumentId> strategy_instrument = std::nullopt;
};

// Last best bid observed while execution was available: the valuation price.
struct Mark { std::int64_t price_atoms; std::int64_t ordinal; };

// Configuration and policy of one strategy on a multi-strategy account.
struct StrategySlot {
    std::string id;
    std::int64_t initial_quote_atoms = 0;
    std::int64_t initial_base_atoms = 0;
    std::int64_t initial_base_cost_atoms = 0;
    execution::RiskLimits risk;
    std::optional<std::int64_t> max_position_quantity_atoms = std::nullopt;
    std::unique_ptr<strategy::Strategy> policy;
    std::map<std::string, accounting::InitialAsset, std::less<>> initial_assets = {};
    std::optional<InstrumentId> target_instrument = std::nullopt;
};

// Read-only view of one strategy slot for presentation and reports.
struct StrategyView {
    std::string_view id;
    std::int64_t initial_equity = 0;
    const accounting::SubLedger& ledger;
    const execution::RiskGuard& risk;
    const strategy::Strategy* policy = nullptr;
};

struct PersistedOrder {
    execution::RestingOrderState order;
    std::string signal;
    bool operator==(const PersistedOrder&) const = default;
};

struct PersistedStrategyRisk {
    std::string id;
    std::int64_t initial_equity_quote = 0;
    execution::RiskSnapshot risk;
    bool operator==(const PersistedStrategyRisk&) const = default;
};

// Complete recoverable state of an account, its resting limit orders, and its risk guards.
struct SessionState {
    std::int64_t initial_equity_quote = 0;
    accounting::AccountSnapshot account;
    execution::RiskSnapshot risk;
    std::vector<PersistedOrder> open_orders;
    std::vector<PersistedStrategyRisk> strategy_risks = {};
    bool operator==(const SessionState&) const = default;
};

// What happened during a session, for presentation and reports. Callbacks run
// synchronously inside the session; they must not call back into it.
class SessionObserver {
public:
    virtual ~SessionObserver() = default;
    // After the event is applied and its due reports are committed, before decisions.
    // bid/ask are the recorded best levels while execution is available, else nullopt.
    virtual void on_market(const MarketEvent& /*event*/, bool /*available*/, std::optional<Level> /*bid*/,
                           std::optional<Level> /*ask*/) {}
    // first: the order's first report; signal names who asked for the order.
    virtual void on_report(const execution::OrderReport& /*report*/, const EventTime& /*submitted*/,
                           std::string_view /*signal*/, bool /*first*/) {}
    // Every request, before the order manager sees it.
    virtual void on_request(const EventTime& /*time*/, const Order& /*order*/) {}
    // An accepted order now travels to the venue; its reports follow later.
    virtual void on_accepted(const EventTime& /*time*/, const Order& /*order*/) {}
    // The account-level risk state changed; `cancelled` resting orders were asked to cancel.
    virtual void on_risk(const EventTime& /*time*/, std::size_t /*cancelled*/) {}
    // One strategy's own risk state changed; `cancelled` of its resting orders were asked to cancel.
    virtual void on_strategy_risk(const EventTime& /*time*/, std::string_view /*strategy_id*/,
                                  std::size_t /*cancelled*/) {}
    virtual void on_signal(const EventTime& /*time*/, const strategy::Place& /*place*/) {}
    virtual void on_cancel(const EventTime& /*time*/, std::int64_t /*order_id*/, bool /*requested*/) {}
    virtual void on_notice(const EventTime& /*time*/, std::string_view /*text*/) {}
    // A person's control command is being applied; its risk and report callbacks follow.
    virtual void on_control(const EventTime& /*time*/, const ControlCommand& /*command*/) {}
};

// One account trading on one market data stream: the loop shared by every mode.
// Market data is pushed in event order; nothing here reads a clock, so a recorded
// session replayed with the same config reproduces a live run exactly.
// Per event: simulator -> reports -> valuation -> risk -> strategy -> orders.
class Session {
public:
    // Single-strategy or scripted session: strategy may be null (orders from submit()).
    // When `restored` is provided, initial balances in `config` are ignored in favour of
    // the persisted ledger, risk guard, and resting limit orders.
    Session(SessionConfig config, std::unique_ptr<strategy::Strategy> strategy, SessionObserver& observer,
            const SessionState* restored = nullptr);
    // Multi-strategy session: each slot owns an isolated sub-ledger carved out of `config`
    // and its own risk guard, evaluated in slot order on every market event.
    Session(SessionConfig config, std::vector<StrategySlot> strategies, SessionObserver& observer,
            const SessionState* restored = nullptr);
    void on_event(const MarketEvent& event);
    // Requests from outside the strategy (scripts), handled at the last event's time.
    void submit(const Order& order, std::string_view signal, std::string_view subledger = {});
    bool cancel(std::int64_t order_id);
    // Manual control. control_error() says why a command would not apply now (nullopt:
    // it would); control() applies one that would, at the time it was given, and throws
    // otherwise. A driver checks, records the command, then applies it; a replay applies
    // recorded commands after the same event.
    std::optional<std::string> control_error(const ControlCommand& command) const;
    void control(const ControlEvent& control);
    // A recorded command: applied if this session would accept it now, skipped if not
    // (in a comparison of variants one command goes to all; each takes what applies).
    // Every replay applies recorded commands this way. Returns whether it applied.
    bool apply_recorded(const ControlEvent& control);
    std::int64_t last_ordinal() const { return last_time_ ? last_time_->ordinal : 0; }
    // A manual close in progress: our resting sells are being withdrawn; the position is
    // sold at market once they are.
    bool closing() const { return closing_.has_value(); }
    // End of market data: in-flight orders end as session_ended, resting limit orders
    // either end as session_ended (default) or stay open for a restart (`keep_resting`),
    // and executed fills still report.
    void finish(bool keep_resting = false);
    // Consistent recoverable snapshot of the ledger, resting limit orders, and risk guards.
    SessionState snapshot() const;

    const accounting::Account& account() const { return account_; }
    const execution::RiskGuard& risk() const { return risk_; }
    std::optional<Mark> mark(InstrumentId id = 0) const
    {
        return id < marks_.size() ? marks_[id] : std::nullopt;
    }
    const std::vector<std::optional<Mark>>& marks() const { return marks_; }
    std::vector<std::optional<std::int64_t>> mark_prices() const;
    std::optional<accounting::Valuation> valuation(std::string_view subledger = {}) const;
    // Converts `fill.fee_quote_atoms` into the account's home quote asset atoms using live/last bids.
    std::int64_t fee_in_home_atoms(const Fill& fill) const;
    std::int64_t initial_equity() const { return initial_equity_; }
    // The recorded book as the simulator knows it, and this account's unfinished orders.
    const OrderBook& book(InstrumentId id = 0) const { return simulator_.book(id); }
    bool available(InstrumentId id = 0) const { return simulator_.available_for(id); }
    std::vector<execution::OpenOrder> open_orders(std::optional<std::string_view> subledger = std::nullopt) const
    {
        return manager_.open_orders(subledger);
    }
    // Estimated size ahead of a resting order in its price queue (presentation only).
    std::optional<std::int64_t> queue_ahead(std::int64_t order_id) const { return simulator_.queue_ahead(order_id); }
    // Single decision policy, if running in single-strategy mode.
    const strategy::Strategy* strategy() const { return strategy_.get(); }
    // Named strategy slots in declaration order (empty in single-strategy / script mode).
    std::vector<StrategyView> strategies() const;
    // Strategy ID currently making decisions or submitting an order, or empty.
    std::string_view active_strategy() const { return active_strategy_; }
private:
    struct SlotRuntime {
        std::string id;
        std::int64_t initial_equity = 0;
        execution::RiskGuard risk;
        execution::TradingState risk_state = execution::TradingState::normal;
        std::optional<std::int64_t> max_position_quantity_atoms;
        std::optional<InstrumentId> target_instrument;
        std::unique_ptr<strategy::Strategy> policy;
    };
    void restore_common(const SessionState& restored);
    void submit_at(const EventTime& time, const Order& order, std::string_view signal, std::string_view subledger);
    void collect();
    void note_risk(const EventTime& time);
    void note_strategy_risk(SlotRuntime& slot, const EventTime& time);
    void decide(const MarketEvent& event);
    void decide_one(const MarketEvent& event, strategy::Strategy& policy, std::string_view subledger,
                    std::optional<InstrumentId> target_inst,
                    bool buys_allowed, bool sells_allowed, bool assign_account_id);

    struct Submitted { EventTime time; std::string signal; bool reported = false; };
    SessionConfig config_;
    std::unique_ptr<strategy::Strategy> strategy_;
    std::vector<SlotRuntime> slots_;
    SessionObserver& observer_;
    accounting::Account account_;
    execution::Simulator simulator_;
    std::int64_t initial_equity_;
    execution::RiskGuard risk_;
    execution::OrderManager manager_;
    execution::TradingState risk_state_ = execution::TradingState::normal;
    std::vector<std::optional<Mark>> marks_;
    std::optional<EventTime> last_time_;
    std::int64_t next_order_id_ = 1;
    std::string_view active_strategy_{};
    std::map<std::int64_t, Submitted> in_flight_; // accepted orders until their final report
    std::optional<InstrumentId> closing_;          // a manual close waiting for our sells to be withdrawn
    void advance_close();
};

} // namespace tickforge::engine
