#include <tickforge/execution/order_manager.hpp>
#include <tickforge/core/amounts.hpp>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace tickforge::execution {

OrderManager::OrderManager(accounting::Account& account, Execution& execution, PaperConfig config, RiskGuard* risk)
    : account_(account), execution_(execution), config_(config), risk_(risk) { validate_config(config); }

void OrderManager::set_subledger_limits(std::string subledger, StrategyLimits limits)
{
    if (subledger.empty() || !account_.has_subledger(subledger))
        throw std::invalid_argument("limits require an existing non-empty sub-ledger");
    if (limits.max_position_quantity_atoms && *limits.max_position_quantity_atoms <= 0)
        throw std::invalid_argument("strategy max_position must be positive");
    subledger_limits_[std::move(subledger)] = limits;
}

std::int64_t OrderManager::limit_buy_reservation(const Order& order) const
{
    // Worst case for the whole quantity: every lot at the limit price with the higher
    // of the two fees. Per-fill rounding can add at most one atom of notional and one of
    // fee per lot, so that slack is reserved too. The unused part is released at the end.
    const auto& inst = config_.instrument_at(order.instrument);
    const auto step = config_.step_atoms_for(order.instrument);
    const auto notional = inst.notional_atoms(order.limit_price_atoms, order.quantity_atoms, true);
    const auto fee = amount_multiply_divide(notional, std::max(config_.fee_ppm, config_.maker_fee_ppm), 1000000, true);
    return amount_add(amount_add(notional, fee), amount_multiply(order.quantity_atoms / step, 2));
}

