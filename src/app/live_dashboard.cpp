#include "live_dashboard.hpp"
#include "paper_reporter.hpp"
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <tickforge/strategy/mean_reversion.hpp>
#include <tickforge/console/console.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <map>
#include <stdexcept>
#include <variant>

namespace tickforge::app {
namespace {
constexpr std::size_t width = 80;        // frame width in terminal columns
constexpr std::size_t recent_lines = 7;
constexpr std::size_t book_levels = 5;   // per side
constexpr std::int64_t redraw_ns = 200000000; // five frames per second of session time
constexpr auto red = "\x1b[31m", green = "\x1b[32m", yellow = "\x1b[33m", cyan = "\x1b[36m";
constexpr auto bold = "\x1b[1m", dim = "\x1b[2m", reset = "\x1b[0m";

// Terminal columns of a line: escape sequences take none, every UTF-8 character one.
std::size_t columns(std::string_view text)
{
    std::size_t count = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\x1b') {
            while (i < text.size() && !((text[i] >= 'A' && text[i] <= 'Z') || (text[i] >= 'a' && text[i] <= 'z'))) ++i;
            continue;
        }
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) ++count;
    }
    return count;
}

std::string repeat(std::string_view piece, std::size_t times)
{
    std::string out;
    for (std::size_t i = 0; i < times; ++i) out += piece;
    return out;
}

// Splits a line into pieces of at most `limit` columns at spaces, so nothing is lost
// or pushed past the frame. Continuations are indented and keep the active style.
std::vector<std::string> wrap(std::string text, std::size_t limit)
{
    std::vector<std::string> pieces;
    while (columns(text) > limit) {
        std::size_t count = 0, cut = std::string::npos, hard = text.size();
        std::string style, style_at_cut;
        bool words = false; // leading indentation is not a place to break
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '\x1b') {
                const auto start = i;
                while (i < text.size() && !((text[i] >= 'A' && text[i] <= 'Z') || (text[i] >= 'a' && text[i] <= 'z'))) ++i;
                style = text.substr(start, i - start + 1);
                continue;
            }
            if ((static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) continue;
            if (count == limit) { hard = i; break; }
            if (text[i] == ' ' && words) { cut = i; style_at_cut = style; }
            if (text[i] != ' ') words = true;
            ++count;
        }
        // A word longer than the whole line is split where it reaches the edge.
        const auto end = cut == std::string::npos ? hard : cut;
        pieces.push_back(text.substr(0, end) + reset);
        text = style_at_cut + "  " + text.substr(cut == std::string::npos ? end : end + 1);
    }
    pieces.push_back(std::move(text));
    return pieces;
}

// A titled box spanning the frame width; longer lines wrap inside it.
std::vector<std::string> panel(std::string_view title, const std::vector<std::string>& body)
{
    std::vector<std::string> lines;
    lines.push_back(std::format("{}┌─ {}{}{}{} {}┐{}", dim, reset, bold, title, dim,
        repeat("─", width - 5 - columns(title)), reset));
    std::vector<std::string> wrapped;
    for (const auto& text : body)
        for (auto& piece : wrap(text, width - 4)) wrapped.push_back(std::move(piece));
    for (const auto& line : wrapped) {
        const auto used = columns(line);
        lines.push_back(std::format("{}│{} {}{} {}│{}", dim, reset, line, std::string(used < width - 4 ? width - 4 - used : 0, ' '),
            dim, reset));
    }
    lines.push_back(std::format("{}└{}┘{}", dim, repeat("─", width - 2), reset));
    return lines;
}

// 81264.00 -> "81 264.00": digit groups make five-digit prices readable at a glance.
std::string grouped(std::string text)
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
// part / whole as a signed percentage with three decimals, so that the small results
// and fees of a paper run do not all round to 0.00%.
std::string percent(std::int64_t part, std::int64_t whole, bool sign = true)
{
    const auto thousandths = whole == 0 ? 0 : part * 100000 / whole;
    const auto magnitude = thousandths < 0 ? -thousandths : thousandths;
    return std::format("{}{}.{:03}%", !sign ? "" : part < 0 ? "-" : "+", magnitude / 1000, magnitude % 1000);
}
// A fee rate in parts per million as a percentage, without trailing zeros past two decimals.
std::string rate(std::int64_t ppm)
{
    auto text = std::format("{}.{:04}", ppm / 10000, ppm % 10000);
    while (text.size() > text.find('.') + 3 && text.back() == '0') text.pop_back();
    return text + "%";
}
std::string colored(std::int64_t value, const std::string& text)
{
    return std::format("{}{}{}", value > 0 ? green : value < 0 ? red : "", text, reset);
}

