#include <tickforge/engine/session.hpp>
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <algorithm>
#include <stdexcept>
#include <format>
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
    case strategy::Signal::arb_leg: return "arb_leg";
    case strategy::Signal::none: break;
    }
    return "none";
}

void check_equity_conservation(const accounting::Balances& b, const accounting::Position& p,
                               std::int64_t initial_equity, const char* what)
{
    const auto conserved = signed_subtract(amount_add(b.quote_total, p.base_cost_quote), p.realized_pnl_quote);
    if (conserved != initial_equity) throw std::invalid_argument(what);
}

std::int64_t compute_initial_equity(const SessionConfig& config)
{
    if (config.home_asset.empty())
        return amount_add(config.initial_quote_atoms, config.initial_base_cost_atoms);
    std::int64_t eq = 0;
    for (const auto& [name, init] : config.initial_assets) {
        if (name == config.home_asset) eq = amount_add(eq, init.total);
        else eq = amount_add(eq, init.cost_basis_home);
    }
    return eq;
}

accounting::Account make_account(const SessionConfig& config, const SessionState* restored)
{
    if (restored) return accounting::Account::restore(restored->account, config.execution.instruments);
    if (!config.home_asset.empty())
        return accounting::Account(config.execution.instruments, config.home_asset, config.initial_assets);
    return accounting::Account(config.initial_quote_atoms, config.initial_base_atoms, config.initial_base_cost_atoms);
}
} // namespace

Session::Session(SessionConfig config, std::unique_ptr<strategy::Strategy> strategy, SessionObserver& observer,
                 const SessionState* restored)
    : config_(std::move(config)), strategy_(std::move(strategy)), observer_(observer),
      account_(make_account(config_, restored)),
      simulator_(config_.execution),
      initial_equity_(restored ? restored->initial_equity_quote : compute_initial_equity(config_)),
      risk_(config_.risk, initial_equity_), manager_(account_, simulator_, config_.execution, &risk_),
      marks_(config_.execution.instrument_count())
{
    if (!restored) return;
    if (!restored->strategy_risks.empty() || !restored->account.sub_ledgers.empty())
        throw std::invalid_argument("multi-strategy state file cannot be restored into a single-strategy run");
    restore_common(*restored);
    if (strategy_) strategy_->set_next_order_id(next_order_id_);
}

Session::Session(SessionConfig config, std::vector<StrategySlot> strategies, SessionObserver& observer,
                 const SessionState* restored)
    : config_(std::move(config)), observer_(observer),
      account_(make_account(config_, restored)),
      simulator_(config_.execution),
      initial_equity_(restored ? restored->initial_equity_quote : compute_initial_equity(config_)),
      risk_(config_.risk, initial_equity_), manager_(account_, simulator_, config_.execution, &risk_),
      marks_(config_.execution.instrument_count())
{
    if (strategies.empty()) throw std::invalid_argument("multi-strategy session requires at least one strategy");
    slots_.reserve(strategies.size());
    if (!restored) {
        for (auto& slot : strategies) {
            if (slot.id.empty() || !slot.policy) throw std::invalid_argument("strategy slot requires an ID and policy");
            std::int64_t start_eq = 0;
            if (account_.multi_asset() && !slot.initial_assets.empty()) {
                account_.allocate_assets(slot.id, slot.initial_assets);
                for (const auto& [name, init] : slot.initial_assets)
                    start_eq = amount_add(start_eq, name == account_.home_asset() ? init.total : init.cost_basis_home);
            } else {
                account_.allocate(slot.id, slot.initial_quote_atoms, slot.initial_base_atoms, slot.initial_base_cost_atoms);
                start_eq = amount_add(slot.initial_quote_atoms, slot.initial_base_cost_atoms);
            }
            slots_.push_back({slot.id, start_eq, execution::RiskGuard(slot.risk, start_eq),
                              execution::TradingState::normal, slot.max_position_quantity_atoms,
                              slot.target_instrument, std::move(slot.policy)});
        }
        for (auto& slot : slots_)
            manager_.set_subledger_limits(slot.id, {&slot.risk, slot.max_position_quantity_atoms});
        return;
    }

    if (restored->strategy_risks.size() != strategies.size() ||
        restored->account.sub_ledgers.size() != strategies.size())
        throw std::invalid_argument("restored state strategy list does not match configured strategies");

    for (std::size_t i = 0; i < strategies.size(); ++i) {
        auto& slot = strategies[i];
        const auto& saved_risk = restored->strategy_risks[i];
        if (slot.id.empty() || !slot.policy || saved_risk.id != slot.id || !account_.has_subledger(slot.id))
            throw std::invalid_argument("restored state strategy IDs do not match configured strategies");
        const auto& sub = account_.subledger(slot.id);
        check_equity_conservation(sub.balances, sub.position, saved_risk.initial_equity_quote,
                                  "restored strategy sub-ledger violates equity conservation");
        execution::RiskGuard guard(slot.risk, saved_risk.initial_equity_quote);
        guard.restore(saved_risk.risk);
        const auto state = guard.state();
        slots_.push_back({slot.id, saved_risk.initial_equity_quote, std::move(guard), state,
                          slot.max_position_quantity_atoms, slot.target_instrument, std::move(slot.policy)});
    }
    for (auto& slot : slots_)
        manager_.set_subledger_limits(slot.id, {&slot.risk, slot.max_position_quantity_atoms});
    restore_common(*restored);
    for (auto& slot : slots_) slot.policy->set_next_order_id(next_order_id_);
}

