#include <tickforge/execution/simulator.hpp>
#include <tickforge/core/amounts.hpp>
#include <algorithm>
#include <format>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tickforge::execution {
namespace {
std::int64_t notional(const InstrumentSpec& spec, Side side, std::int64_t price, std::int64_t quantity)
{
    return spec.notional_atoms(price, quantity, side == Side::buy);
}
std::int64_t fee(std::int64_t quote, std::int64_t ppm)
{
    return amount_multiply_divide(quote, ppm, 1000000, true);
}
}

std::string_view queue_model_name(QueueModel model)
{
    switch (model) {
    case QueueModel::conservative: return "conservative";
    case QueueModel::proportional: return "proportional";
    case QueueModel::trade_through: return "trade_through";
    }
    return "unknown";
}

std::string_view stp_name(SelfTradePrevention mode)
{
    switch (mode) {
    case SelfTradePrevention::cancel_taker: return "cancel_taker";
    case SelfTradePrevention::cancel_maker: return "cancel_maker";
    case SelfTradePrevention::cancel_both: return "cancel_both";
    }
    return "unknown";
}

std::string_view source_name(FillSource source)
{
    switch (source) {
    case FillSource::take: return "take";
    case FillSource::trade_through: return "trade_through";
    case FillSource::book_cross: return "book_cross";
    case FillSource::queue: return "queue";
    }
    return "unknown";
}

const InstrumentSpec& PaperConfig::instrument_at(InstrumentId id) const
{
    if (instruments.empty()) {
        if (id != 0) throw std::out_of_range("instrument ID out of range in single-instrument config");
        return instrument;
    }
    return instruments.at(id);
}

std::int64_t PaperConfig::step_atoms_for(InstrumentId id) const
{
    if (instruments.size() <= 1 && id == 0) return quantity_step_atoms;
    return instrument_at(id).quantity_step_atoms;
}

void validate_config(const PaperConfig& config)
{
    validate_instrument(config.instrument);
    for (const auto& inst : config.instruments) validate_instrument(inst);
    const auto& inst0 = config.instruments.empty() ? config.instrument : config.instruments.front();
    if (config.fee_ppm < 0 || config.fee_ppm > 1000000 || config.maker_fee_ppm < 0 || config.maker_fee_ppm > 1000000 ||
        config.quantity_step_atoms <= 0 || config.quantity_step_atoms % inst0.quantity_step_atoms != 0 ||
        config.max_order_quantity_atoms <= 0 ||
        config.max_position_quantity_atoms <= 0 || config.stale_after_ns < 0 ||
        config.order_latency_ns < 0 || config.report_latency_ns < 0 ||
        queue_model_name(config.queue_model) == "unknown" ||
        stp_name(config.stp) == "unknown")
        throw std::invalid_argument("invalid paper trading configuration");
}

Simulator::Simulator(PaperConfig config) : config_(std::move(config)), books_(config_.instrument_count())
{
    validate_config(config_);
}

void Simulator::on_market_event(const MarketEvent& event)
{
    if (ordinal_ == std::numeric_limits<std::int64_t>::max() || event.time.ordinal != ordinal_ + 1 ||
        event.time.receive_elapsed_ns < now_ns_ || event.instrument >= books_.size())
        throw std::runtime_error("invalid simulator event order/time");
    if (finished_) throw std::runtime_error("simulator already finished");
    // The book still shows every event up to the due time: act before applying this one.
    run_due(event.time.receive_elapsed_ns);
    ordinal_ = event.time.ordinal;
    now_ns_ = event.time.receive_elapsed_ns;
    const auto id = event.instrument;
    auto& b = books_[id];
    std::visit([&](const auto& data) {
        using T = std::decay_t<decltype(data)>;
        if constexpr (std::is_same_v<T, Trade>) {
            note_trade_id(b, data);
            match_trade(id, data, now_ns_);
        } else {
            const auto result = b.tracker.apply(data);
            if constexpr (std::is_same_v<T, BookSnapshot> || std::is_same_v<T, BookReset>) {
                b.consumed_bids.clear(); b.consumed_asks.clear();
            }
            if (b.synchronized && !b.tracker.view().synchronized()) b.last_gap_ns = now_ns_;
            const bool resynchronized = !b.synchronized && b.tracker.view().synchronized();
            b.synchronized = b.tracker.view().synchronized();
            // Resting orders live on through a feed outage, as they would at the venue, but
            // our queue estimate did not: trades during the gap are unknown. Assume the
            // worst place, behind everything now visible; match_book below still fills
            // orders the new book has crossed.
            if (resynchronized)
                for (auto& resting : resting_) {
                    if (resting.order.instrument != id) continue;
                    const auto visible = level_size(id, resting.order.side, resting.order.limit_price_atoms);
                    resting.queue_ahead = visible;
                    resting.expected_level = visible;
                    if (resting.restored_without_book) {
                        resting.entry_queue = visible;
                        resting.restored_without_book = false;
                    }
                }
            if (!b.synchronized) {
                b.consumed_bids.clear(); b.consumed_asks.clear();
                b.last_fresh_ns.reset();
            } else if (result == BookResult::applied || result == BookResult::snapshot) {
                b.last_fresh_ns = now_ns_;
                if constexpr (std::is_same_v<T, BookUpdate>) {
                    // Only explicit absolute-size updates replenish virtual liquidity.
                    for (const auto& level : data.bids) b.consumed_bids.erase(level.price_atoms);
                    for (const auto& level : data.asks) b.consumed_asks.erase(level.price_atoms);
                }
                match_book(id, now_ns_);
            }
        }
    }, event.data);
}