// A configured duration in words: "10 min", "90 s".
std::string window_text(std::int64_t ns)
{
    const auto seconds = ns / 1000000000;
    return seconds % 60 == 0 ? std::format("{} min", seconds / 60) : std::format("{} s", seconds);
}

std::string clock_text(std::int64_t ns)
{
    const auto seconds = std::max<std::int64_t>(ns, 0) / 1000000000;
    return seconds >= 3600 ? std::format("{}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60)
                           : std::format("{:02}:{:02}", seconds / 60, seconds % 60);
}
} // namespace

LiveDashboard::LiveDashboard(const PaperScenario& scenario, PaperJournal& journal, std::int64_t duration_ns)
    : scenario_(scenario), journal_(journal), duration_ns_(duration_ns)
{
}

std::string LiveDashboard::price(std::int64_t atoms) const { return grouped(price_text(atoms, spec())); }

std::string LiveDashboard::base_qty(std::int64_t atoms) const
{
    auto text = quantity_text(atoms, spec());
    if (spec().quantity_decimals <= 0) return text;
    int trim = 0;
    for (std::int64_t step = std::max<std::int64_t>(1, scenario_.config.quantity_step_atoms);
         step % 10 == 0 && spec().quantity_decimals - trim > 2; step /= 10) {
        ++trim;
    }
    if (trim > 0 && static_cast<std::size_t>(trim) < text.size()) text.resize(text.size() - static_cast<std::size_t>(trim));
    return text;
}

std::string LiveDashboard::quote_amt(std::int64_t atoms) const
{
    auto text = money_text(atoms, spec());
    if (spec().quote_decimals > 4) text.resize(text.size() - static_cast<std::size_t>(spec().quote_decimals - 4));
    return grouped(std::move(text));
}

std::string LiveDashboard::signed_quote_amt(std::int64_t atoms) const
{
    auto text = signed_money_text(atoms, spec());
    if (spec().quote_decimals > 4) text.resize(text.size() - static_cast<std::size_t>(spec().quote_decimals - 4));
    return grouped(std::move(text));
}

LiveDashboard::~LiveDashboard()
{
    // Never leave the terminal in the alternate screen, even when a run aborts.
    if (open_) std::fputs("\x1b[?25h\x1b[?1049l", stdout);
}

void LiveDashboard::open()
{
    write_console("\x1b[?1049h\x1b[?25l\x1b[2J");
    open_ = true;
}

void LiveDashboard::close()
{
    if (!open_) return;
    render();
    write_console("\x1b[?25h\x1b[?1049l");
    open_ = false;
}

void LiveDashboard::note(std::string_view text)
{
    // Only the notes a person needs, reworded; the plain journal keeps the technical text.
    if (text.starts_with("Metadata")) remember("Connected to Binance (public market data only)");
    else if (text.starts_with("Snapshot")) remember("Loading the order book");
    else if (text.starts_with("Reconnect"))
        remember(std::format("{}Connection lost; reconnecting{} ({})", yellow, reset, text.substr(12, text.find('\n') - 12)));
}

void LiveDashboard::remember(std::string line)
{
    recent_.push_back(std::format("{}{:>5}{}  {}", dim, clock_text(now_ns_), reset, line));
    while (recent_.size() > recent_lines) recent_.pop_front();
}

void LiveDashboard::on_market(const MarketEvent& event, bool available, std::optional<Level> bid, std::optional<Level> ask)
{
    journal_.on_market(event, available, bid, ask);
    now_ns_ = event.time.receive_elapsed_ns;
    if (available && !connected_) remember(std::format("{}Market data live{}", green, reset));
    if (const auto* reset_event = std::get_if<BookReset>(&event.data);
        reset_event && connected_ && reset_event->reason != "shutdown")
        remember(std::format("{}Market data interrupted{}: orders stay; new ones wait for the book", yellow, reset));
    connected_ = available ? true : std::holds_alternative<BookReset>(event.data) ? false : connected_;
    available_ = available;
    if (const auto* end = std::get_if<BookReset>(&event.data); end && end->reason == "shutdown") stopped_ = true;
    if (open_ && (last_draw_ns_ < 0 || now_ns_ - last_draw_ns_ >= redraw_ns)) {
        render();
        last_draw_ns_ = now_ns_;
    }
}