void Session::restore_common(const SessionState& restored)
{
    check_equity_conservation(account_.balances(), account_.position(), initial_equity_,
                              "restored session state violates equity conservation");
    if (restored.open_orders.size() != restored.account.open_reservations.size())
        throw std::invalid_argument("restored open orders do not match account open reservations");

    std::vector<execution::RestingOrderState> resting;
    for (std::size_t i = 0; i < restored.open_orders.size(); ++i) {
        const auto& persisted = restored.open_orders[i];
        const auto& res = restored.account.open_reservations[i];
        if (persisted.order.order.id != res.order_id || persisted.order.order.side != res.side ||
            persisted.order.order.instrument != res.instrument ||
            persisted.order.remaining_quantity_atoms != res.quantity_remaining ||
            persisted.order.budget_left_quote_atoms != res.quote_remaining ||
            persisted.order.subledger != res.subledger || persisted.signal.empty())
            throw std::invalid_argument("restored open order does not reconcile with its account reservation");
        resting.push_back(persisted.order);
        in_flight_.emplace(persisted.order.order.id, Submitted{{0, 0, 0, 0}, persisted.signal, true});
    }
    risk_.restore(restored.risk);
    risk_state_ = risk_.state();
    simulator_.restore(resting, restored.account.last_fill_id);
    manager_.restore(resting, restored.account.last_order_id);
    next_order_id_ = amount_add(restored.account.last_order_id, 1);
}

std::vector<StrategyView> Session::strategies() const
{
    std::vector<StrategyView> out;
    out.reserve(slots_.size());
    for (const auto& slot : slots_)
        out.push_back({slot.id, slot.initial_equity, account_.subledger(slot.id), slot.risk, slot.policy.get()});
    return out;
}

void Session::collect()
{
    for (const auto& report : manager_.collect()) {
        const auto found = in_flight_.find(report.order.id);
        if (found == in_flight_.end()) throw std::runtime_error("report for an order this run did not submit");
        const auto previous = active_strategy_;
        active_strategy_ = report.subledger;
        observer_.on_report(report, found->second.time, found->second.signal, !found->second.reported);
        active_strategy_ = previous;
        found->second.reported = true;
        if (report.final) in_flight_.erase(found);
    }
}

void Session::note_risk(const EventTime& time)
{
    if (risk_.state() == risk_state_) return;
    risk_state_ = risk_.state();
    // Resting orders a restrictive state forbids are withdrawn across the whole account.
    std::size_t cancelled = 0;
    if (risk_state_ == execution::TradingState::halted) cancelled = manager_.cancel_open(std::nullopt);
    else if (risk_state_ == execution::TradingState::reduce_only) cancelled = manager_.cancel_open(Side::buy);
    observer_.on_risk(time, cancelled);
    collect();
}

