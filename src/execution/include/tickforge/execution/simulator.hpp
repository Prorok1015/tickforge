#pragma once
#include <tickforge/execution/execution.hpp>
#include <tickforge/core/book_tracker.hpp>
#include <deque>
#include <map>
#include <optional>
#include <string_view>
#include <variant>

namespace tickforge::execution {

// Simulated venue for one account. Market orders and the crossing part of limit orders
// take known depth (consumed virtually). The rest of a limit order rests at its price
// behind everything already visible there and is filled only by recorded trades:
// - an opposite-aggressor trade at our price first consumes the queue ahead of us;
// - a trade at a worse price than ours (a trade-through) fills us completely;
// - a book whose opposite side crosses our price fills us from that crossing size;
// - a level shrinking without trades is assumed to be cancellations behind us, so the
//   queue ahead only shrinks to the level's new size.
// Our orders are invisible to the recorded market; see docs/paper-trading.md.
class Simulator final : public Execution {
public:
    explicit Simulator(PaperConfig config);
    void on_market_event(const MarketEvent& event);
    bool available() const override;
    bool available_for(InstrumentId id) const override;
    // An order submitted at session time t reaches the venue at t + order_latency_ns
    // and meets the book after the last event at or before that time: due actions run
    // when the first later event arrives, before it is applied. Zero latency acts at once.
    // Without a trusted, fresh book on arrival the order is cancelled.
    void submit(const Order& order) override;
    void cancel(std::int64_t order_id) override;
    // Reports whose report time (execution + report_latency_ns) has been reached.
    std::vector<ExecutionReport> take_reports() override;
    // End of market data: cancel orders still in flight, optionally cancel resting limit
    // orders (default) or keep them resting for persistence across a restart, and release
    // every executed report.
    void finish(bool keep_resting = false);
    void restore(const std::vector<RestingOrderState>& orders, std::int64_t last_fill_id);
    std::vector<RestingOrderState> resting_orders() const;
    const std::vector<ExecutionReport>& unreported() const { return reports_; }
    std::vector<Order> unarrived_orders() const;
    std::int64_t last_fill_id() const { return next_fill_id_ - 1; }
    // Prices a market order against the current book and consumes virtual liquidity.
    ExecutionResult execute(const Order& order);
    const OrderBook& book(InstrumentId id = 0) const { return books_.at(id).tracker.view(); }
    // Best level an order on `side` would hit now, net of this run's virtual
    // consumption: asks for buys, bids for sells. nullopt when nothing is left.
    std::optional<Level> executable_level(Side side) const override;
    std::optional<Level> executable_level_for(InstrumentId id, Side side) const override;
    // Known size ahead of a resting order in its price queue (diagnostics, tests).
    std::optional<std::int64_t> queue_ahead(std::int64_t order_id) const;
private:
    struct BookState {
        BookTracker tracker;
        std::map<std::int64_t, std::int64_t> consumed_bids, consumed_asks;
        std::optional<std::int64_t> last_fresh_ns;
        std::optional<std::int64_t> last_trade_id;
        std::optional<std::int64_t> last_gap_ns; // diagnostics: last trade ID gap or loss of book sync
        bool synchronized = false;
    };
    struct Resting {
        Order order;
        std::int64_t remaining;
        std::int64_t queue_ahead;
        std::int64_t budget_left; // buys: unspent part of the reservation
        bool filled_any = false;
        std::int64_t entry_queue = 0;    // diagnostics: visible size ahead when resting began
        std::int64_t expected_level = 0; // visible level size adjusted for trades since last book update
        bool restored_without_book = false;
    };
    struct Action { std::variant<Order, std::int64_t> what; std::int64_t due_ns; }; // submit or cancel
    bool available_at(InstrumentId id, std::int64_t time) const;
    void run_due(std::int64_t before_ns);
    void arrive(const Order& order, std::int64_t time);
    void cancel_resting(std::int64_t order_id, std::int64_t time, Interruption why);
    void interrupt(const Order& order, std::int64_t time, Interruption why);
    ExecutionResult take(const Order& order, std::int64_t time, std::optional<std::int64_t> price_cap,
                         Interruption* interrupted = nullptr);
    void match_trade(InstrumentId id, const Trade& trade, std::int64_t time);
    void match_book(InstrumentId id, std::int64_t time);
    void fill_resting(Resting& resting, std::int64_t quantity, std::vector<Fill>& fills);
    void report_fills(Resting& resting, std::vector<Fill> fills, std::int64_t time, std::string_view done, FillSource source);
    void report(ExecutionResult result, std::int64_t time, Interruption why = Interruption::none,
                std::vector<FillDiagnostic> diagnostics = {});
    std::vector<FillDiagnostic> diagnose(InstrumentId id, const std::vector<Fill>& fills, FillSource source,
                                         std::int64_t time, const Resting* resting) const;
    void note_trade_id(BookState& b, const Trade& trade);
    std::int64_t level_size(InstrumentId id, Side side, std::int64_t price) const;
    PaperConfig config_;
    std::vector<BookState> books_;
    std::int64_t now_ns_ = 0;
    std::int64_t ordinal_ = 0;
    std::int64_t next_fill_id_ = 1;
    std::deque<Action> in_flight_; // due times are nondecreasing: fixed latency, monotonic time
    std::vector<Resting> resting_; // arrival order
    std::vector<ExecutionReport> reports_;
    bool finished_ = false;
};

} // namespace tickforge::execution