void LiveDashboard::on_report(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal,
                              bool first)
{
    journal_.on_report(report, submitted, signal, first);
    const auto tag = report.subledger.empty() ? std::string() : std::format("[{}] ", report.subledger);
    for (const auto& fill : report.result.fills) {
        const bool buy = fill.side == Side::buy;
        remember(std::format("{}{}{} {} {} at {}{}  {}", tag, buy ? green : red, buy ? "Bought" : "Sold  ",
            base_qty(fill.quantity_atoms), spec().base_asset, price(fill.price_atoms), reset,
            fill.liquidity == Liquidity::maker ? (buy ? "our bid was hit by a seller" : "our ask was lifted by a buyer")
                                               : (buy ? "we took the ask" : "we hit the bid")));
    }
    if (!report.final) return;
    if (report.order.side == Side::sell && report.filled_quantity_atoms > 0) ++round_trips_;
    if (report.result.status == OrderStatus::rejected)
        remember(std::format("{}{}Order #{} rejected{}: {}", tag, red, report.order.id, reset, report.result.reason));
    else if (report.filled_quantity_atoms == 0)
        remember(std::format("{}Order #{} cancelled, nothing filled", tag, report.order.id));
}

void LiveDashboard::on_request(const EventTime& time, const Order& order) { journal_.on_request(time, order); }
void LiveDashboard::on_accepted(const EventTime& time, const Order& order) { journal_.on_accepted(time, order); }

void LiveDashboard::on_risk(const EventTime& time, std::size_t cancelled)
{
    journal_.on_risk(time, cancelled);
    if (session_->risk().state() == execution::TradingState::normal)
        remember(std::format("{}New UTC day{}: daily loss limit reset; buying allowed again", green, reset));
    else
        remember(std::format("{}Risk limit reached ({}){}: {}", red, execution::trigger_name(session_->risk().trigger()), reset,
            session_->risk().state() == execution::TradingState::halted ? "trading stopped" : "selling only from now on"));
}

void LiveDashboard::on_strategy_risk(const EventTime& time, std::string_view strategy_id, std::size_t cancelled)
{
    journal_.on_strategy_risk(time, strategy_id, cancelled);
    for (const auto& v : session_->strategies()) {
        if (v.id != strategy_id) continue;
        if (v.risk.state() == execution::TradingState::normal)
            remember(std::format("[{}] {}New UTC day{}: daily loss limit reset", strategy_id, green, reset));
        else
            remember(std::format("[{}] {}Risk limit ({}){}: {}", strategy_id, red,
                execution::trigger_name(v.risk.trigger()), reset,
                v.risk.state() == execution::TradingState::halted ? "strategy halted" : "selling only"));
        return;
    }
}

void LiveDashboard::on_signal(const EventTime& time, const strategy::Place& place)
{
    journal_.on_signal(time, place);
    const auto active = session_ ? session_->active_strategy() : std::string_view{};
    const auto tag = active.empty() ? std::string() : std::format("[{}] ", active);
    const auto& order = place.order;
    const bool buy = order.side == Side::buy;
    if (place.signal == strategy::Signal::stop_loss)
        remember(std::format("{}{}Stop-loss{}: selling {} {} at market", tag, red, reset,
            base_qty(order.quantity_atoms), spec().base_asset));
    else if (order.type == OrderType::limit)
        remember(std::format("{}Placed {} {} {} at {}", tag, buy ? "BUY" : "SELL",
            base_qty(order.quantity_atoms), spec().base_asset, price(order.limit_price_atoms)));
    else
        remember(std::format("{}{} {} {} at market", tag, buy ? "Buying" : "Selling",
            base_qty(order.quantity_atoms), spec().base_asset));
}

void LiveDashboard::on_cancel(const EventTime& time, std::int64_t order_id, bool requested)
{
    journal_.on_cancel(time, order_id, requested);
    const auto active = session_ ? session_->active_strategy() : std::string_view{};
    const auto tag = active.empty() ? std::string() : std::format("[{}] ", active);
    if (requested) remember(std::format("{}Cancelling order #{}", tag, order_id));
}