void Simulator::note_trade_id(BookState& b, const Trade& trade)
{
    // Unknown IDs (older formats) cannot reveal gaps.
    if (trade.trade_id == 0) return;
    if (b.last_trade_id && trade.trade_id != *b.last_trade_id + 1) b.last_gap_ns = now_ns_;
    b.last_trade_id = trade.trade_id;
}

std::vector<FillDiagnostic> Simulator::diagnose(InstrumentId id, const std::vector<Fill>& fills, FillSource source,
                                                std::int64_t time, const Resting* resting) const
{
    // Our share of the level when the market reached it: what rested before these fills
    // against the size still visible at our price (the book does not yet show the fill).
    std::int64_t share = 0;
    if (resting) {
        auto before = resting->remaining;
        for (const auto& fill : fills) before = amount_add(before, fill.quantity_atoms);
        const auto level = level_size(id, resting->order.side, resting->order.limit_price_atoms);
        share = amount_fraction(1000000, before, amount_add(level, before), false);
    }
    const auto& gap = books_.at(id).last_gap_ns;
    std::vector<FillDiagnostic> notes;
    for (const auto& fill : fills)
        notes.push_back({fill.id, source, resting ? resting->entry_queue : 0, share,
                         gap ? std::optional(time - *gap) : std::nullopt});
    return notes;
}

bool Simulator::available() const { return available_for(0); }

bool Simulator::available_for(InstrumentId id) const { return available_at(id, now_ns_); }

bool Simulator::available_at(InstrumentId id, std::int64_t time) const
{
    if (id >= books_.size()) return false;
    const auto& b = books_[id];
    return b.tracker.view().synchronized() && b.last_fresh_ns && time - *b.last_fresh_ns <= config_.stale_after_ns;
}

void Simulator::submit(const Order& order)
{
    if (finished_) throw std::runtime_error("simulator already finished");
    if (config_.order_latency_ns == 0) arrive(order, now_ns_);
    else in_flight_.push_back({order, amount_add(now_ns_, config_.order_latency_ns)});
}

void Simulator::cancel(std::int64_t order_id)
{
    if (finished_) throw std::runtime_error("simulator already finished");
    if (config_.order_latency_ns == 0) cancel_resting(order_id, now_ns_, Interruption::none);
    else in_flight_.push_back({order_id, amount_add(now_ns_, config_.order_latency_ns)});
}

void Simulator::run_due(std::int64_t before_ns)
{
    while (!in_flight_.empty() && in_flight_.front().due_ns < before_ns) {
        const auto action = in_flight_.front();
        in_flight_.pop_front();
        if (const auto* order = std::get_if<Order>(&action.what)) arrive(*order, action.due_ns);
        else cancel_resting(std::get<std::int64_t>(action.what), action.due_ns, Interruption::none);
    }
}

void Simulator::report(ExecutionResult result, std::int64_t time, Interruption why, std::vector<FillDiagnostic> diagnostics)
{
    reports_.push_back({std::move(result), time, amount_add(time, config_.report_latency_ns), why, std::move(diagnostics)});
}