void Session::note_strategy_risk(SlotRuntime& slot, const EventTime& time)
{
    if (slot.risk.state() == slot.risk_state) return;
    slot.risk_state = slot.risk.state();
    // Quarantine only this strategy's forbidden resting orders; sibling strategies continue.
    std::size_t cancelled = 0;
    if (slot.risk_state == execution::TradingState::halted) cancelled = manager_.cancel_open(std::nullopt, slot.id);
    else if (slot.risk_state == execution::TradingState::reduce_only) cancelled = manager_.cancel_open(Side::buy, slot.id);
    observer_.on_strategy_risk(time, slot.id, cancelled);
    collect();
}

void Session::submit_at(const EventTime& time, const Order& order, std::string_view signal, std::string_view subledger)
{
    next_order_id_ = std::max(next_order_id_, amount_add(order.id, 1));
    observer_.on_request(time, order);
    const auto rejected = manager_.submit(order, subledger);
    for (auto& slot : slots_)
        if (slot.id == subledger) note_strategy_risk(slot, time);
    note_risk(time);
    if (rejected) {
        observer_.on_report(*rejected, time, signal, true);
    } else {
        in_flight_.emplace(order.id, Submitted{time, std::string(signal)});
        observer_.on_accepted(time, order);
    }
    collect();
}

void Session::submit(const Order& order, std::string_view signal, std::string_view subledger)
{
    if (!last_time_) throw std::runtime_error("orders need a market event first");
    active_strategy_ = subledger;
    submit_at(*last_time_, order, signal, subledger);
    active_strategy_ = {};
}

bool Session::cancel(std::int64_t order_id)
{
    const bool requested = manager_.cancel(order_id);
    collect();
    return requested;
}

std::optional<std::string> Session::control_error(const ControlCommand& command) const
{
    if (!last_time_) return "the session has no market data yet";
    const auto state = risk_.state();
    const bool killed = state == execution::TradingState::halted;
    switch (command.action) {
    case ControlAction::pause:
        if (killed) return "trading is stopped";
        if (state != execution::TradingState::normal) return "buying is already blocked";
        return std::nullopt;
    case ControlAction::resume:
        if (state != execution::TradingState::reduce_only || risk_.trigger() != execution::RiskTrigger::manual)
            return "nothing to resume: only a manual pause can be lifted";
        return std::nullopt;
    case ControlAction::kill:
        if (killed) return "trading is already stopped";
        return std::nullopt;
    case ControlAction::cancel: {
        for (const auto& open : manager_.open_orders(std::nullopt))
            if (open.order.id == command.order_id)
                return open.cancel_requested ? std::optional<std::string>("its cancel was already requested")
                                             : std::nullopt;
        return std::format("order #{} is not open", command.order_id);
    }
    case ControlAction::close: {
        if (killed) return "trading is stopped";
        if (account_.multi_asset() || !slots_.empty())
            return "closing works for one strategy on one market for now";
        if (command.instrument != 0) return "unknown market";
        if (closing_) return "the position is already being closed";
        if (account_.balances().base_total <= 0) return "no position to close";
        return std::nullopt;
    }
    }
    return "unknown command";
}

bool Session::apply_recorded(const ControlEvent& control)
{
    if (control_error(control.command)) return false;
    this->control(control);
    return true;
}

void Session::control(const ControlEvent& control)
{
    const auto& command = control.command;
    if (const auto error = control_error(command)) throw std::runtime_error("control " +
        std::string(control_name(command.action)) + ": " + *error);
    if (control.after_ordinal != last_time_->ordinal)
        throw std::runtime_error("a control command follows the last market event");
    const EventTime time{last_time_->ordinal, 0, control.receive_unix_ns, control.receive_elapsed_ns};
    observer_.on_control(time, command); // the command first, then what it causes
    switch (command.action) {
    case ControlAction::pause:
        risk_.manual(execution::TradingState::reduce_only);
        note_risk(time);
        break;
    case ControlAction::resume:
        risk_.resume_manual();
        note_risk(time);
        break;
    case ControlAction::kill:
        closing_.reset();
        risk_.manual(execution::TradingState::halted);
        note_risk(time);
        break;
    case ControlAction::cancel:
        manager_.cancel(command.order_id);
        collect();
        break;
    case ControlAction::close:
        // Our resting sells hold part of the position: withdraw them first, then sell it all.
        closing_ = command.instrument;
        advance_close();
        break;
    }
}