void LiveDashboard::on_notice(const EventTime& time, std::string_view text)
{
    journal_.on_notice(time, text);
    const auto active = session_ ? session_->active_strategy() : std::string_view{};
    const auto tag = active.empty() ? std::string() : std::format("[{}] ", active);
    remember(std::format("{}{}{}{}", tag, yellow, text, reset));
}

std::vector<std::string> LiveDashboard::result_panel() const
{
    const auto& session = *session_;
    const auto& position = session.account().position();
    const auto start = session.initial_equity();
    std::int64_t unrealized = 0, equity = session.account().balances().quote_total;
    if (const auto mark = session.mark()) {
        const auto value = accounting::value_at(session.account(), mark->price_atoms, spec());
        unrealized = value.unrealized_pnl_quote;
        equity = value.equity_quote;
    }
    const auto total = position.realized_pnl_quote + unrealized;
    const auto fees = journal_.totals.fees;
    const auto& q = spec().quote_asset;
    return {
        std::format("{}{} {}{}  {}   = closed trades {}  + open position {}", bold,
            colored(total, signed_quote_amt(total)), q, reset, colored(total, percent(total, start)),
            colored(position.realized_pnl_quote, signed_quote_amt(position.realized_pnl_quote)),
            colored(unrealized, signed_quote_amt(unrealized))),
        std::format("{}worth {} {} · started with {} · {} round trips{}", dim, quote_amt(equity), q,
            quote_amt(start), round_trips_, reset),
        // Fees are already inside the result; the percentage shows how much of the money they took.
        std::format("{}fees paid {}{} {} = {} of the starting money{}, already in the result{}", dim, reset,
            quote_amt(fees), q, percent(fees, start, false), dim, reset),
    };
}