void Simulator::interrupt(const Order& order, std::int64_t time, Interruption why)
{
    const auto reason = why == Interruption::no_trusted_book ? "no trusted book at execution time; order cancelled"
        : why == Interruption::self_trade ? "self-trade prevented; incoming order cancelled"
                                          : "market data ended before execution; order cancelled";
    report({order.id, OrderStatus::cancelled, {}, order.quantity_atoms, reason}, time, why);
}

void Simulator::arrive(const Order& order, std::int64_t time)
{
    const auto id = order.instrument;
    if (!available_at(id, time)) return interrupt(order, time, Interruption::no_trusted_book);
    if (order.type == OrderType::market) {
        Interruption interrupted = Interruption::none;
        auto result = take(order, time, std::nullopt, &interrupted);
        auto notes = diagnose(id, result.fills, FillSource::take, time, nullptr);
        return report(std::move(result), time, interrupted, std::move(notes));
    }
    const auto limit = order.limit_price_atoms;
    if (limit <= 0) return report({order.id, OrderStatus::rejected, {}, order.quantity_atoms, "invalid limit price"}, time);
    const auto opposite = executable_level_for(id, order.side);
    const bool crosses = opposite &&
        (order.side == Side::buy ? opposite->price_atoms <= limit : opposite->price_atoms >= limit);
    if (crosses && order.post_only)
        return report({order.id, OrderStatus::rejected, {}, order.quantity_atoms,
                       "post-only limit order would cross the spread"}, time);

    const auto crosses_resting = [&](const Resting& r) {
        return r.order.instrument == id && r.order.side != order.side &&
               (order.side == Side::buy ? r.order.limit_price_atoms <= limit : r.order.limit_price_atoms >= limit);
    };
    const bool hits_own = std::any_of(resting_.begin(), resting_.end(), crosses_resting);
    if (order.post_only && hits_own) {
        if (config_.stp == SelfTradePrevention::cancel_maker || config_.stp == SelfTradePrevention::cancel_both) {
            std::vector<std::int64_t> ids;
            for (const auto& r : resting_)
                if (crosses_resting(r)) ids.push_back(r.order.id);
            for (const auto rid : ids) cancel_resting(rid, time, Interruption::self_trade);
        }
        if (config_.stp == SelfTradePrevention::cancel_taker || config_.stp == SelfTradePrevention::cancel_both)
            return interrupt(order, time, Interruption::self_trade);
    }

    // The crossing part takes liquidity like a market order (including STP against our
    // own resting orders), but never beyond the limit.
    Interruption interrupted = Interruption::none;
    auto result = (crosses || (!order.post_only && hits_own))
        ? take(order, time, limit, &interrupted)
        : ExecutionResult{order.id, OrderStatus::open, {}, order.quantity_atoms, ""};
    auto notes = diagnose(id, result.fills, FillSource::take, time, nullptr);
    if (interrupted != Interruption::none || result.status == OrderStatus::rejected || result.remaining_quantity_atoms == 0)
        return report(std::move(result), time, interrupted, std::move(notes));
    std::int64_t spent = 0;
    for (const auto& fill : result.fills) spent = amount_add(spent, amount_add(fill.quote_atoms, fill.fee_quote_atoms));
    // We join the back of the queue: everything already visible at our price is ahead.
    const auto ahead = level_size(id, order.side, limit);
    resting_.push_back({order, result.remaining_quantity_atoms, ahead,
                        order.side == Side::buy ? amount_subtract(order.max_spend_quote_atoms, spent) : 0,
                        !result.fills.empty(), ahead, ahead});
    result.status = OrderStatus::open;
    result.reason = std::format("resting; {} atoms ahead in queue", ahead);
    report(std::move(result), time, Interruption::none, std::move(notes));
}

std::int64_t Simulator::level_size(InstrumentId id, Side side, std::int64_t price) const
{
    return side == Side::buy ? book(id).bid_size(price) : book(id).ask_size(price);
}

std::optional<std::int64_t> Simulator::queue_ahead(std::int64_t order_id) const
{
    for (const auto& resting : resting_)
        if (resting.order.id == order_id) return resting.queue_ahead;
    return std::nullopt;
}