// A manual close: while any sell of ours on that market is open, ask to cancel it and
// wait for its final report (a cancel takes the report latency); then sell what is free
// at market. Runs after the command and after every market event's reports, so a
// replay closes at the same point.
void Session::advance_close()
{
    if (!closing_) return;
    const auto selling = [&] {
        bool any = false;
        for (const auto& open : manager_.open_orders(std::nullopt))
            any = any || (open.order.side == Side::sell && open.order.instrument == *closing_);
        return any;
    };
    for (const auto& open : manager_.open_orders(std::nullopt))
        if (open.order.side == Side::sell && open.order.instrument == *closing_ && !open.cancel_requested)
            manager_.cancel(open.order.id);
    collect(); // without a report latency the cancels are confirmed here
    if (selling()) return;
    const auto instrument = *closing_;
    closing_.reset();
    if (const auto free = account_.balances().available_base(); free > 0) {
        submit_at(*last_time_, Order{next_order_id_, Side::sell, free, 0, OrderType::market, 0, false, instrument},
                  "manual_close", {});
        // The strategy numbers its own orders: it must not reuse this one's ID.
        if (strategy_) strategy_->set_next_order_id(next_order_id_);
        for (auto& slot : slots_) slot.policy->set_next_order_id(next_order_id_);
    }
}

std::vector<std::optional<std::int64_t>> Session::mark_prices() const
{
    std::vector<std::optional<std::int64_t>> out;
    out.reserve(marks_.size());
    for (const auto& m : marks_) out.push_back(m ? std::optional<std::int64_t>(m->price_atoms) : std::nullopt);
    return out;
}

std::optional<accounting::Valuation> Session::valuation(std::string_view subledger) const
{
    if (account_.multi_asset()) return accounting::value_portfolio(account_, mark_prices(), subledger);
    const auto& b = subledger.empty() ? account_.balances() : account_.subledger(subledger).balances;
    const auto& p = subledger.empty() ? account_.position() : account_.subledger(subledger).position;
    if (const auto m = mark(0)) return accounting::value_at(b, p, m->price_atoms, config_.execution.instrument);
    if (b.base_total == 0) return accounting::Valuation{0, 0, 0, p.realized_pnl_quote, b.quote_total};
    return std::nullopt;
}

std::int64_t Session::fee_in_home_atoms(const Fill& fill) const
{
    if (!account_.multi_asset() || fill.fee_quote_atoms == 0) return fill.fee_quote_atoms;
    const auto& spec = config_.execution.instrument_at(fill.instrument);
    const auto home = account_.home_asset();
    if (spec.quote_asset == home) return fill.fee_quote_atoms;
    for (std::size_t i = 0; i < config_.execution.instrument_count(); ++i) {
        const auto id = static_cast<InstrumentId>(i);
        const auto& bridge = config_.execution.instrument_at(id);
        std::optional<std::int64_t> px;
        if (simulator_.available_for(id))
            if (const auto b = simulator_.book(id).best_bid()) px = b->price_atoms;
        if (!px && marks_[i]) px = marks_[i]->price_atoms;
        if (!px || *px <= 0) continue;
        if (bridge.base_asset == spec.quote_asset && bridge.quote_asset == home)
            return bridge.notional_atoms(*px, fill.fee_quote_atoms, false);
        if (bridge.base_asset == home && bridge.quote_asset == spec.quote_asset)
            return amount_multiply_divide(fill.fee_quote_atoms, bridge.price_scale(), *px, false);
    }
    return 0;
}

