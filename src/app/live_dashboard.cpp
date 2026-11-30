#include "live_dashboard.hpp"
#include <algorithm>
#include <cstdio>
#include <format>

namespace tickforge::app {
namespace {
constexpr std::size_t width = 80;
constexpr std::size_t recent_lines = 7;
constexpr std::size_t book_levels = 5;
constexpr std::size_t multi_book_levels = 2;
constexpr std::int64_t redraw_ns = 200000000;
constexpr auto red = "\x1b[31m", green = "\x1b[32m", yellow = "\x1b[33m", cyan = "\x1b[36m";
constexpr auto bold = "\x1b[1m", dim = "\x1b[2m", reset = "\x1b[0m";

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

std::vector<std::string> wrap(std::string text, std::size_t limit)
{
    std::vector<std::string> pieces;
    while (columns(text) > limit) {
        std::size_t count = 0, cut = std::string::npos, hard = text.size();
        std::string style, style_at_cut;
        bool words = false;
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
        const auto end = cut == std::string::npos ? hard : cut;
        pieces.push_back(text.substr(0, end) + reset);
        text = style_at_cut + "  " + text.substr(cut == std::string::npos ? end : cut + 1);
    }
    pieces.push_back(std::move(text));
    return pieces;
}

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


const char* color(live_view::Tone tone)
{
    switch (tone) {
    case live_view::Tone::good: return green;
    case live_view::Tone::bad: return red;
    case live_view::Tone::warn: return yellow;
    case live_view::Tone::accent: return cyan;
    case live_view::Tone::muted: return dim;
    case live_view::Tone::plain: break;
    }
    return "";
}

std::string colored(const live_view::Signed& value)
{
    return std::format("{}{}{}", value.sign > 0 ? green : value.sign < 0 ? red : "", value.text, reset);
}

// A bot line as the terminal shows it: what the bot does now gets a cyan ▶.
std::string bot_line(const live_view::Line& line)
{
    if (line.tone == live_view::Tone::accent) return std::format("{}▶{} {}", cyan, reset, line.text);
    if (line.tone == live_view::Tone::plain) return line.text;
    return std::format("{}{}{}", color(line.tone), line.text, reset);
}
} // namespace

LiveDashboard::LiveDashboard(const PaperScenario& scenario, PaperJournal& journal, Screen& screen, std::int64_t duration_ns)
    : scenario_(scenario), journal_(journal), view_(scenario, recent_lines), duration_ns_(duration_ns), screen_(screen)
{
}

void LiveDashboard::close()
{
    if (!screen_.is_open()) return;
    render();
    screen_.close();
}

void LiveDashboard::note(std::string_view text) { view_.note(text); }

void LiveDashboard::on_market(const MarketEvent& event, bool available, std::optional<Level> bid, std::optional<Level> ask)
{
    journal_.on_market(event, available, bid, ask);
    view_.on_market(event, available, bid, ask);
    const auto now = view_.now_ns();
    if (screen_.is_open() && (last_draw_ns_ < 0 || now - last_draw_ns_ >= redraw_ns)) {
        render();
        last_draw_ns_ = now;
    }
}

void LiveDashboard::on_report(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal,
                              bool first)
{
    journal_.on_report(report, submitted, signal, first);
    view_.on_report(report, submitted, signal, first);
}

void LiveDashboard::on_request(const EventTime& time, const Order& order) { journal_.on_request(time, order); }
void LiveDashboard::on_accepted(const EventTime& time, const Order& order) { journal_.on_accepted(time, order); }

void LiveDashboard::on_risk(const EventTime& time, std::size_t cancelled)
{
    journal_.on_risk(time, cancelled);
    view_.on_risk(time, cancelled);
}

void LiveDashboard::on_strategy_risk(const EventTime& time, std::string_view strategy_id, std::size_t cancelled)
{
    journal_.on_strategy_risk(time, strategy_id, cancelled);
    view_.on_strategy_risk(time, strategy_id, cancelled);
}

void LiveDashboard::on_signal(const EventTime& time, const strategy::Place& place)
{
    journal_.on_signal(time, place);
    view_.on_signal(time, place);
}

void LiveDashboard::on_cancel(const EventTime& time, std::int64_t order_id, bool requested)
{
    journal_.on_cancel(time, order_id, requested);
    view_.on_cancel(time, order_id, requested);
}

void LiveDashboard::on_notice(const EventTime& time, std::string_view text)
{
    journal_.on_notice(time, text);
    view_.on_notice(time, text);
}

std::vector<std::string> LiveDashboard::result_panel() const
{
    const auto r = view_.result();
    return {
        std::format("{}{} {}{}  {}{}{}   = closed trades {}  + open position {}", bold, colored(r.total), r.asset, reset,
            r.total.sign > 0 ? green : r.total.sign < 0 ? red : "", r.percent, reset, colored(r.closed), colored(r.open)),
        std::format("{}worth {} {} · started with {} · {} round trips{}", dim, r.equity, r.asset, r.start, r.round_trips,
            reset),
        std::format("{}fees paid {}{} {} = {} of the starting money{}, already in the result{}", dim, reset, r.fees,
            r.asset, r.fees_percent, dim, reset),
    };
}

std::vector<std::string> LiveDashboard::bot_panel() const
{
    const auto bot = view_.bot();
    std::vector<std::string> lines;
    if (bot.banner) lines.push_back(std::format("{}■ {}{}", color(bot.banner->tone), bot.banner->text, reset));
    for (const auto& line : bot.lines) lines.push_back(bot_line(line));
    const auto asset = scenario_.home_spec().quote_asset;
    for (const auto& row : bot.strategies)
        lines.push_back(std::format("{}[{}]{} {} {} · {} {} cash · {}", bold, row.id, reset, colored(row.pnl), asset,
            row.cash, asset, row.action.tone == live_view::Tone::plain ? row.action.text
                : std::format("{}{}{}", color(row.action.tone), row.action.text, reset)));
    return lines;
}

std::vector<std::string> LiveDashboard::market_panel() const
{
    const bool multi = scenario_.config.instrument_count() > 1;
    const auto markets = view_.markets(multi ? multi_book_levels : book_levels);
    std::vector<std::string> lines;
    for (const auto& market : markets) {
        std::int64_t largest = 1;
        for (const auto& level : market.asks) largest = std::max(largest, level.size_atoms);
        for (const auto& level : market.bids) largest = std::max(largest, level.size_atoms);
        if (multi) {
            if (!market.spread) {
                lines.push_back(std::format("{}{:<10}{}  {}waiting for snapshot…{}", bold, market.symbol, reset, dim, reset));
                continue;
            }
            lines.push_back(std::format("{}{:<10}{}  {}{}{}  {}spread {} {} · size in {}{}", bold, market.symbol, reset,
                market.live ? green : yellow, market.live ? "● live" : "● sync", reset, dim, *market.spread,
                market.quote_asset, market.base_asset, reset));
            const auto row = [&](const live_view::BookLevel& level, bool ask) {
                const auto bar = static_cast<std::size_t>(std::max<std::int64_t>(1, level.size_atoms * 18 / largest));
                return std::format("  {}{} {:>13}{}  {:>11}  {}{}{}", ask ? red : green, ask ? "ask" : "bid", level.price,
                    reset, level.size, ask ? red : green, repeat("█", bar), reset);
            };
            for (auto level = market.asks.rbegin(); level != market.asks.rend(); ++level) lines.push_back(row(*level, true));
            for (const auto& level : market.bids) lines.push_back(row(level, false));
            continue;
        }
        if (!market.spread) return {std::format("{}no order book yet{}", dim, reset)};
        const auto row = [&](const live_view::BookLevel& level, bool ask) {
            const auto bar = static_cast<std::size_t>(std::max<std::int64_t>(1, level.size_atoms * 24 / largest));
            const auto owner = !level.ours || level.ours->tags.empty() ? std::string() : std::format(" [{}]", level.ours->tags);
            const auto mark = !level.ours ? std::string()
                : std::format("  {}◀ our {} {}{}{}", bold, ask ? "ask" : "bid", level.ours->quantity, owner, reset);
            return std::format("{}{:>12}{}  {:>11}  {}{}{}{}", ask ? red : green, level.price, reset, level.size,
                ask ? red : green, repeat("█", bar), reset, mark);
        };
        lines.push_back(std::format("{}{:>12}  {:>11}  sellers above, buyers below{}", dim, "price " + market.quote_asset,
            "size " + market.base_asset, reset));
        for (auto level = market.asks.rbegin(); level != market.asks.rend(); ++level) lines.push_back(row(*level, true));
        lines.push_back(std::format("{}{:>12}  spread {} {}{}", dim, "", *market.spread, market.quote_asset, reset));
        for (const auto& level : market.bids) lines.push_back(row(level, false));
        for (const auto& line : market.outside) lines.push_back(std::format("{}{}{}", dim, line.text, reset));
    }
    return lines;
}

std::vector<std::string> LiveDashboard::money_panel() const
{
    const auto wallet = view_.wallet();
    const bool multi = session_ && session_->account().multi_asset();
    std::vector<std::string> lines;
    for (const auto& row : wallet.rows) {
        if (multi)
            lines.push_back(std::format("{:<5} {:>14}   {}free {}{} · locked {}{}", row.asset, row.total, dim, reset,
                row.free, row.locked, row.extra.empty() ? std::string() : " · " + row.extra));
        else
            lines.push_back(std::format("{:<4} {:>14}   {}free {}{} · locked in orders {}", row.asset, row.total, dim,
                reset, row.free, row.locked));
    }
    for (const auto& note : wallet.notes) lines.push_back(std::format("{}     {}{}", dim, note.text, reset));
    return lines;
}

void LiveDashboard::render()
{
    if (!session_) return;
    std::vector<std::string> lines;
    constexpr std::int64_t bar = 12;
    const auto now = view_.now_ns();
    const bool available = view_.available();
    const auto progress = duration_ns_ <= 0 ? 0 : static_cast<std::size_t>(std::min<std::int64_t>(bar, now * bar / duration_ns_));
    std::string symbols;
    for (const auto& s : scenario_.symbols()) symbols += (symbols.empty() ? "" : " · ") + s;
    const auto title = std::format("{}tickforge · LIVE PAPER TRADING · {}{}", bold, symbols, reset);
    const auto state = std::format("{}● {}{}  {} / {} {}{}{}{}{}", available ? green : yellow,
        view_.stopped() ? "stopped" : available ? "live" : "no data", reset, live_view::LiveView::clock_text(now),
        live_view::LiveView::clock_text(duration_ns_), cyan, repeat("━", progress), dim, repeat("─", bar - progress), reset);
    lines.push_back(title + std::string(width > columns(title) + columns(state) ? width - columns(title) - columns(state) : 1, ' ') + state);
    lines.push_back(std::format("{}virtual money only: nothing is sent to the exchange{}", dim, reset));
    for (const auto& line : panel("RESULT", result_panel())) lines.push_back(line);
    const bool portfolio = !session_->strategies().empty();
    for (const auto& line : panel(portfolio ? "STRATEGIES" : "BOT", bot_panel())) lines.push_back(line);
    for (const auto& line : panel("MARKET", market_panel())) lines.push_back(line);
    for (const auto& line : panel("WALLET", money_panel())) lines.push_back(line);
    std::vector<std::string> activity;
    for (const auto& entry : view_.activity())
        activity.push_back(std::format("{}{:>5}{}  {}{}{}", dim, entry.clock, reset, color(entry.line.tone), entry.line.text,
            reset));
    if (activity.empty()) activity.push_back(std::format("{}nothing yet{}", dim, reset));
    for (const auto& line : panel("ACTIVITY", activity)) lines.push_back(line);
    lines.push_back(std::format("{}Ctrl+C{} {} stop and save: open orders are cancelled, results are written{}", bold,
        reset, dim, reset));

    std::string frame;
    for (const auto& line : lines) frame += line + "\n";
    screen_.draw(frame);
}
} // namespace tickforge::app
