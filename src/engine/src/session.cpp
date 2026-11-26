#include <tickforge/engine/session.hpp>
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tickforge::engine {
namespace {
std::string_view signal_name(strategy::Signal signal)
{
    switch (signal) {
    case strategy::Signal::buy: return "buy";
    case strategy::Signal::take_profit: return "take_profit";
    case strategy::Signal::stop_loss: return "stop_loss";
    case strategy::Signal::none: break;
    }
    return "none";
}
} // namespace

Session::Session(SessionConfig config, std::unique_ptr<strategy::Strategy> strategy, SessionObserver& observer,
                 const SessionState* restored)
    : config_(config), strategy_(std::move(strategy)), observer_(observer),
      account_(restored ? accounting::Account::restore(restored->account)
                        : accounting::Account(config.initial_quote_atoms, config.initial_base_atoms,
                                              config.initial_base_cost_atoms)),
      simulator_(config.execution),
      initial_equity_(restored ? restored->initial_equity_quote
                               : amount_add(config.initial_quote_atoms, config.initial_base_cost_atoms)),
      risk_(config.risk, initial_equity_), manager_(account_, simulator_, config.execution, &risk_)
{
    if (!restored) return;
    // Cash + remaining BTC cost - realized PnL must equal the original starting equity.
    const auto conserved = signed_subtract(
        amount_add(account_.balances().quote_total, account_.position().base_cost_quote),
        account_.position().realized_pnl_quote);
    if (conserved != initial_equity_)
        throw std::invalid_argument("restored session state violates equity conservation");
    if (restored->open_orders.size() != restored->account.open_reservations.size())
        throw std::invalid_argument("restored open orders do not match account open reservations");

    std::vector<execution::RestingOrderState> resting;
    for (std::size_t i = 0; i < restored->open_orders.size(); ++i) {
        const auto& persisted = restored->open_orders[i];
        const auto& res = restored->account.open_reservations[i];
        if (persisted.order.order.id != res.order_id || persisted.order.order.side != res.side ||
            persisted.order.remaining_quantity_atoms != res.quantity_remaining ||
            persisted.order.budget_left_quote_atoms != res.quote_remaining ||
            persisted.signal.empty())
            throw std::invalid_argument("restored open order does not reconcile with its account reservation");
        resting.push_back(persisted.order);
        in_flight_.emplace(persisted.order.order.id, Submitted{{0, 0, 0, 0}, persisted.signal, true});
    }
    risk_.restore(restored->risk);
    risk_state_ = risk_.state();
    simulator_.restore(resting, restored->account.last_fill_id);
    manager_.restore(resting, restored->account.last_order_id);
    if (strategy_) strategy_->set_next_order_id(amount_add(restored->account.last_order_id, 1));
}

void Session::collect()
{
    for (const auto& report : manager_.collect()) {
        const auto found = in_flight_.find(report.order.id);
        if (found == in_flight_.end()) throw std::runtime_error("report for an order this run did not submit");
        observer_.on_report(report, found->second.time, found->second.signal, !found->second.reported);
        found->second.reported = true;
        if (report.final) in_flight_.erase(found);
    }
}

void Session::note_risk(const EventTime& time)
{
    if (risk_.state() == risk_state_) return;
    risk_state_ = risk_.state();
    // Resting orders a restrictive state forbids are withdrawn: buys in reduce-only, all when halted.
    std::size_t cancelled = 0;
    if (risk_state_ == execution::TradingState::halted) cancelled = manager_.cancel_open(std::nullopt);
    else if (risk_state_ == execution::TradingState::reduce_only) cancelled = manager_.cancel_open(Side::buy);
    observer_.on_risk(time, cancelled);
}

void Session::submit_at(const EventTime& time, const Order& order, std::string_view signal)
{
    observer_.on_request(time, order);
    const auto rejected = manager_.submit(order);
    note_risk(time);
    if (rejected) {
        observer_.on_report(*rejected, time, signal, true);
    } else {
        in_flight_.emplace(order.id, Submitted{time, std::string(signal)});
        observer_.on_accepted(time, order);
    }
    collect();
}

void Session::submit(const Order& order, std::string_view signal)
{
    if (!last_time_) throw std::runtime_error("orders need a market event first");
    submit_at(*last_time_, order, signal);
}

bool Session::cancel(std::int64_t order_id)
{
    const bool requested = manager_.cancel(order_id);
    collect();
    return requested;
}

void Session::on_event(const MarketEvent& event)
{
    last_time_ = event.time;
    simulator_.on_market_event(event);
    collect();
    const bool available = simulator_.available();
    const auto& book = simulator_.book();
    observer_.on_market(event, available, available ? book.best_bid() : std::nullopt,
                        available ? book.best_ask() : std::nullopt);
    // Recordings end with a shutdown reset, so keep the last trusted bid for valuation.
    if (const auto bid = book.best_bid(); bid && available) mark_ = Mark{bid->price_atoms, event.time.ordinal};
    // Risk is judged only on a trusted current valuation; a flat account needs no price.
    std::optional<std::int64_t> equity;
    if (account_.balances().base_total == 0) equity = account_.balances().quote_total;
    else if (available && mark_ && mark_->ordinal == event.time.ordinal)
        equity = accounting::value_at(account_, mark_->price_atoms).equity_quote;
    risk_.observe(event.time.receive_elapsed_ns, equity, event.time.receive_unix_ns);
    note_risk(event.time);
    if (strategy_) decide(event.time);
}

void Session::decide(const EventTime& time)
{
    std::vector<strategy::OpenOrder> open;
    for (const auto& order : manager_.open_orders())
        open.push_back({order.order, order.filled_quantity_atoms, order.cancel_requested});
    const auto actions = strategy_->on_market({time, simulator_.available(),
        simulator_.executable_level(Side::sell), simulator_.executable_level(Side::buy),
        account_.balances(), account_.position(), risk_.buys_allowed(), risk_.sells_allowed(), std::move(open)});
    for (const auto& action : actions) {
        if (const auto* notice = std::get_if<strategy::Notice>(&action)) {
            observer_.on_notice(time, notice->text);
        } else if (const auto* cancel = std::get_if<strategy::Cancel>(&action)) {
            const bool requested = manager_.cancel(cancel->order_id);
            observer_.on_cancel(time, cancel->order_id, requested);
            collect();
        } else {
            const auto& place = std::get<strategy::Place>(action);
            observer_.on_signal(time, place);
            submit_at(time, place.order, signal_name(place.signal));
        }
    }
}

void Session::finish(bool keep_resting)
{
    // Orders still in flight cannot execute without market data; executed ones still report.
    simulator_.finish(keep_resting);
    collect();
    if (!keep_resting && manager_.in_flight() != 0) throw std::runtime_error("orders remain unresolved after the session");
}

SessionState Session::snapshot() const
{
    auto candidate = account_;
    // Settle venue reality onto the candidate ledger so even mid-latency snapshots reconcile:
    // orders still travelling to the venue have not rested, while executed fills in flight
    // back to us have already happened at the venue.
    for (const auto& unarrived : simulator_.unarrived_orders()) candidate.release(unarrived.id);
    std::map<std::int64_t, std::int64_t> extra_fees;
    for (const auto& pending_report : simulator_.unreported()) {
        for (const auto& fill : pending_report.result.fills)
            if (candidate.apply_fill(fill))
                extra_fees[fill.order_id] = amount_add(extra_fees[fill.order_id], fill.fee_quote_atoms);
        if (pending_report.result.status != OrderStatus::open) candidate.release(pending_report.result.order_id);
    }
    auto account_state = candidate.snapshot();
    account_state.last_order_id = std::max(account_state.last_order_id, manager_.last_order_id());
    account_state.last_fill_id = std::max(account_state.last_fill_id, simulator_.last_fill_id());

    std::vector<PersistedOrder> orders;
    for (auto resting : simulator_.resting_orders()) {
        resting.fee_quote_atoms = amount_add(manager_.order_fees(resting.order.id), extra_fees[resting.order.id]);
        const auto found = in_flight_.find(resting.order.id);
        const std::string signal = found != in_flight_.end() ? found->second.signal : "script";
        orders.push_back({resting, signal});
    }
    return {initial_equity_, std::move(account_state), risk_.snapshot(), std::move(orders)};
}
} // namespace tickforge::engine