std::optional<OrderReport> OrderManager::submit(const Order& request, std::string_view subledger)
{
    auto order = request;
    const auto pair_bal = [&](InstrumentId id) {
        return account_.multi_asset() && id < config_.instrument_count() ? account_.pair_balances(id) : account_.balances();
    };
    const auto pair_pos = [&](InstrumentId id) {
        return account_.multi_asset() && id < config_.instrument_count() ? account_.pair_position(id) : account_.position();
    };
    const auto reject = [&](std::string reason) {
        const auto cur_b = pair_bal(order.instrument);
        OrderReport report{order, false, {order.id, OrderStatus::rejected, {}, order.quantity_atoms, std::move(reason)},
            cur_b, cur_b, pair_pos(order.instrument)};
        report.final = true;
        report.subledger = std::string(subledger);
        return report;
    };
    if (order.id <= 0 || order.id <= last_order_id_ || !submitted_.insert(order.id).second)
        return reject("invalid or duplicate order ID");
    if (!account_.has_subledger(subledger)) return reject("unknown strategy sub-ledger");
    if (order.instrument >= config_.instrument_count()) return reject("unknown order instrument");

    // Quarantine per-strategy risk before consulting the shared account-level guard, so a
    // halted or reduce-only strategy does not consume the whole account's request rate.
    const auto strat_it = subledger_limits_.find(subledger);
    if (strat_it != subledger_limits_.end() && strat_it->second.risk)
        if (auto reason = strat_it->second.risk->admit(order)) return reject("strategy " + std::move(*reason));
    if (risk_)
        if (auto reason = risk_->admit(order)) return reject(std::move(*reason));

    const auto id = order.instrument;
    const auto& inst = config_.instrument_at(id);
    const auto step = config_.step_atoms_for(id);
    const bool single_pair = config_.instrument_count() == 1;
    const bool limit = order.type == OrderType::limit;
    if (order.quantity_atoms <= 0 || order.quantity_atoms % step != 0 ||
        (order.side != Side::buy && order.side != Side::sell) ||
        (order.type != OrderType::market && !limit) ||
        (limit ? order.limit_price_atoms <= 0 || order.max_spend_quote_atoms != 0
               : order.limit_price_atoms != 0 || order.post_only ||
                 (order.side == Side::buy) != (order.max_spend_quote_atoms > 0) || order.max_spend_quote_atoms < 0))
        return reject("invalid order");
    if (limit && order.limit_price_atoms % inst.price_tick_atoms != 0)
        return reject("limit price off instrument tick");
    if (!limit && inst.market_step_atoms > 0 && order.quantity_atoms % inst.market_step_atoms != 0)
        return reject("market quantity off venue step");
    if (order.quantity_atoms < inst.min_quantity_atoms)
        return reject("below venue minimum order quantity");
    if ((single_pair && order.quantity_atoms > config_.max_order_quantity_atoms) ||
        (inst.max_quantity_atoms > 0 && order.quantity_atoms > inst.max_quantity_atoms) ||
        (!limit && inst.max_market_quantity_atoms > 0 && order.quantity_atoms > inst.max_market_quantity_atoms))
        return reject("maximum order quantity exceeded");
    if (!execution_.available_for(id)) return reject("book unavailable or stale");
    try {
        if (inst.min_notional_quote_atoms > 0) {
            if (limit) {
                if (inst.notional_atoms(order.limit_price_atoms, order.quantity_atoms, false) < inst.min_notional_quote_atoms)
                    return reject("order notional below venue minimum");
            } else if (inst.market_min_notional) {
                if (order.side == Side::buy && order.max_spend_quote_atoms < inst.min_notional_quote_atoms)
                    return reject("order notional below venue minimum");
                if (const auto top = execution_.executable_level_for(id, order.side);
                    top && inst.notional_atoms(top->price_atoms, order.quantity_atoms, false) < inst.min_notional_quote_atoms)
                    return reject("order notional below venue minimum");
            }
        }
        if (order.side == Side::buy && strat_it != subledger_limits_.end() && strat_it->second.max_position_quantity_atoms) {
            const auto held = account_.multi_asset() ? account_.pair_balances(id, subledger).base_total
                                                     : account_.subledger(subledger).balances.base_total;
            const auto pending = account_.pending_buy_quantity_for(id, subledger);
            if (amount_add(amount_add(held, pending), order.quantity_atoms) > *strat_it->second.max_position_quantity_atoms)
                return reject("maximum strategy BTC position exceeded");
        }
        if (single_pair && order.side == Side::buy && amount_add(amount_add(account_.pair_balances(id).base_total,
            account_.pending_buy_quantity_for(id)), order.quantity_atoms) > config_.max_position_quantity_atoms)
            return reject("maximum BTC position exceeded");
        // A limit buy's budget is derived from its price, so the reservation always covers it.
        if (limit && order.side == Side::buy) order.max_spend_quote_atoms = limit_buy_reservation(order);
        account_.reserve(order, subledger);
    } catch (const std::runtime_error& error) { return reject(error.what()); }
    pending_.emplace(order.id, Pending{order, pair_bal(id), 0, 0, false, std::string(subledger)});
    // If submit throws, the result is uncertain: keep the reservation and stop.
    execution_.submit(order);
    return std::nullopt;
}

bool OrderManager::cancel(std::int64_t order_id)
{
    const auto found = pending_.find(order_id);
    if (found == pending_.end() || found->second.cancel_requested) return false;
    // Cancels are never refused by risk: they only reduce exposure. The order may still
    // fill before the cancel arrives; its reports decide what actually happened.
    found->second.cancel_requested = true;
    execution_.cancel(order_id);
    return true;
}

std::size_t OrderManager::cancel_open(std::optional<Side> side, std::optional<std::string_view> subledger)
{
    std::size_t sent = 0;
    for (const auto& [id, pending] : pending_)
        if (pending.order.type == OrderType::limit && (!side || pending.order.side == *side) &&
            (!subledger || pending.subledger == *subledger) && !pending.cancel_requested)
            sent += cancel(id) ? 1 : 0;
    return sent;
}

std::vector<OpenOrder> OrderManager::open_orders(std::optional<std::string_view> subledger) const
{
    std::vector<OpenOrder> result;
    for (const auto& [id, pending] : pending_)
        if (!subledger || pending.subledger == *subledger)
            result.push_back({pending.order, pending.filled, pending.cancel_requested, pending.subledger});
    return result;
}