std::vector<std::string> LiveDashboard::status_panel() const
{
    const auto& session = *session_;
    const auto& relative = scenario_.mean_reversion;
    const auto& base = spec().base_asset;
    const auto& quote = spec().quote_asset;
    std::vector<std::string> lines;
    const auto bid = session.book().best_bid(), ask = session.book().best_ask();
    const auto& balances = session.account().balances();
    const auto open_orders = session.open_orders();
    const auto& risk = session.risk();
    if (stopped_) {
        lines.push_back(std::format("{}■ Session stopped{}: open orders are being cancelled, results saved next", yellow, reset));
    } else if (risk.state() != execution::TradingState::normal) {
        lines.push_back(std::format("{}■ Risk limit reached: {}{}", red,
            risk.state() == execution::TradingState::halted ? "no more orders" : "only selling is allowed", reset));
    } else if (!available_) {
        lines.push_back(std::format("{}■ Waiting for market data{} (connecting or resynchronizing); no new orders", yellow, reset));
    }
    for (const auto& open : open_orders) {
        const auto& order = open.order;
        const bool buy = order.side == Side::buy;
        const auto left = order.quantity_atoms - open.filled_quantity_atoms;
        if (order.type != OrderType::limit) {
            lines.push_back(std::format("{}▶{} {} {} {} at market: on its way to the exchange", cyan, reset,
                buy ? "Buying" : "Selling", base_qty(left), base));
            continue;
        }
        lines.push_back(std::format("{}▶{} Waiting to {} {} {} at {}{}{}", cyan, reset, buy ? "buy" : "sell",
            base_qty(left), base, bold, price(order.limit_price_atoms), reset));
        const auto best = buy ? bid : ask;
        if (open.cancel_requested) {
            lines.push_back("  cancel requested; it may still fill until the cancel arrives");
        } else if (best && best->price_atoms == order.limit_price_atoms) {
            const auto ahead = session.queue_ahead(order.id);
            lines.push_back(std::format("  we are the best {} · about {} {} in the queue ahead of us", buy ? "bid" : "ask",
                ahead ? base_qty(*ahead) : std::string("?"), base));
        } else if (best) {
            const auto gap = buy ? best->price_atoms - order.limit_price_atoms : order.limit_price_atoms - best->price_atoms;
            // A resting order does not chase the market; it waits for the price to come back.
            if (gap > 0)
                lines.push_back(std::format("  the market moved away: the price must {} {} {} ({}.{:02}%) to reach us",
                    buy ? "fall" : "rise", price(gap), quote, gap * 10000 / best->price_atoms / 100,
                    gap * 10000 / best->price_atoms % 100));
            else
                lines.push_back("  ahead of the best price: first in line at a new level");
        }
    }
    const auto average = accounting::average_cost_price(balances, session.account().position(), spec());
    if (open_orders.empty() && available_ && risk.state() == execution::TradingState::normal) {
        if (balances.base_total > 0 && relative)
            lines.push_back(std::format("{}▶{} Holding {} {}; selling at ≥ {} ({} above the purchase price)", cyan, reset,
                base_qty(balances.base_total), base,
                average ? price(amount_multiply_divide(*average, 1000000 + relative->take_profit_ppm, 1000000, true)) : "?",
                rate(relative->take_profit_ppm)));
        else if (balances.base_total > 0)
            lines.push_back(std::format("{}▶{} Holding {} {}; waiting for a sell price of at least {}", cyan, reset,
                base_qty(balances.base_total), base, price(scenario_.strategy->sell_price_atoms)));
        else if (const auto* learner = dynamic_cast<const strategy::MeanReversionBase*>(session.strategy()); learner && !learner->warm())
            lines.push_back(std::format("{}▶{} Learning the market before trading (warm-up)", cyan, reset));
        else if (learner && ask)
            lines.push_back(std::format("{}▶{} Waiting for a dip: buy at ≤ {}{}{} · ask now {} ({} above)", cyan, reset,
                bold, price(*learner->entry_price()), reset, price(ask->price_atoms),
                price(std::max<std::int64_t>(0, ask->price_atoms - *learner->entry_price()))));
        else if (ask && ask->price_atoms > scenario_.strategy->buy_price_atoms)
            lines.push_back(std::format("{}▶{} Waiting to buy: the best ask {} is above our buy price {}", cyan, reset,
                price(ask->price_atoms), price(scenario_.strategy->buy_price_atoms)));
        else
            lines.push_back(std::format("{}▶{} Ready to buy", cyan, reset));
    }
    // The strategy's own view of the market: warm-up progress or its moving average.
    if (const auto* learner = dynamic_cast<const strategy::MeanReversionBase*>(session.strategy())) {
        if (learner->warm())
            lines.push_back(std::format("  average of the last {}: {}", window_text(relative->window_ns),
                price(*learner->average_price())));
        else
            lines.push_back("  " + learner->status());
    } else if (const auto* policy = session.strategy(); policy && !policy->status().empty()) {
        lines.push_back("  " + policy->status());
    }
    if (relative) {
        lines.push_back(std::format("{}rules: buy {} below the {} average · sell {} above cost{}", dim,
            rate(relative->entry_below_ppm), window_text(relative->window_ns), rate(relative->take_profit_ppm), reset));
        lines.push_back(std::format("{}       never at a loss · {} {} per order · up to {} {} per buy{}", dim,
            base_qty(relative->quantity_atoms), base, quote_amt(relative->buy_budget_quote_atoms), quote, reset));
    } else {
        const auto& s = *scenario_.strategy;
        lines.push_back(std::format("{}rules: buy at ≤ {} · sell at ≥ {}, never below cost{}", dim,
            price(s.buy_price_atoms), price(s.sell_price_atoms), reset));
        lines.push_back(std::format("{}       {} {} per order · up to {} {} per buy{}", dim,
            base_qty(s.quantity_atoms), base, quote_amt(s.buy_budget_quote_atoms), quote, reset));
    }
    const bool maker = scenario_.strategy_type == "threshold_maker" || scenario_.strategy_type == "mean_reversion_maker";
    lines.push_back(std::format("{}       {} · fee {} of each trade{}", dim,
        maker ? "limit orders that wait in the book" : "market orders that take the best price",
        rate(maker ? scenario_.config.maker_fee_ppm : scenario_.config.fee_ppm), reset));
    return lines;
}