void Simulator::fill_resting(Resting& resting, std::int64_t quantity, std::vector<Fill>& fills)
{
    const auto step = config_.step_atoms_for(resting.order.instrument);
    const auto& spec = config_.instrument_at(resting.order.instrument);
    const auto lots = std::min(quantity, resting.remaining) / step;
    if (lots == 0) return;
    const auto size = amount_multiply(lots, step);
    const auto& order = resting.order;
    // A maker fill happens at our resting price, not at the aggressor's price.
    const auto quote = notional(spec, order.side, order.limit_price_atoms, size);
    const auto commission = fee(quote, config_.maker_fee_ppm);
    if (order.side == Side::buy) {
        const auto cost = amount_add(quote, commission);
        if (cost > resting.budget_left) throw std::logic_error("limit buy reservation does not cover a maker fill");
        resting.budget_left -= cost;
    }
    fills.push_back({next_fill_id_, order.id, order.side, order.limit_price_atoms, size, quote, commission,
                     Liquidity::maker, order.instrument});
    next_fill_id_ = amount_add(next_fill_id_, 1);
    resting.remaining -= size;
    resting.filled_any = true;
}

void Simulator::report_fills(Resting& resting, std::vector<Fill> fills, std::int64_t time, std::string_view done,
                             FillSource source)
{
    if (fills.empty()) return;
    const auto filled = resting.remaining == 0;
    auto notes = diagnose(resting.order.instrument, fills, source, time, &resting);
    report({resting.order.id, filled ? OrderStatus::filled : OrderStatus::open, std::move(fills), resting.remaining,
            filled ? std::string(done) : "partially filled; still resting"}, time, Interruption::none, std::move(notes));
}

void Simulator::match_trade(InstrumentId id, const Trade& trade, std::int64_t time)
{
    // Our fills at one price within one trade are shared in arrival order.
    std::map<std::pair<Side, std::int64_t>, std::int64_t> given;
    for (auto& resting : resting_) {
        if (resting.order.instrument != id) continue;
        const auto& order = resting.order;
        const auto price = order.limit_price_atoms;
        const bool buy = order.side == Side::buy;
        std::vector<Fill> fills;
        auto source = FillSource::trade_through;
        // A trade at a worse price than ours means the market traded through our level:
        // by price priority we would have been filled first. Valid for any aggressor.
        if (buy ? trade.price_atoms < price : trade.price_atoms > price) {
            fill_resting(resting, resting.remaining, fills);
        } else if (trade.price_atoms == price && trade.aggressor == (buy ? Aggressor::sell : Aggressor::buy)) {
            // Track traded size so the next L2 book update does not count this trade as a cancellation.
            resting.expected_level = std::max<std::int64_t>(0, resting.expected_level - trade.quantity_atoms);
            if (config_.queue_model != QueueModel::trade_through) {
                // The trade first consumes the queue ahead of us, then reaches us.
                source = FillSource::queue;
                const auto consumed = std::min(trade.quantity_atoms, resting.queue_ahead);
                resting.queue_ahead -= consumed;
                auto& shared = given[{order.side, price}];
                const auto reaching = std::max<std::int64_t>(0, trade.quantity_atoms - consumed - shared);
                const auto before = resting.remaining;
                fill_resting(resting, reaching, fills);
                shared += before - resting.remaining;
            }
        }
        report_fills(resting, std::move(fills), time, "filled", source);
    }
    std::erase_if(resting_, [](const Resting& resting) { return resting.remaining == 0; });
}