void OrderManager::restore(const std::vector<RestingOrderState>& orders, std::int64_t last_order_id)
{
    if (!submitted_.empty() || !pending_.empty())
        throw std::logic_error("order manager state can only be restored before submissions");
    if (last_order_id < 0) throw std::invalid_argument("invalid restored last_order_id");
    last_order_id_ = last_order_id;
    for (const auto& item : orders) {
        if (item.order.id <= 0 || item.order.id > last_order_id || item.fee_quote_atoms < 0 ||
            item.filled_quantity_atoms < 0 || !account_.has_subledger(item.subledger) ||
            amount_add(item.filled_quantity_atoms, item.remaining_quantity_atoms) != item.order.quantity_atoms)
            throw std::invalid_argument("invalid restored pending order");
        submitted_.insert(item.order.id);
        if (!pending_.emplace(item.order.id, Pending{item.order, account_.balances(), item.filled_quantity_atoms,
                item.fee_quote_atoms, false, item.subledger}).second)
            throw std::invalid_argument("duplicate restored pending order ID");
    }
}

std::int64_t OrderManager::last_order_id() const
{
    return submitted_.empty() ? last_order_id_ : std::max(last_order_id_, *submitted_.rbegin());
}

std::int64_t OrderManager::order_fees(std::int64_t order_id) const
{
    const auto found = pending_.find(order_id);
    return found == pending_.end() ? 0 : found->second.fees;
}

std::string OrderManager::order_subledger(std::int64_t order_id) const
{
    const auto found = pending_.find(order_id);
    return found == pending_.end() ? std::string{} : found->second.subledger;
}

std::vector<OrderReport> OrderManager::collect()
{
    std::vector<OrderReport> reports;
    for (auto& report : execution_.take_reports()) reports.push_back(commit(std::move(report)));
    return reports;
}

OrderReport OrderManager::commit(ExecutionReport report)
{
    auto& result = report.result;
    const auto found = pending_.find(result.order_id);
    if (found == pending_.end()) throw std::runtime_error("execution reported an unknown order; reservations retained");
    auto& pending = found->second;
    const auto order = pending.order;
    if (result.remaining_quantity_atoms < 0 || result.remaining_quantity_atoms > order.quantity_atoms)
        throw std::runtime_error("invalid execution result; reservation retained");
    auto candidate = account_;
    auto filled = pending.filled;
    auto fees = pending.fees;
    std::vector<Fill> confirmed;
    for (const auto& fill : result.fills) {
        if (fill.order_id != order.id || fill.side != order.side)
            throw std::runtime_error("execution fill belongs to another order; reservation retained");
        if (candidate.apply_fill(fill)) {
            filled = amount_add(filled, fill.quantity_atoms);
            fees = amount_add(fees, fill.fee_quote_atoms);
            confirmed.push_back(fill);
        }
    }
    // Reports carry only new fills; consistency is checked against the running total.
    const auto remaining = amount_subtract(order.quantity_atoms, filled);
    const bool resting = result.status == OrderStatus::open;
    if (remaining != result.remaining_quantity_atoms ||
        (resting && (order.type != OrderType::limit || remaining == 0)) ||
        (result.status == OrderStatus::filled && remaining != 0) ||
        (result.status == OrderStatus::partially_filled && (filled == 0 || remaining == 0)) ||
        ((result.status == OrderStatus::cancelled || result.status == OrderStatus::rejected) && filled != 0))
        throw std::runtime_error("inconsistent execution report; reservation retained");
    if (!resting) candidate.release(order.id);
    account_ = std::move(candidate);
    result.fills = std::move(confirmed);
    const auto final_b = account_.multi_asset() ? account_.pair_balances(order.instrument) : account_.balances();
    const auto final_p = account_.multi_asset() ? account_.pair_position(order.instrument) : account_.position();
    OrderReport out{order, true, std::move(result), pending.reserved, final_b, final_p,
                    report.executed_ns, report.reported_ns, report.interruption};
    out.final = !resting;
    out.filled_quantity_atoms = filled;
    out.fee_quote_atoms = fees;
    out.diagnostics = std::move(report.diagnostics);
    out.subledger = pending.subledger;
    if (resting) {
        pending.filled = filled;
        pending.fees = fees;
    } else {
        pending_.erase(found);
    }
    return out;
}
} // namespace tickforge::execution