void Session::on_event(const MarketEvent& event)
{
    last_time_ = event.time;
    simulator_.on_market_event(event);
    collect();
    const auto id = event.instrument;
    const bool available = simulator_.available_for(id);
    const auto& book = simulator_.book(id);
    observer_.on_market(event, available, available ? book.best_bid() : std::nullopt,
                        available ? book.best_ask() : std::nullopt);
    // Recordings end with a shutdown reset, so keep the last trusted bid per instrument.
    if (const auto bid = book.best_bid(); bid && available) marks_[id] = Mark{bid->price_atoms, event.time.ordinal};

    if (account_.multi_asset()) {
        std::vector<std::optional<std::int64_t>> live_bids(marks_.size());
        for (std::size_t i = 0; i < marks_.size(); ++i) {
            const auto inst_id = static_cast<InstrumentId>(i);
            if (simulator_.available_for(inst_id))
                if (const auto b = simulator_.book(inst_id).best_bid()) live_bids[i] = b->price_atoms;
        }
        for (auto& slot : slots_) {
            const auto val = accounting::value_portfolio(account_, live_bids, slot.id);
            slot.risk.observe(event.time.receive_elapsed_ns, val ? std::optional(val->equity_quote) : std::nullopt,
                              event.time.receive_unix_ns);
            note_strategy_risk(slot, event.time);
        }
        const auto acc_val = accounting::value_portfolio(account_, live_bids);
        risk_.observe(event.time.receive_elapsed_ns, acc_val ? std::optional(acc_val->equity_quote) : std::nullopt,
                      event.time.receive_unix_ns);
        note_risk(event.time);
    } else {
        const bool fresh_mark = available && marks_[0] && marks_[0]->ordinal == event.time.ordinal;
        for (auto& slot : slots_) {
            const auto& sub = account_.subledger(slot.id);
            std::optional<std::int64_t> sub_eq;
            if (sub.balances.base_total == 0) sub_eq = sub.balances.quote_total;
            else if (fresh_mark) sub_eq = accounting::value_at(sub.balances, sub.position, marks_[0]->price_atoms,
                                                               config_.execution.instrument).equity_quote;
            slot.risk.observe(event.time.receive_elapsed_ns, sub_eq, event.time.receive_unix_ns);
            note_strategy_risk(slot, event.time);
        }
        std::optional<std::int64_t> equity;
        if (account_.balances().base_total == 0) equity = account_.balances().quote_total;
        else if (fresh_mark) equity = accounting::value_at(account_, marks_[0]->price_atoms,
                                                           config_.execution.instrument).equity_quote;
        risk_.observe(event.time.receive_elapsed_ns, equity, event.time.receive_unix_ns);
        note_risk(event.time);
    }
    advance_close();
    if (strategy_ || !slots_.empty()) decide(event);
}