void Simulator::match_book(InstrumentId id, std::int64_t time)
{
    auto& b = books_.at(id);
    for (auto& resting : resting_) {
        if (resting.order.instrument != id) continue;
        const auto& order = resting.order;
        const auto price = order.limit_price_atoms;
        const bool buy = order.side == Side::buy;
        // A level only shrinks by trades or cancellations; trades were already counted in
        // expected_level. In conservative mode cancellations are behind us unless the whole
        // level falls below queue_ahead; in proportional mode cancellations scale queue_ahead.
        const auto current_level = level_size(id, order.side, price);
        if (config_.queue_model == QueueModel::proportional && current_level < resting.expected_level)
            // amount_fraction accepts any denominator: real levels exceed 1e9 atoms (10 BTC).
            resting.queue_ahead = amount_fraction(resting.queue_ahead, current_level, resting.expected_level, true);
        resting.queue_ahead = std::min(resting.queue_ahead, current_level);
        resting.expected_level = current_level;
        // The other side now offers our price or better: in reality those orders would
        // have traded with our resting order first, at our price.
        const auto opposite = executable_level_for(id, order.side);
        if (!opposite || (buy ? opposite->price_atoms > price : opposite->price_atoms < price)) continue;
        auto& consumed = buy ? b.consumed_asks : b.consumed_bids;
        std::vector<Fill> fills;
        for (const auto& level : buy ? book(id).ask_depth() : book(id).bid_depth()) {
            if (resting.remaining == 0 || (buy ? level.price_atoms > price : level.price_atoms < price)) break;
            auto& used = consumed[level.price_atoms];
            const auto before = resting.remaining;
            fill_resting(resting, level.quantity_atoms > used ? level.quantity_atoms - used : 0, fills);
            used = amount_add(used, before - resting.remaining);
        }
        report_fills(resting, std::move(fills), time, "filled by a crossing book", FillSource::book_cross);
    }
    std::erase_if(resting_, [](const Resting& resting) { return resting.remaining == 0; });
}

void Simulator::cancel_resting(std::int64_t order_id, std::int64_t time, Interruption why)
{
    const auto found = std::find_if(resting_.begin(), resting_.end(),
        [&](const Resting& resting) { return resting.order.id == order_id; });
    if (found == resting_.end()) return; // Too late (already filled) or unknown: nothing to cancel.
    const auto reason = why == Interruption::session_ended ? "market data ended; resting order cancelled"
        : why == Interruption::self_trade ? "self-trade prevented; resting order cancelled"
                                          : "cancelled by request";
    report({order_id, found->filled_any ? OrderStatus::partially_filled : OrderStatus::cancelled, {},
            found->remaining, reason}, time, why);
    resting_.erase(found);
}

std::vector<ExecutionReport> Simulator::take_reports()
{
    // Reports are produced in execution order with a fixed delay, so they are sorted by report time.
    const auto ready = finished_ ? reports_.end() : std::find_if(reports_.begin(), reports_.end(),
        [&](const ExecutionReport& report) { return report.reported_ns > now_ns_; });
    std::vector<ExecutionReport> result(std::make_move_iterator(reports_.begin()), std::make_move_iterator(ready));
    reports_.erase(reports_.begin(), ready);
    return result;
}

void Simulator::finish(bool keep_resting)
{
    for (const auto& action : in_flight_)
        if (const auto* order = std::get_if<Order>(&action.what)) interrupt(*order, now_ns_, Interruption::session_ended);
        else if (keep_resting) cancel_resting(std::get<std::int64_t>(action.what), now_ns_, Interruption::none);
    in_flight_.clear();
    if (!keep_resting)
        while (!resting_.empty()) cancel_resting(resting_.front().order.id, now_ns_, Interruption::session_ended);
    finished_ = true;
}

void Simulator::restore(const std::vector<RestingOrderState>& orders, std::int64_t last_fill_id)
{
    if (ordinal_ != 0 || finished_ || !resting_.empty() || !in_flight_.empty() || !reports_.empty())
        throw std::logic_error("simulator state can only be restored before market events");
    if (last_fill_id < 0) throw std::invalid_argument("invalid restored last_fill_id");
    next_fill_id_ = amount_add(last_fill_id, 1);
    for (const auto& item : orders) {
        const auto& order = item.order;
        if (order.instrument >= books_.size()) throw std::invalid_argument("invalid restored resting order instrument");
        const auto step = config_.step_atoms_for(order.instrument);
        if (order.id <= 0 || order.type != OrderType::limit || order.limit_price_atoms <= 0 ||
            order.quantity_atoms <= 0 || order.quantity_atoms % step != 0 ||
            item.remaining_quantity_atoms <= 0 || item.remaining_quantity_atoms > order.quantity_atoms ||
            item.remaining_quantity_atoms % step != 0 ||
            item.filled_quantity_atoms != order.quantity_atoms - item.remaining_quantity_atoms ||
            (order.side == Side::buy ? item.budget_left_quote_atoms <= 0 : item.budget_left_quote_atoms != 0))
            throw std::invalid_argument("invalid restored resting limit order");
        resting_.push_back({order, item.remaining_quantity_atoms, 0, item.budget_left_quote_atoms,
                            item.filled_quantity_atoms > 0, 0, 0, true});
    }
}

