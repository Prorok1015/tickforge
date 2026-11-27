#include <tickforge/strategy/mean_reversion_maker.hpp>
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <algorithm>
#include <cstdlib>
#include <format>
#include <stdexcept>

namespace tickforge::strategy {
namespace {
const OpenOrder* find_open(const View& view, Side side)
{
    for (const auto& open : view.open_orders)
        if (open.order.side == side) return &open;
    return nullptr;
}
} // namespace

std::vector<Action> MeanReversionMaker::on_market(const View& view)
{
    if (view.time.ordinal <= last_ordinal_) throw std::runtime_error("strategy requires increasing event ordinals");
    last_ordinal_ = view.time.ordinal;
    now_ns_ = view.time.receive_elapsed_ns;
    std::vector<Action> actions;
    if (const auto until = cooldown_.observe(view))
        actions.push_back(Notice{std::format("stop-loss closed the position; no buys until elapsed={} ns", *until)});
    if (!quotes_usable(view)) return actions;
    update_window(view, actions);

    const auto place = [&](Order order, Signal signal) {
        order.id = next_id_;
        next_id_ = amount_add(next_id_, 1);
        cooldown_.sent(signal);
        actions.push_back(Place{order, signal});
    };
    const auto cancel = [&](const OpenOrder* open) {
        if (open && !open->cancel_requested) actions.push_back(Cancel{open->order.id});
    };
    const auto& balances = view.balances;
    const auto* buy = find_open(view, Side::buy);
    const auto* sell = find_open(view, Side::sell);
    const auto lot = [&](std::int64_t quantity) { return quantity - quantity % config_.quantity_step_atoms; };

    const auto& inst = config_.instrument;
    if (balances.base_total > 0) {
        cancel(buy); // Do not top up a partial entry.
        if (view.sells_allowed && stop_triggered(view.bid->price_atoms, balances, view.position, config_.stop_loss_ppm, inst)) {
            // Free base asset reserved by a resting take-profit ask before selling at market.
            if (sell) {
                cancel(sell);
                return actions;
            }
            const auto quantity = lot(std::min(config_.quantity_atoms, balances.available_base()));
            if (!buy && meets_venue_minimums(view.bid->price_atoms, quantity, true, inst))
                place({0, Side::sell, quantity, 0}, Signal::stop_loss);
            return actions;
        }
        if (sell || buy || !view.sells_allowed) return actions;
        const auto quantity = lot(std::min(config_.quantity_atoms, balances.available_base()));
        const auto cost = accounting::average_cost_price(balances, view.position, inst);
        if (quantity == 0 || !cost) return actions;
        const auto target = amount_multiply_divide(*cost, 1000000 + config_.take_profit_ppm, 1000000, true);
        const auto price = align_tick_up(std::max({target,
            break_even_price(quantity, balances, view.position, config_.maker_fee_ppm, inst),
            amount_add(view.bid->price_atoms, inst.price_tick_atoms)}), inst);
        if (meets_venue_minimums(price, quantity, false, inst))
            place({0, Side::sell, quantity, 0, OrderType::limit, price, true}, Signal::take_profit);
        return actions;
    }

    if (buy) {
        if (!warm() || !view.buys_allowed || cooldown_.blocks_buys(now_ns_)) {
            cancel(buy);
        } else if (config_.reprice_ppm > 0) {
            const auto desired = align_tick_down(std::min(*entry_price(), view.bid->price_atoms), inst);
            const auto drift = std::llabs(signed_subtract(desired, buy->order.limit_price_atoms));
            const auto threshold = std::max<std::int64_t>(
                inst.price_tick_atoms,
                amount_multiply_divide(buy->order.limit_price_atoms, config_.reprice_ppm, 1000000, true));
            if (drift >= threshold) cancel(buy);
        }
        return actions;
    }

    if (sell || !warm() || !view.buys_allowed || cooldown_.blocks_buys(now_ns_)) return actions;
    const auto price = align_tick_down(std::min(*entry_price(), view.bid->price_atoms), inst);
    if (!meets_venue_minimums(price, config_.quantity_atoms, false, inst)) return actions;
    const auto notional = inst.notional_atoms(price, config_.quantity_atoms, true);
    const auto maker_cost = amount_add(notional, amount_multiply_divide(notional, config_.maker_fee_ppm, 1000000, true));
    const auto worst_fee = amount_multiply_divide(notional, std::max(config_.fee_ppm, config_.maker_fee_ppm), 1000000, true);
    const auto reserve_needed = amount_add(amount_add(notional, worst_fee),
                                           amount_multiply(config_.quantity_atoms / config_.quantity_step_atoms, 2));
    if (maker_cost <= config_.buy_budget_quote_atoms && reserve_needed <= balances.available_quote())
        place({0, Side::buy, config_.quantity_atoms, 0, OrderType::limit, price, true}, Signal::buy);
    return actions;
}

} // namespace tickforge::strategy