std::vector<std::string> LiveDashboard::strategies_panel() const
{
    const auto& session = *session_;
    const auto& base = spec().base_asset;
    const auto& quote = spec().quote_asset;
    std::vector<std::string> lines;
    const auto& risk = session.risk();
    if (stopped_) {
        lines.push_back(std::format("{}■ Session stopped{}: open orders are being cancelled, results saved next", yellow, reset));
    } else if (risk.state() != execution::TradingState::normal) {
        lines.push_back(std::format("{}■ Account risk limit reached: {}{}", red,
            risk.state() == execution::TradingState::halted ? "no more orders" : "only selling is allowed", reset));
    } else if (!available_) {
        lines.push_back(std::format("{}■ Waiting for market data{} (connecting or resynchronizing); no new orders", yellow, reset));
    }
    const auto mark = session.mark();
    for (const auto& v : session.strategies()) {
        const auto& b = v.ledger.balances;
        const auto& p = v.ledger.position;
        std::int64_t pnl = p.realized_pnl_quote;
        if (mark) pnl = accounting::value_at(b, p, mark->price_atoms, spec()).total_pnl_quote;
        const auto open = session.open_orders(v.id);
        std::string action;
        if (v.risk.state() == execution::TradingState::halted) action = std::format("{}HALTED{}", red, reset);
        else if (v.risk.state() == execution::TradingState::reduce_only) action = std::format("{}reduce-only{}", yellow, reset);
        else if (!open.empty()) {
            const auto& ord = open.front().order;
            const auto left = ord.quantity_atoms - open.front().filled_quantity_atoms;
            action = ord.type == OrderType::limit
                ? std::format("{} {} @ {}", ord.side == Side::buy ? "bid" : "ask", base_qty(left), price(ord.limit_price_atoms))
                : std::format("{} {} mkt", ord.side == Side::buy ? "buy" : "sell", base_qty(left));
        } else if (b.base_total > 0) {
            action = std::format("holding {} {}", base_qty(b.base_total), base);
        } else if (const auto* learner = dynamic_cast<const strategy::MeanReversionBase*>(v.policy); learner && !learner->warm()) {
            action = "warming up";
        } else if (learner && learner->entry_price()) {
            action = std::format("buy ≤ {}", price(*learner->entry_price()));
        } else {
            action = "watching";
        }
        lines.push_back(std::format("{}[{}]{} {} {} · {} {} cash · {}", bold, v.id, reset,
            colored(pnl, signed_quote_amt(pnl)), quote, quote_amt(b.available_quote()), quote, action));
    }
    return lines;
}

std::vector<std::string> LiveDashboard::market_panel() const
{
    const auto& session = *session_;
    const auto& base = spec().base_asset;
    const auto& quote = spec().quote_asset;
    const auto& book = session.book();
    auto asks = book.ask_depth(), bids = book.bid_depth();
    if (asks.size() > book_levels) asks.resize(book_levels);
    if (bids.size() > book_levels) bids.resize(book_levels);
    if (asks.empty() || bids.empty()) return {std::format("{}no order book yet{}", dim, reset)};
    std::int64_t largest = 1;
    for (const auto& level : asks) largest = std::max(largest, level.quantity_atoms);
    for (const auto& level : bids) largest = std::max(largest, level.quantity_atoms);
    // Our resting limit orders by side and price, plus strategy IDs in multi-strategy mode.
    struct OwnLevel { std::int64_t quantity = 0; std::string tags; };
    std::map<std::pair<Side, std::int64_t>, OwnLevel> ours;
    for (const auto& open : session.open_orders()) {
        if (open.order.type != OrderType::limit) continue;
        auto& entry = ours[{open.order.side, open.order.limit_price_atoms}];
        entry.quantity += open.order.quantity_atoms - open.filled_quantity_atoms;
        if (!open.subledger.empty() && entry.tags.find(open.subledger) == std::string::npos)
            entry.tags += (entry.tags.empty() ? "" : "+") + open.subledger;
    }
    const auto row = [&](const Level& level, Side side) {
        const auto bar = static_cast<std::size_t>(std::max<std::int64_t>(1, level.quantity_atoms * 24 / largest));
        const auto found = ours.find({side == Side::sell ? Side::sell : Side::buy, level.price_atoms});
        const auto owner = (found == ours.end() || found->second.tags.empty()) ? std::string()
            : std::format(" [{}]", found->second.tags);
        const auto mark = found == ours.end() ? std::string()
            : std::format("  {}◀ our {} {}{}{}", bold, side == Side::sell ? "ask" : "bid", base_qty(found->second.quantity), owner, reset);
        return std::format("{}{:>12}{}  {:>11}  {}{}{}{}", side == Side::sell ? red : green, price(level.price_atoms), reset,
            base_qty(level.quantity_atoms), side == Side::sell ? red : green, repeat("█", bar), reset, mark);
    };
    std::vector<std::string> lines;
    lines.push_back(std::format("{}{:>12}  {:>11}  sellers above, buyers below{}", dim,
        "price " + quote, "size " + base, reset));
    for (auto level = asks.rbegin(); level != asks.rend(); ++level) lines.push_back(row(*level, Side::sell));
    lines.push_back(std::format("{}{:>12}  spread {} {}{}", dim, "",
        price(asks.front().price_atoms - bids.front().price_atoms), quote, reset));
    for (const auto& level : bids) lines.push_back(row(level, Side::buy));
    // Orders outside the shown levels are named, so they never silently disappear.
    for (const auto& [key, info] : ours) {
        const auto& [side, at] = key;
        const bool shown = side == Side::sell ? at <= asks.back().price_atoms : at >= bids.back().price_atoms;
        if (!shown) {
            const auto owner = info.tags.empty() ? std::string() : std::format(" [{}]", info.tags);
            lines.push_back(std::format("{}our {} {} {}{} at {} is {} the shown levels{}", dim,
                side == Side::sell ? "ask" : "bid", base_qty(info.quantity), base, owner, price(at),
                side == Side::sell ? "above" : "below", reset));
        }
    }
    return lines;
}

