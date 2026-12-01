#include <tickforge/live_view/live_view.hpp>
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <tickforge/core/units.hpp>
#include <tickforge/strategy/mean_reversion.hpp>
#include <algorithm>
#include <cstdlib>
#include <format>
#include <map>
#include <utility>
#include <variant>

namespace tickforge::live_view {
namespace {
std::string percent(std::int64_t part, std::int64_t whole, bool sign = true)
{
    const auto thousandths = whole == 0 ? 0 : part * 100000 / whole;
    const auto magnitude = thousandths < 0 ? -thousandths : thousandths;
    return std::format("{}{}.{:03}%", !sign ? "" : part < 0 ? "-" : "+", magnitude / 1000, magnitude % 1000);
}

std::string rate(std::int64_t ppm)
{
    const auto mag = std::llabs(ppm);
    auto text = std::format("{}{}.{:04}", ppm < 0 ? "-" : "", mag / 10000, mag % 10000);
    while (text.size() > text.find('.') + 3 && text.back() == '0') text.pop_back();
    return text + "%";
}

std::string window_text(std::int64_t ns)
{
    const auto seconds = ns / 1000000000;
    return seconds % 60 == 0 ? std::format("{} min", seconds / 60) : std::format("{} s", seconds);
}

int sign_of(std::int64_t value) { return value > 0 ? 1 : value < 0 ? -1 : 0; }
} // namespace

std::string_view tone_name(Tone tone)
{
    switch (tone) {
    case Tone::good: return "good";
    case Tone::bad: return "bad";
    case Tone::warn: return "warn";
    case Tone::accent: return "accent";
    case Tone::muted: return "muted";
    case Tone::plain: break;
    }
    return "plain";
}

std::string LiveView::grouped(std::string text)
{
    const auto dot = text.find('.');
    auto end = dot == std::string::npos ? text.size() : dot;
    const std::size_t first = !text.empty() && (text[0] == '-' || text[0] == '+') ? 1 : 0;
    while (end > first + 3) {
        end -= 3;
        text.insert(end, " ");
    }
    return text;
}

std::string LiveView::clock_text(std::int64_t ns)
{
    const auto seconds = std::max<std::int64_t>(ns, 0) / 1000000000;
    return seconds >= 3600 ? std::format("{}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60)
                           : std::format("{:02}:{:02}", seconds / 60, seconds % 60);
}

LiveView::LiveView(const scenario::PaperScenario& scenario, std::size_t activity_limit)
    : scenario_(scenario), activity_limit_(activity_limit)
{
}

std::string LiveView::price_for(std::int64_t atoms, const InstrumentSpec& s) const
{
    return grouped(format_atoms(atoms, s.price_decimals));
}

std::string LiveView::price(std::int64_t atoms) const { return price_for(atoms, spec()); }

// Quantities without the trailing zeros the lot step can never fill (at least 2 decimals).
std::string LiveView::qty_for(std::int64_t atoms, const InstrumentSpec& s, std::int64_t step_atoms) const
{
    auto text = format_atoms(atoms, s.quantity_decimals);
    if (s.quantity_decimals <= 0) return text;
    int trim = 0;
    for (std::int64_t step = std::max<std::int64_t>(1, step_atoms); step % 10 == 0 && s.quantity_decimals - trim > 2;
         step /= 10)
        ++trim;
    if (trim > 0 && static_cast<std::size_t>(trim) < text.size()) text.resize(text.size() - static_cast<std::size_t>(trim));
    return text;
}

std::string LiveView::base_qty(std::int64_t atoms) const
{
    return qty_for(atoms, spec(), scenario_.config.quantity_step_atoms);
}

std::string LiveView::quote_amt(std::int64_t atoms) const
{
    const auto hs = scenario_.home_spec();
    auto text = format_atoms(atoms, hs.quote_decimals);
    if (hs.quote_decimals > 4) text.resize(text.size() - static_cast<std::size_t>(hs.quote_decimals - 4));
    return grouped(std::move(text));
}

Signed LiveView::signed_quote_amt(std::int64_t atoms) const
{
    const auto hs = scenario_.home_spec();
    auto text = signed_format_atoms(atoms, hs.quote_decimals);
    if (hs.quote_decimals > 4) text.resize(text.size() - static_cast<std::size_t>(hs.quote_decimals - 4));
    return {grouped(std::move(text)), sign_of(atoms)};
}

bool LiveView::all_books_available() const
{
    if (!session_) return false;
    for (std::size_t i = 0; i < scenario_.config.instrument_count(); ++i)
        if (!session_->available(static_cast<InstrumentId>(i))) return false;
    return true;
}

std::string LiveView::active_tag() const
{
    const auto active = session_ ? session_->active_strategy() : std::string_view{};
    return active.empty() ? std::string() : std::format("[{}] ", active);
}

void LiveView::remember(Tone tone, std::string text)
{
    activity_.push_back({now_ns_, clock_text(now_ns_), {tone, std::move(text)}});
    while (activity_.size() > activity_limit_) activity_.pop_front();
}

void LiveView::note(std::string_view text)
{
    if (text.starts_with("Metadata")) remember(Tone::plain, "Connected to Binance (public market data only)");
    else if (text.starts_with("Snapshot")) remember(Tone::plain, "Loading order book snapshot");
    else if (text.starts_with("Reconnect"))
        remember(Tone::warn, std::format("Connection lost; reconnecting ({})", text.substr(12, text.find('\n') - 12)));
}

void LiveView::on_market(const MarketEvent& event, bool available, std::optional<Level>, std::optional<Level>)
{
    now_ns_ = event.time.receive_elapsed_ns;
    const bool ready = multi_instrument() ? all_books_available() : available;
    if (ready && !connected_) remember(Tone::good, "Market data live");
    const auto* reset = std::get_if<BookReset>(&event.data);
    if (reset && connected_ && reset->reason != "shutdown")
        remember(Tone::warn, "Market data interrupted: orders stay; new ones wait for the book");
    connected_ = ready ? true : reset ? false : connected_;
    available_ = ready;
    if (reset && reset->reason == "shutdown") stopped_ = true;
}

void LiveView::on_report(const execution::OrderReport& report, const EventTime&, std::string_view, bool)
{
    const auto tag = report.subledger.empty() ? std::string() : std::format("[{}] ", report.subledger);
    const auto& pspec = scenario_.config.instrument_at(report.order.instrument);
    const auto step = scenario_.config.step_atoms_for(report.order.instrument);
    const auto symbol = multi_instrument() ? std::format("{} ", pspec.symbol) : std::string();
    for (const auto& fill : report.result.fills) {
        fees_ = amount_add(fees_, multi_instrument() && session_ ? session_->fee_in_home_atoms(fill) : fill.fee_quote_atoms);
        const bool buy = fill.side == Side::buy;
        remember(buy ? Tone::good : Tone::bad, std::format("{}{}{} {} {} at {}  {}", tag, symbol, buy ? "Bought" : "Sold",
            qty_for(fill.quantity_atoms, pspec, step), pspec.base_asset, price_for(fill.price_atoms, pspec),
            fill.liquidity == Liquidity::maker ? (buy ? "our bid was hit by a seller" : "our ask was lifted by a buyer")
                                               : (buy ? "we took the ask" : "we hit the bid")));
    }
    if (!report.final) return;
    if (report.order.side == Side::sell && report.filled_quantity_atoms > 0)
        if (!multi_instrument() || pspec.quote_asset == scenario_.home_asset) ++round_trips_;
    if (report.result.status == OrderStatus::rejected)
        remember(Tone::bad, std::format("{}{}Order #{} rejected: {}", tag, symbol, report.order.id, report.result.reason));
    else if (report.filled_quantity_atoms == 0)
        remember(Tone::plain, std::format("{}{}Order #{} cancelled, nothing filled", tag, symbol, report.order.id));
}

void LiveView::on_risk(const EventTime&, std::size_t)
{
    if (!session_) return;
    const auto& risk = session_->risk();
    // A person's own pause, resume, or stop is told by on_control.
    const bool manual = risk.trigger() == execution::RiskTrigger::manual || manual_pause_;
    manual_pause_ = risk.state() == execution::TradingState::reduce_only && risk.trigger() == execution::RiskTrigger::manual;
    if (manual) return;
    if (risk.state() == execution::TradingState::normal)
        remember(Tone::good, "New UTC day: daily loss limit reset; buying allowed again");
    else
        remember(Tone::bad, std::format("Risk limit reached ({}): {}", execution::trigger_name(risk.trigger()),
            risk.state() == execution::TradingState::halted ? "trading stopped" : "selling only from now on"));
}

void LiveView::on_strategy_risk(const EventTime&, std::string_view strategy_id, std::size_t)
{
    if (!session_) return;
    for (const auto& v : session_->strategies()) {
        if (v.id != strategy_id) continue;
        if (v.risk.state() == execution::TradingState::normal)
            remember(Tone::good, std::format("[{}] New UTC day: daily loss limit reset", strategy_id));
        else
            remember(Tone::bad, std::format("[{}] Risk limit ({}): {}", strategy_id, execution::trigger_name(v.risk.trigger()),
                v.risk.state() == execution::TradingState::halted ? "strategy halted" : "selling only"));
        return;
    }
}

void LiveView::on_signal(const EventTime&, const strategy::Place& place)
{
    const auto tag = active_tag();
    const auto& order = place.order;
    const auto& pspec = scenario_.config.instrument_at(order.instrument);
    const auto step = scenario_.config.step_atoms_for(order.instrument);
    const auto symbol = multi_instrument() ? std::format("{} ", pspec.symbol) : std::string();
    const bool buy = order.side == Side::buy;
    if (place.signal == strategy::Signal::stop_loss)
        remember(Tone::bad, std::format("{}{}Stop-loss: selling {} {} at market", tag, symbol,
            qty_for(order.quantity_atoms, pspec, step), pspec.base_asset));
    else if (order.type == OrderType::limit)
        remember(Tone::plain, std::format("{}{}Placed {} {} {} at {}", tag, symbol, buy ? "BUY" : "SELL",
            qty_for(order.quantity_atoms, pspec, step), pspec.base_asset, price_for(order.limit_price_atoms, pspec)));
    else
        remember(Tone::plain, std::format("{}{}{} {} {} at market", tag, symbol, buy ? "Buying" : "Selling",
            qty_for(order.quantity_atoms, pspec, step), pspec.base_asset));
}

void LiveView::on_cancel(const EventTime&, std::int64_t order_id, bool requested)
{
    if (requested) remember(Tone::plain, std::format("{}Cancelling order #{}", active_tag(), order_id));
}

void LiveView::on_control(const EventTime&, const ControlCommand& command)
{
    switch (command.action) {
    case ControlAction::pause:
        remember(Tone::warn, "Paused by you: no new buys; open positions can still be sold");
        break;
    case ControlAction::resume:
        remember(Tone::good, "Resumed by you: buying allowed again");
        break;
    case ControlAction::cancel:
        remember(Tone::plain, std::format("Cancelling order #{} (by you)", command.order_id));
        break;
    case ControlAction::close:
        remember(Tone::warn, "Closing the position (by you): our resting sells are withdrawn first, then the rest is sold at market");
        break;
    case ControlAction::kill:
        remember(Tone::bad, "Kill switch: trading stopped for this session; open orders are being cancelled");
        break;
    }
}

void LiveView::on_notice(const EventTime&, std::string_view text)
{
    remember(Tone::warn, std::format("{}{}", active_tag(), text));
}

Result LiveView::result() const
{
    const auto& session = *session_;
    const auto& position = session.account().position();
    const auto start = session.initial_equity();
    std::int64_t unrealized = 0, equity = session.account().balances().quote_total;
    if (const auto value = session.valuation()) {
        unrealized = value->unrealized_pnl_quote;
        equity = value->equity_quote;
    }
    const auto total = position.realized_pnl_quote + unrealized;
    return {scenario_.home_spec().quote_asset, signed_quote_amt(total), percent(total, start),
            signed_quote_amt(position.realized_pnl_quote), signed_quote_amt(unrealized), quote_amt(equity),
            quote_amt(start), quote_amt(fees_), percent(fees_, start, false), round_trips_};
}

Bot LiveView::bot() const
{
    const auto& session = *session_;
    Bot bot;
    const auto& risk = session.risk();
    const bool portfolio = !session.strategies().empty();
    if (stopped_)
        bot.banner = Line{Tone::warn, "Session stopped: open orders are being cancelled, results saved next"};
    else if (risk.trigger() == execution::RiskTrigger::manual)
        bot.banner = risk.state() == execution::TradingState::halted
            ? Line{Tone::bad, "Stopped by you (kill switch): no more orders this session"}
            : Line{Tone::warn, "Paused by you: no new buys; selling and closing still work"};
    else if (risk.state() != execution::TradingState::normal)
        bot.banner = Line{Tone::bad, std::format("{}Risk limit reached: {}", portfolio ? "Account " : "",
            risk.state() == execution::TradingState::halted ? "no more orders" : "only selling is allowed")};
    else if (!available_)
        bot.banner = Line{Tone::warn, "Waiting for market data (connecting or resynchronizing); no new orders"};
    if (!portfolio) {
        single_bot(bot);
        return bot;
    }
    for (const auto& v : session.strategies()) {
        const auto& b = v.ledger.balances;
        std::int64_t pnl = v.ledger.position.realized_pnl_quote;
        if (const auto value = session.valuation(v.id)) pnl = value->total_pnl_quote;
        const auto open = session.open_orders(v.id);
        Line action{Tone::plain, "watching"};
        if (v.risk.state() == execution::TradingState::halted) action = {Tone::bad, "HALTED"};
        else if (v.risk.state() == execution::TradingState::reduce_only) action = {Tone::warn, "reduce-only"};
        else if (!open.empty()) {
            const auto& order = open.front().order;
            const auto& pspec = scenario_.config.instrument_at(order.instrument);
            const auto step = scenario_.config.step_atoms_for(order.instrument);
            const auto left = order.quantity_atoms - open.front().filled_quantity_atoms;
            action.text = order.type == OrderType::limit
                ? std::format("{} {} {} @ {}", pspec.symbol, order.side == Side::buy ? "bid" : "ask",
                              qty_for(left, pspec, step), price_for(order.limit_price_atoms, pspec))
                : std::format("{} {} {} mkt", pspec.symbol, order.side == Side::buy ? "buy" : "sell", qty_for(left, pspec, step));
        } else if (!multi_instrument() && b.base_total > 0) {
            action.text = std::format("holding {} {}", base_qty(b.base_total), spec().base_asset);
        } else if (v.policy && !v.policy->status().empty()) {
            action.text = v.policy->status();
        } else if (const auto* learner = dynamic_cast<const strategy::MeanReversionBase*>(v.policy);
                   learner && learner->entry_price()) {
            action.text = std::format("buy ≤ {}", price_for(*learner->entry_price(), spec()));
        }
        bot.strategies.push_back({std::string(v.id), signed_quote_amt(pnl), quote_amt(b.available_quote()), std::move(action)});
    }
    return bot;
}

void LiveView::single_bot(Bot& bot) const
{
    const auto& session = *session_;
    auto& lines = bot.lines;
    const auto open_orders = session.open_orders();
    const auto& risk = session.risk();
    if (scenario_.cross_arb || scenario_.lead_lag || scenario_.wasm_strategy || multi_instrument()) {
        for (const auto& open : open_orders) {
            const auto& order = open.order;
            const auto& pspec = scenario_.config.instrument_at(order.instrument);
            const auto step = scenario_.config.step_atoms_for(order.instrument);
            const bool buy = order.side == Side::buy;
            const auto left = order.quantity_atoms - open.filled_quantity_atoms;
            if (order.type != OrderType::limit)
                lines.push_back({Tone::accent, std::format("{} {} {} {} at market", pspec.symbol,
                    buy ? "Buying" : "Selling", qty_for(left, pspec, step), pspec.base_asset)});
            else
                lines.push_back({Tone::accent, std::format("{} waiting to {} {} {} at {}", pspec.symbol,
                    buy ? "buy" : "sell", qty_for(left, pspec, step), pspec.base_asset,
                    price_for(order.limit_price_atoms, pspec))});
        }
        if (const auto* policy = session.strategy(); policy && !policy->status().empty())
            lines.push_back({Tone::accent, policy->status()});
        if (const auto& w = scenario_.wasm_strategy) {
            lines.push_back({Tone::muted, std::format("rules: {} · {} · max {} KiB memory", scenario_.strategy_type,
                w->display_name, w->max_memory_kb)});
        } else if (const auto& a = scenario_.cross_arb) {
            lines.push_back({Tone::muted, std::format("rules: cross_arb {} <-> {} <-> {} · min net edge {}",
                a->anchor_spec.symbol, a->cross_spec.symbol, a->target_spec.symbol, rate(a->min_edge_ppm))});
            lines.push_back({Tone::muted, std::format("       cycle budget {} {} · taker fee {} per leg (3 legs/cycle)",
                quote_amt(a->trade_quote_atoms), a->anchor_spec.quote_asset, rate(scenario_.config.fee_ppm))});
        } else if (const auto& l = scenario_.lead_lag) {
            lines.push_back({Tone::muted, std::format("rules: lead_lag {} -> {} · {} window · signal +{} · lag ≥ {}",
                l->leader_spec.symbol, l->follower_spec.symbol, window_text(l->window_ns), rate(l->signal_ppm),
                rate(l->lag_ppm))});
            lines.push_back({Tone::muted, std::format("       tp +{} · {} {} per order · taker fee {}", rate(l->take_profit_ppm),
                qty_for(l->quantity_atoms, l->follower_spec, l->follower_spec.quantity_step_atoms),
                l->follower_spec.base_asset, rate(scenario_.config.fee_ppm))});
        }
        return;
    }

    const auto& relative = scenario_.mean_reversion;
    const auto& base = spec().base_asset;
    const auto& quote = spec().quote_asset;
    const auto bid = session.book().best_bid(), ask = session.book().best_ask();
    const auto& balances = session.account().balances();
    for (const auto& open : open_orders) {
        const auto& order = open.order;
        const bool buy = order.side == Side::buy;
        const auto left = order.quantity_atoms - open.filled_quantity_atoms;
        if (order.type != OrderType::limit) {
            lines.push_back({Tone::accent, std::format("{} {} {} at market: on its way to the exchange",
                buy ? "Buying" : "Selling", base_qty(left), base)});
            continue;
        }
        lines.push_back({Tone::accent, std::format("Waiting to {} {} {} at {}", buy ? "buy" : "sell", base_qty(left), base,
            price(order.limit_price_atoms))});
        const auto best = buy ? bid : ask;
        if (open.cancel_requested) {
            lines.push_back({Tone::plain, "  cancel requested; it may still fill until the cancel arrives"});
        } else if (best && best->price_atoms == order.limit_price_atoms) {
            const auto ahead = session.queue_ahead(order.id);
            lines.push_back({Tone::plain, std::format("  we are the best {} · about {} {} in the queue ahead of us",
                buy ? "bid" : "ask", ahead ? base_qty(*ahead) : std::string("?"), base)});
        } else if (best) {
            const auto gap = buy ? best->price_atoms - order.limit_price_atoms : order.limit_price_atoms - best->price_atoms;
            if (gap > 0)
                lines.push_back({Tone::plain, std::format("  the market moved away: the price must {} {} {} ({}.{:02}%) to reach us",
                    buy ? "fall" : "rise", price(gap), quote, gap * 10000 / best->price_atoms / 100,
                    gap * 10000 / best->price_atoms % 100)});
            else
                lines.push_back({Tone::plain, "  ahead of the best price: first in line at a new level"});
        }
    }
    const auto average = accounting::average_cost_price(balances, session.account().position(), spec());
    const auto* learner = dynamic_cast<const strategy::MeanReversionBase*>(session.strategy());
    if (open_orders.empty() && available_ && risk.state() == execution::TradingState::normal) {
        if (balances.base_total > 0 && relative)
            lines.push_back({Tone::accent, std::format("Holding {} {}; selling at ≥ {} ({} above the purchase price)",
                base_qty(balances.base_total), base,
                average ? price(amount_multiply_divide(*average, 1000000 + relative->take_profit_ppm, 1000000, true)) : "?",
                rate(relative->take_profit_ppm))});
        else if (balances.base_total > 0 && scenario_.strategy)
            lines.push_back({Tone::accent, std::format("Holding {} {}; waiting for a sell price of at least {}",
                base_qty(balances.base_total), base, price(scenario_.strategy->sell_price_atoms))});
        else if (learner && !learner->warm())
            lines.push_back({Tone::accent, "Learning the market before trading (warm-up)"});
        else if (learner && ask)
            lines.push_back({Tone::accent, std::format("Waiting for a dip: buy at ≤ {} · ask now {} ({} above)",
                price(*learner->entry_price()), price(ask->price_atoms),
                price(std::max<std::int64_t>(0, ask->price_atoms - *learner->entry_price())))});
        else if (ask && scenario_.strategy && ask->price_atoms > scenario_.strategy->buy_price_atoms)
            lines.push_back({Tone::accent, std::format("Waiting to buy: the best ask {} is above our buy price {}",
                price(ask->price_atoms), price(scenario_.strategy->buy_price_atoms))});
        else
            lines.push_back({Tone::accent, "Ready to buy"});
    }
    if (learner) {
        if (learner->warm())
            lines.push_back({Tone::plain, std::format("  average of the last {}: {}", window_text(relative->window_ns),
                price(*learner->average_price()))});
        else
            lines.push_back({Tone::plain, "  " + learner->status()});
    } else if (const auto* policy = session.strategy(); policy && !policy->status().empty()) {
        lines.push_back({Tone::plain, "  " + policy->status()});
    }
    if (relative) {
        lines.push_back({Tone::muted, std::format("rules: buy {} below the {} average · sell {} above cost",
            rate(relative->entry_below_ppm), window_text(relative->window_ns), rate(relative->take_profit_ppm))});
        lines.push_back({Tone::muted, std::format("       never at a loss · {} {} per order · up to {} {} per buy",
            base_qty(relative->quantity_atoms), base, quote_amt(relative->buy_budget_quote_atoms), quote)});
    } else if (const auto& s = scenario_.strategy) {
        lines.push_back({Tone::muted, std::format("rules: buy at ≤ {} · sell at ≥ {}, never below cost",
            price(s->buy_price_atoms), price(s->sell_price_atoms))});
        lines.push_back({Tone::muted, std::format("       {} {} per order · up to {} {} per buy",
            base_qty(s->quantity_atoms), base, quote_amt(s->buy_budget_quote_atoms), quote)});
    }
    const bool maker = scenario_.strategy_type == "threshold_maker" || scenario_.strategy_type == "mean_reversion_maker";
    lines.push_back({Tone::muted, std::format("       {} · fee {} of each trade",
        maker ? "limit orders that wait in the book" : "market orders that take the best price",
        rate(maker ? scenario_.config.maker_fee_ppm : scenario_.config.fee_ppm))});
}

std::vector<Market> LiveView::markets(std::size_t levels) const
{
    const auto& session = *session_;
    std::vector<Market> out;
    for (std::size_t i = 0; i < scenario_.config.instrument_count(); ++i) {
        const auto id = static_cast<InstrumentId>(i);
        const auto& ispec = scenario_.config.instrument_at(id);
        const auto step = scenario_.config.step_atoms_for(id);
        const auto& book = session.book(id);
        Market market{ispec.symbol, ispec.base_asset, ispec.quote_asset, session.available(id), std::nullopt, {}, {}, {}};
        // Our resting limit orders by side and price, with the portfolio slots that own them.
        std::map<std::pair<Side, std::int64_t>, std::pair<std::int64_t, std::string>> ours;
        for (const auto& open : session.open_orders()) {
            if (open.order.type != OrderType::limit || open.order.instrument != id) continue;
            auto& [quantity, tags] = ours[{open.order.side, open.order.limit_price_atoms}];
            quantity += open.order.quantity_atoms - open.filled_quantity_atoms;
            if (!open.subledger.empty() && tags.find(open.subledger) == std::string::npos)
                tags += (tags.empty() ? "" : "+") + open.subledger;
        }
        const auto add = [&](std::vector<BookLevel>& side_levels, std::vector<Level> depth, Side side) {
            if (depth.size() > levels) depth.resize(levels);
            for (const auto& level : depth) {
                BookLevel row{price_for(level.price_atoms, ispec), qty_for(level.quantity_atoms, ispec, step),
                              level.quantity_atoms, std::nullopt};
                if (const auto found = ours.find({side, level.price_atoms}); found != ours.end())
                    row.ours = OwnOrders{qty_for(found->second.first, ispec, step), found->second.second};
                side_levels.push_back(std::move(row));
            }
            return depth;
        };
        const auto asks = add(market.asks, book.ask_depth(), Side::sell);
        const auto bids = add(market.bids, book.bid_depth(), Side::buy);
        if (!asks.empty() && !bids.empty())
            market.spread = price_for(asks.front().price_atoms - bids.front().price_atoms, ispec);
        for (const auto& [key, info] : ours) {
            const auto& [side, at] = key;
            const bool shown = side == Side::sell ? !asks.empty() && at <= asks.back().price_atoms
                                                  : !bids.empty() && at >= bids.back().price_atoms;
            if (shown) continue;
            const auto owner = info.second.empty() ? std::string() : std::format(" [{}]", info.second);
            market.outside.push_back({Tone::muted, std::format("our {} {} {}{} at {} is {} the shown levels",
                side == Side::sell ? "ask" : "bid", qty_for(info.first, ispec, step), ispec.base_asset, owner,
                price_for(at, ispec), side == Side::sell ? "above" : "below")});
        }
        out.push_back(std::move(market));
    }
    return out;
}

Wallet LiveView::wallet() const
{
    const auto& account = session_->account();
    Wallet wallet;
    if (account.multi_asset()) {
        const auto home = account.home_asset();
        const auto hs = scenario_.home_spec();
        const auto compact = [](std::int64_t atoms, int decimals) {
            auto text = format_atoms(atoms, decimals);
            if (decimals > 6) text.resize(text.size() - static_cast<std::size_t>(decimals - 6));
            return grouped(std::move(text));
        };
        const auto row = [&](const std::string& asset, const accounting::AssetHolding& h) {
            const bool is_home = asset == home;
            const auto amount = [&](std::int64_t atoms) { return is_home ? quote_amt(atoms) : compact(atoms, h.decimals); };
            WalletRow out{asset, amount(h.total), amount(h.available()), amount(h.reserved), {}};
            if (!is_home && h.cost_basis_home > 0)
                out.extra = std::format("cost {} {}", quote_amt(h.cost_basis_home), hs.quote_asset);
            return out;
        };
        if (const auto hit = account.assets().find(home); hit != account.assets().end())
            wallet.rows.push_back(row(hit->first, hit->second));
        for (const auto& [asset, holding] : account.assets())
            if (asset != home) wallet.rows.push_back(row(asset, holding));
        return wallet;
    }
    const auto& base = spec().base_asset;
    const auto& quote = spec().quote_asset;
    const auto& balances = account.balances();
    wallet.rows.push_back({quote, quote_amt(balances.quote_total), quote_amt(balances.available_quote()),
                           quote_amt(balances.quote_reserved), {}});
    wallet.rows.push_back({base, base_qty(balances.base_total), base_qty(balances.available_base()),
                           base_qty(balances.base_reserved), {}});
    if (!session_->strategies().empty()) {
        const auto& unallocated = account.unallocated().balances;
        if (unallocated.quote_total > 0 || unallocated.base_total > 0)
            wallet.notes.push_back({Tone::muted, std::format("unallocated reserve: {} {} · {} {}",
                quote_amt(unallocated.quote_total), quote, base_qty(unallocated.base_total), base)});
    }
    if (const auto average = accounting::average_cost_price(balances, account.position(), spec()))
        wallet.notes.push_back({Tone::muted, std::format("bought at {} on average, fees included", price(*average))});
    return wallet;
}

} // namespace tickforge::live_view