std::vector<RestingOrderState> Simulator::resting_orders() const
{
    std::vector<RestingOrderState> result;
    for (const auto& r : resting_)
        result.push_back({r.order, r.remaining, r.budget_left, amount_subtract(r.order.quantity_atoms, r.remaining), 0});
    return result;
}

std::vector<Order> Simulator::unarrived_orders() const
{
    std::vector<Order> result;
    for (const auto& action : in_flight_)
        if (const auto* order = std::get_if<Order>(&action.what)) result.push_back(*order);
    return result;
}

std::optional<Level> Simulator::executable_level(Side side) const { return executable_level_for(0, side); }

std::optional<Level> Simulator::executable_level_for(InstrumentId id, Side side) const
{
    if (id >= books_.size()) return std::nullopt;
    const auto& b = books_[id];
    const auto& consumed = side == Side::buy ? b.consumed_asks : b.consumed_bids;
    // Common case: nothing consumed on this side, so the book's best level is exact.
    if (consumed.empty()) return side == Side::buy ? book(id).best_ask() : book(id).best_bid();
    for (const auto& level : side == Side::buy ? book(id).ask_depth() : book(id).bid_depth()) {
        const auto found = consumed.find(level.price_atoms);
        const auto used = found == consumed.end() ? 0 : found->second;
        if (level.quantity_atoms > used) return Level{level.price_atoms, level.quantity_atoms - used};
    }
    return std::nullopt;
}

ExecutionResult Simulator::execute(const Order& order) { return take(order, now_ns_, std::nullopt); }