void Session::decide_one(const MarketEvent& event, strategy::Strategy& policy, std::string_view subledger,
                         std::optional<InstrumentId> target_inst,
                         bool buys_allowed, bool sells_allowed, bool assign_account_id)
{
    const auto& time = event.time;
    const std::size_t n_inst = config_.execution.instrument_count();
    if (n_inst > 1 && target_inst && event.instrument != *target_inst) return;

    const InstrumentId view_inst = target_inst.value_or(0);
    const bool multi_pair_policy = n_inst > 1 && !target_inst;
    const std::size_t max_steps = multi_pair_policy ? 4U : 1U;

    for (std::size_t step = 0; step < max_steps; ++step) {
        std::vector<strategy::OpenOrder> open;
        const auto filter = subledger.empty() ? std::nullopt : std::optional<std::string_view>(subledger);
        for (const auto& order : manager_.open_orders(filter))
            if (!target_inst || order.order.instrument == *target_inst)
                open.push_back({order.order, order.filled_quantity_atoms, order.cancel_requested});

        std::vector<strategy::InstrumentQuote> markets;
        if (n_inst > 1) {
            markets.reserve(n_inst);
            for (std::size_t i = 0; i < n_inst; ++i) {
                const auto k = static_cast<InstrumentId>(i);
                markets.push_back({k, config_.execution.instrument_at(k), simulator_.available_for(k),
                                   simulator_.executable_level_for(k, Side::sell),
                                   simulator_.executable_level_for(k, Side::buy)});
            }
        }
        const auto pair_b = account_.multi_asset() ? account_.pair_balances(view_inst, subledger)
            : (subledger.empty() ? account_.balances() : account_.subledger(subledger).balances);
        const auto pair_p = account_.multi_asset() ? account_.pair_position(view_inst, subledger)
            : (subledger.empty() ? account_.position() : account_.subledger(subledger).position);
        const auto assets_map = account_.multi_asset()
            ? (subledger.empty() ? account_.assets() : account_.subledger(subledger).assets)
            : std::map<std::string, accounting::AssetHolding, std::less<>>{};

        strategy::View view{time, simulator_.available_for(view_inst),
            simulator_.executable_level_for(view_inst, Side::sell),
            simulator_.executable_level_for(view_inst, Side::buy),
            pair_b, pair_p, buys_allowed, sells_allowed, std::move(open),
            event.instrument, std::move(markets), assets_map};

        auto effective_time = time;
        if (step > 0) {
            // Keep policy ordinal strictly advancing across immediate multi-leg steps on one event.
            // No market data changed; only confirmed balances from the just-filled leg updated.
            effective_time.ordinal = time.ordinal * 1000 + static_cast<std::int64_t>(step);
            view.time = effective_time;
        }
        if (step == 0 && multi_pair_policy) view.time.ordinal = time.ordinal * 1000;

        const auto actions = policy.on_market(view);
        if (actions.empty()) break;
        bool placed_arb_leg = false;
        active_strategy_ = subledger;
        for (const auto& action : actions) {
            if (const auto* notice = std::get_if<strategy::Notice>(&action)) {
                observer_.on_notice(time, notice->text);
            } else if (const auto* cancel_req = std::get_if<strategy::Cancel>(&action)) {
                const bool allowed = subledger.empty() || manager_.order_subledger(cancel_req->order_id) == subledger;
                const bool requested = allowed && manager_.cancel(cancel_req->order_id);
                observer_.on_cancel(time, cancel_req->order_id, requested);
                collect();
            } else {
                auto place = std::get<strategy::Place>(action);
                if (target_inst) place.order.instrument = *target_inst;
                if (assign_account_id) {
                    place.order.id = next_order_id_;
                    next_order_id_ = amount_add(next_order_id_, 1);
                    policy.set_next_order_id(next_order_id_);
                }
                observer_.on_signal(time, place);
                submit_at(time, place.order, signal_name(place.signal), subledger);
                if (place.signal == strategy::Signal::arb_leg) placed_arb_leg = true;
            }
        }
        active_strategy_ = {};
        if (!placed_arb_leg || !manager_.open_orders(filter).empty()) break;
        // Re-check risk permissions before any follow-up leg on the same event.
        buys_allowed = risk_.buys_allowed();
        sells_allowed = risk_.sells_allowed();
        for (const auto& s : slots_)
            if (s.id == subledger) {
                buys_allowed = buys_allowed && s.risk.buys_allowed();
                sells_allowed = sells_allowed && s.risk.sells_allowed();
            }
    }
}

void Session::decide(const MarketEvent& event)
{
    if (strategy_) {
        const auto target = config_.execution.instrument_count() == 1
            ? std::optional<InstrumentId>(0) : config_.strategy_instrument;
        decide_one(event, *strategy_, {}, target,
                   risk_.buys_allowed(), risk_.sells_allowed(), false);
        return;
    }
    for (auto& slot : slots_) {
        const auto target = config_.execution.instrument_count() == 1
            ? std::optional<InstrumentId>(0) : slot.target_instrument;
        decide_one(event, *slot.policy, slot.id, target,
                   risk_.buys_allowed() && slot.risk.buys_allowed(),
                   risk_.sells_allowed() && slot.risk.sells_allowed(), true);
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
        resting.subledger = manager_.order_subledger(resting.order.id);
        const auto found = in_flight_.find(resting.order.id);
        const std::string signal = found != in_flight_.end() ? found->second.signal : "script";
        orders.push_back({resting, signal});
    }
    std::vector<PersistedStrategyRisk> strategy_risks;
    strategy_risks.reserve(slots_.size());
    for (const auto& slot : slots_)
        strategy_risks.push_back({slot.id, slot.initial_equity, slot.risk.snapshot()});
    return {initial_equity_, std::move(account_state), risk_.snapshot(), std::move(orders), std::move(strategy_risks)};
}
} // namespace tickforge::engine