std::vector<std::string> LiveDashboard::money_panel() const
{
    const auto& base = spec().base_asset;
    const auto& quote = spec().quote_asset;
    const auto& balances = session_->account().balances();
    const auto average = accounting::average_cost_price(balances, session_->account().position(), spec());
    std::vector<std::string> lines{
        std::format("{:<4} {:>14}   {}free {}{} · locked in orders {}", quote, quote_amt(balances.quote_total), dim, reset,
            quote_amt(balances.available_quote()), quote_amt(balances.quote_reserved)),
        std::format("{:<4} {:>14}   {}free {}{} · locked in orders {}", base, base_qty(balances.base_total), dim, reset,
            base_qty(balances.available_base()), base_qty(balances.base_reserved)),
    };
    if (!session_->strategies().empty()) {
        const auto& unalloc = session_->account().unallocated().balances;
        if (unalloc.quote_total > 0 || unalloc.base_total > 0)
            lines.push_back(std::format("{}     unallocated reserve: {} {} · {} {}{}", dim,
                quote_amt(unalloc.quote_total), quote, base_qty(unalloc.base_total), base, reset));
    }
    if (average) lines.push_back(std::format("{}     bought at {} on average, fees included{}", dim, price(*average), reset));
    return lines;
}

void LiveDashboard::render()
{
    if (!session_) return;
    std::vector<std::string> lines;
    // Title row: what this is, whether data flows, and how long is left.
    // Box-drawing lines are one column in every terminal font, unlike most block symbols.
    constexpr std::int64_t bar = 12;
    const auto progress = duration_ns_ <= 0 ? 0 : static_cast<std::size_t>(std::min<std::int64_t>(bar, now_ns_ * bar / duration_ns_));
    const auto title = std::format("{}tickforge · LIVE PAPER TRADING · {}{}", bold, spec().symbol, reset);
    const auto state = std::format("{}● {}{}  {} / {} {}{}{}{}{}", available_ ? green : yellow,
        stopped_ ? "stopped" : available_ ? "live" : "no data", reset, clock_text(now_ns_), clock_text(duration_ns_), cyan, repeat("━", progress),
        dim, repeat("─", bar - progress), reset);
    lines.push_back(title + std::string(width > columns(title) + columns(state) ? width - columns(title) - columns(state) : 1, ' ') + state);
    lines.push_back(std::format("{}virtual money only: nothing is sent to the exchange{}", dim, reset));
    for (const auto& line : panel("RESULT", result_panel())) lines.push_back(line);
    const bool multi = !session_->strategies().empty();
    for (const auto& line : panel(multi ? "STRATEGIES" : "BOT", multi ? strategies_panel() : status_panel()))
        lines.push_back(line);
    for (const auto& line : panel("MARKET", market_panel())) lines.push_back(line);
    for (const auto& line : panel("WALLET", money_panel())) lines.push_back(line);
    std::vector<std::string> activity(recent_.begin(), recent_.end());
    if (activity.empty()) activity.push_back(std::format("{}nothing yet{}", dim, reset));
    for (const auto& line : panel("ACTIVITY", activity)) lines.push_back(line);
    lines.push_back(std::format("{}Ctrl+C{} {} stop and save: open orders are cancelled, results are written{}", bold,
        reset, dim, reset));

    std::string frame = "\x1b[H";
    for (const auto& line : lines) frame += line + "\x1b[K\n";
    frame += "\x1b[J";
    write_console(frame);
    if (std::fflush(stdout) != 0) throw std::runtime_error("console flush failed");
}
} // namespace tickforge::app
