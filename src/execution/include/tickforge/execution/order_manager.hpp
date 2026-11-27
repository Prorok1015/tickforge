#pragma once
#include <tickforge/execution/execution.hpp>
#include <tickforge/execution/risk.hpp>
#include <tickforge/accounting/account.hpp>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::execution {

struct OrderReport {
    Order order;              // as accepted: a limit buy carries its derived reservation
    bool accepted;
    ExecutionResult result;   // fills: new in this report only
    accounting::Balances reserved_balances;
    accounting::Balances final_balances;
    accounting::Position final_position;
    std::int64_t executed_ns = 0; // session time; zero for requests rejected before execution
    std::int64_t reported_ns = 0;
    Interruption interruption = Interruption::none;
    bool final = true;                    // false: the order still rests and more reports follow
    std::int64_t filled_quantity_atoms = 0; // cumulative for this order
    std::int64_t fee_quote_atoms = 0;       // cumulative for this order
    std::vector<FillDiagnostic> diagnostics = {}; // for the fills of this report
    std::string subledger = {};             // owning strategy ID, or empty for single/script runs
};

struct OpenOrder {
    Order order;
    std::int64_t filled_quantity_atoms;
    bool cancel_requested;
    std::string subledger = {};
};

struct StrategyLimits {
    RiskGuard* risk = nullptr;
    std::optional<std::int64_t> max_position_quantity_atoms = std::nullopt;
};

// Lifecycle: submit() validates, reserves, and hands the order to execution. Confirmed
// reports are committed to the account when collect() receives them: fills as they
// come, the reservation released only by the terminal report.
class OrderManager {
public:
    // An optional account-level risk guard is consulted after any per-strategy guard.
    OrderManager(accounting::Account& account, Execution& execution, PaperConfig config, RiskGuard* risk = nullptr);
    void set_subledger_limits(std::string subledger, StrategyLimits limits);
    // Returns the final report of a request rejected before execution; nullopt once
    // accepted, in which case its reports come from later collect() calls.
    std::optional<OrderReport> submit(const Order& order, std::string_view subledger = {});
    // Requests a cancel of an accepted, unfinished order; false if there is none.
    bool cancel(std::int64_t order_id);
    // Cancels unfinished limit orders, optionally filtered by side and/or sub-ledger.
    std::size_t cancel_open(std::optional<Side> side = std::nullopt,
                            std::optional<std::string_view> subledger = std::nullopt);
    // Commits every report execution has delivered so far, in report order.
    std::vector<OrderReport> collect();
    void restore(const std::vector<RestingOrderState>& orders, std::int64_t last_order_id);
    std::int64_t last_order_id() const;
    std::int64_t order_fees(std::int64_t order_id) const;
    std::string order_subledger(std::int64_t order_id) const;
    std::size_t in_flight() const { return pending_.size(); }
    std::vector<OpenOrder> open_orders(std::optional<std::string_view> subledger = std::nullopt) const;
private:
    OrderReport commit(ExecutionReport report);
    std::int64_t limit_buy_reservation(const Order& order) const;
    struct Pending {
        Order order;
        accounting::Balances reserved;
        std::int64_t filled = 0;
        std::int64_t fees = 0;
        bool cancel_requested = false;
        std::string subledger = {};
    };
    accounting::Account& account_;
    Execution& execution_;
    PaperConfig config_;
    RiskGuard* risk_;
    std::map<std::string, StrategyLimits, std::less<>> subledger_limits_;
    std::int64_t last_order_id_ = 0;
    std::set<std::int64_t> submitted_;
    std::map<std::int64_t, Pending> pending_;
};

} // namespace tickforge::execution