ExecutionResult Simulator::take(const Order& order, std::int64_t time, std::optional<std::int64_t> price_cap,
                                Interruption* interrupted)
{
    if (interrupted) *interrupted = Interruption::none;
    ExecutionResult result{order.id, OrderStatus::rejected, {}, order.quantity_atoms, ""};
    const auto id = order.instrument;
    if (id >= books_.size()) { result.reason = "invalid order"; return result; }
    const auto step = config_.step_atoms_for(id);
    const auto& spec = config_.instrument_at(id);
    if (order.id <= 0 || order.quantity_atoms <= 0 || order.quantity_atoms % step != 0 ||
        (order.side != Side::buy && order.side != Side::sell) ||
        (order.type == OrderType::market && order.side == Side::buy && order.max_spend_quote_atoms <= 0) ||
        (order.side == Side::sell && order.max_spend_quote_atoms != 0)) {
        result.reason = "invalid order";
        return result;
    }
    if (!available_at(id, time)) { result.reason = "book unavailable or stale"; return result; }
    auto& b = books_[id];
    const bool buy = order.side == Side::buy;
    const auto levels = buy ? book(id).ask_depth() : book(id).bid_depth();
    auto consumed = buy ? b.consumed_asks : b.consumed_bids;
    auto next_id = next_fill_id_;
    // Limit buys derive their reservation inside OrderManager; when simulator is called directly
    // in unit tests with max_spend_quote_atoms == 0 on a crossing limit buy, cap only by quantity.
    const bool track_budget = buy && order.max_spend_quote_atoms > 0;
    auto budget = order.max_spend_quote_atoms;
    bool budget_limited = false;
    bool stp_stopped = false;

    const auto better = [&](std::int64_t a, std::int64_t p2) { return buy ? a < p2 : a > p2; };
    const auto within_cap = [&](std::int64_t p) { return !price_cap || (buy ? p <= *price_cap : p >= *price_cap); };
    const auto affordable_lots = [&](std::int64_t price, std::int64_t max_lots) {
        if (!track_budget) return max_lots;
        std::int64_t low = 0, high = max_lots;
        while (low < high) {
            const auto middle = low + (high - low) / 2 + 1;
            bool ok = false;
            try {
                const auto quote = notional(spec, order.side, price, amount_multiply(middle, step));
                ok = amount_add(quote, fee(quote, config_.fee_ppm)) <= budget;
            } catch (const std::overflow_error&) {}
            if (ok) low = middle;
            else high = middle - 1;
        }
        return low;
    };

    const auto take_from_level = [&](std::int64_t price, std::int64_t level_qty, std::optional<std::int64_t> max_stranger_qty) {
        const auto found = consumed.find(price);
        const auto used = found == consumed.end() ? 0 : found->second;
        auto available_quantity = level_qty > used ? level_qty - used : 0;
        if (max_stranger_qty) available_quantity = std::min(available_quantity, *max_stranger_qty);
        auto lots = std::min(available_quantity, result.remaining_quantity_atoms) / step;
        if (track_budget) {
            const auto afford = affordable_lots(price, lots);
            if (afford < lots) budget_limited = true;
            lots = afford;
        }
        if (lots == 0) return std::int64_t{0};
        const auto quantity = amount_multiply(lots, step);
        const auto quote = notional(spec, order.side, price, quantity);
        const auto commission = fee(quote, config_.fee_ppm);
        const auto fill_id = next_id;
        next_id = amount_add(next_id, 1);
        result.fills.push_back({fill_id, order.id, order.side, price, quantity, quote, commission,
                                Liquidity::taker, order.instrument});
        result.remaining_quantity_atoms -= quantity;
        if (track_budget) budget = amount_subtract(budget, amount_add(quote, commission));
        consumed[price] = amount_add(used, quantity);
        for (auto& r : resting_) {
            if (r.order.instrument == id && r.order.side != order.side && r.order.limit_price_atoms == price) {
                r.queue_ahead = std::max<std::int64_t>(0, r.queue_ahead - quantity);
                r.expected_level = std::max<std::int64_t>(0, r.expected_level - quantity);
            }
        }
        return quantity;
    };

    std::size_t level_idx = 0;
    while (result.remaining_quantity_atoms > 0 && !budget_limited) {
        // Find the earliest opposite resting order of this account on this instrument within price_cap.
        const Resting* barrier = nullptr;
        for (const auto& r : resting_) {
            if (r.order.instrument != id || r.order.side == order.side || !within_cap(r.order.limit_price_atoms)) continue;
            if (!barrier || better(r.order.limit_price_atoms, barrier->order.limit_price_atoms)) barrier = &r;
        }

        // Consume visible levels strictly better than the barrier (or all within cap if none).
        while (level_idx < levels.size() && result.remaining_quantity_atoms > 0 && !budget_limited) {
            const auto& level = levels[level_idx];
            if (!within_cap(level.price_atoms)) { level_idx = levels.size(); break; }
            if (barrier && !better(level.price_atoms, barrier->order.limit_price_atoms)) break;
            take_from_level(level.price_atoms, level.quantity_atoms, std::nullopt);
            ++level_idx;
        }
        if (!barrier || result.remaining_quantity_atoms == 0 || budget_limited) break;

        // At the barrier's own price, strangers ahead of our resting order fill first.
        const auto barrier_price = barrier->order.limit_price_atoms;
        const auto barrier_id = barrier->order.id;
        if (level_idx < levels.size() && levels[level_idx].price_atoms == barrier_price && barrier->queue_ahead > 0)
            take_from_level(barrier_price, levels[level_idx].quantity_atoms, barrier->queue_ahead);

        if (result.remaining_quantity_atoms == 0 || budget_limited) break;
        if (affordable_lots(barrier_price, 1) == 0) { budget_limited = true; break; }

        // Our incoming order now meets our own resting order `barrier_id` at `barrier_price`.
        if (config_.stp == SelfTradePrevention::cancel_maker || config_.stp == SelfTradePrevention::cancel_both)
            cancel_resting(barrier_id, time, Interruption::self_trade);
        if (config_.stp == SelfTradePrevention::cancel_taker || config_.stp == SelfTradePrevention::cancel_both) {
            stp_stopped = true;
            if (interrupted) *interrupted = Interruption::self_trade;
            break;
        }
    }

    if (result.remaining_quantity_atoms == 0) result.status = OrderStatus::filled;
    else if (!result.fills.empty()) result.status = OrderStatus::partially_filled;
    else result.status = OrderStatus::cancelled;
    if (result.remaining_quantity_atoms == 0) result.reason = "filled";
    else if (stp_stopped) result.reason = "self-trade prevented; incoming order cancelled";
    else if (budget_limited) result.reason = "buy budget including fees exhausted; remainder cancelled";
    else result.reason = "known virtual liquidity exhausted; remainder cancelled";
    if (buy) b.consumed_asks = std::move(consumed);
    else b.consumed_bids = std::move(consumed);
    next_fill_id_ = next_id;
    return result;
}
} // namespace tickforge::execution
