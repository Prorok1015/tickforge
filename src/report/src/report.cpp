#include <tickforge/report/report.hpp>
#include <tickforge/core/units.hpp>
#include <tickforge/core/version.hpp>
#include <algorithm>
#include <sstream>
#include <stdexcept>

namespace tickforge::report {
namespace {
std::string_view status_name(OrderStatus status)
{
    switch (status) {
    case OrderStatus::rejected: return "rejected";
    case OrderStatus::filled: return "filled";
    case OrderStatus::partially_filled: return "partially_filled";
    case OrderStatus::cancelled: return "cancelled";
    case OrderStatus::open: return "open";
    }
    throw std::logic_error("unknown order status");
}

std::string_view side_name(Side side) { return side == Side::buy ? "buy" : "sell"; }

constexpr std::int64_t second_ns = 1'000'000'000;

// Half of `twice` atoms as an exact decimal: one more digit only when it is odd.
std::string format_half(std::int64_t twice, int decimals)
{
    return twice % 2 == 0 ? format_atoms(twice / 2, decimals) : format_atoms(twice * 5, decimals + 1);
}

toml::array integers(const std::vector<std::int64_t>& values, std::size_t from = 0)
{
    toml::array out;
    for (auto i = from; i < values.size(); ++i) out.push_back(values[i]);
    return out;
}

toml::array decimals(const std::vector<std::int64_t>& values, const auto& format, std::size_t from = 0)
{
    toml::array out;
    for (auto i = from; i < values.size(); ++i) out.push_back(format(values[i]));
    return out;
}

toml::array gap_list(const Gaps& gaps)
{
    toml::array out;
    for (const auto& gap : gaps.list()) {
        toml::table entry{{"from", gap.from}};
        if (gap.to) entry.insert("to", *gap.to);
        out.push_back(std::move(entry));
    }
    return out;
}
} // namespace

void Gaps::missing(std::int64_t second)
{
    if (open_) return;
    gaps_.push_back({second, std::nullopt});
    open_ = true;
}

void Gaps::present(std::int64_t second)
{
    if (!open_) return;
    gaps_.back().to = second;
    open_ = false;
}

void Candles::add(std::int64_t second, std::int64_t mid2, std::int64_t bid_atoms)
{
    gaps.present(second);
    if (t.empty() || t.back() != second) {
        t.push_back(second);
        open2.push_back(mid2);
        high2.push_back(mid2);
        low2.push_back(mid2);
        close2.push_back(mid2);
        bid.push_back(bid_atoms);
        return;
    }
    high2.back() = std::max(high2.back(), mid2);
    low2.back() = std::min(low2.back(), mid2);
    close2.back() = mid2;
    bid.back() = bid_atoms;
}

void EquityRows::add(std::int64_t second, std::int64_t equity_atoms, std::int64_t pnl_atoms,
                     std::int64_t unrealized_atoms)
{
    gaps.present(second);
    if (t.empty() || t.back() != second) {
        t.push_back(second);
        equity.push_back(equity_atoms);
        pnl.push_back(pnl_atoms);
        unrealized.push_back(unrealized_atoms);
        return;
    }
    equity.back() = equity_atoms;
    pnl.back() = pnl_atoms;
    unrealized.back() = unrealized_atoms;
}

void ReplayJournal::on_market(const MarketEvent& event, bool available, std::optional<Level> bid,
                              std::optional<Level> ask)
{
    // Session (elapsed) time, as everywhere in the engine: a replay buckets the same way
    // on every machine. The Unix start only labels the axis.
    const auto second = event.time.receive_elapsed_ns / second_ns;
    if (!start_unix_ns_) start_unix_ns_ = event.time.receive_unix_ns;
    if (prices_.size() < config_.instrument_count()) prices_.resize(config_.instrument_count());
    auto& candles = prices_.at(event.instrument);
    if (!available) candles.gaps.missing(second);
    else if (bid && ask) candles.add(second, bid->price_atoms + ask->price_atoms, bid->price_atoms);
    if (!session_) return;
    if (!initial_equity_) initial_equity_ = session_->initial_equity();
    // Equity is charted only while every book is trusted: a stale mark is not drawn.
    bool trusted = true;
    for (std::size_t i = 0; i < config_.instrument_count(); ++i)
        trusted = trusted && session_->available(static_cast<InstrumentId>(i));
    const auto valuation = trusted ? session_->valuation() : std::nullopt;
    if (valuation)
        equity_.add(second, valuation->equity_quote, valuation->total_pnl_quote, valuation->unrealized_pnl_quote);
    else
        equity_.gaps.missing(second);
}

toml::table ReplayJournal::series(int home_decimals) const
{
    SeriesCursor everything;
    return series_since(home_decimals, everything);
}

toml::table ReplayJournal::series_since(int home_decimals, SeriesCursor& from) const
{
    const auto start = [](std::size_t sent) { return sent == 0 ? std::size_t{0} : sent - 1; };
    from.prices.resize(prices_.size(), 0);
    toml::table out;
    if (start_unix_ns_) out.insert("start_unix_ns", std::to_string(*start_unix_ns_));
    if (initial_equity_) out.insert("initial_equity", format_atoms(*initial_equity_, home_decimals));
    toml::array prices;
    for (std::size_t i = 0; i < prices_.size(); ++i) {
        const auto& spec = config_.instrument_at(static_cast<InstrumentId>(i));
        const auto& c = prices_[i];
        const auto mid = [&](std::int64_t twice) { return format_half(twice, spec.price_decimals); };
        const auto price = [&](std::int64_t atoms) { return format_atoms(atoms, spec.price_decimals); };
        const auto first = start(from.prices[i]);
        prices.push_back(toml::table{
            {"symbol", spec.symbol}, {"t", integers(c.t, first)}, {"open", decimals(c.open2, mid, first)},
            {"high", decimals(c.high2, mid, first)}, {"low", decimals(c.low2, mid, first)},
            {"close", decimals(c.close2, mid, first)}, {"bid", decimals(c.bid, price, first)},
            {"gaps", gap_list(c.gaps)}});
        from.prices[i] = c.t.size();
    }
    out.insert("prices", std::move(prices));
    out.insert("equity", equity_since(home_decimals, from.equity));
    return out;
}

toml::table ReplayJournal::equity_since(int home_decimals, std::size_t& from) const
{
    const auto first = from == 0 ? std::size_t{0} : from - 1;
    const auto money = [&](std::int64_t atoms) { return format_atoms(atoms, home_decimals); };
    const auto signed_money = [&](std::int64_t atoms) { return signed_format_atoms(atoms, home_decimals); };
    toml::table out{
        {"t", integers(equity_.t, first)}, {"equity", decimals(equity_.equity, money, first)},
        {"pnl", decimals(equity_.pnl, signed_money, first)},
        {"unrealized", decimals(equity_.unrealized, signed_money, first)}, {"gaps", gap_list(equity_.gaps)}};
    from = equity_.t.size();
    return out;
}

void ReplayJournal::on_report(const execution::OrderReport& report, const EventTime& submitted,
                              std::string_view signal, bool first)
{
    const auto& spec = config_.instrument_at(report.order.instrument);
    const auto& result = report.result;
    requests_ += first ? 1 : 0;
    toml::table order{
        {"event", std::to_string(submitted.ordinal)}, {"id", std::to_string(report.order.id)},
        {"symbol", spec.symbol}, {"side", side_name(report.order.side)}, {"signal", signal},
        {"type", report.order.type == OrderType::limit ? "limit" : "market"},
        {"status", status_name(result.status)}, {"reason", result.reason},
        {"quantity", format_atoms(report.order.quantity_atoms, spec.quantity_decimals)},
        {"remaining", format_atoms(result.remaining_quantity_atoms, spec.quantity_decimals)},
        {"submitted_ns", std::to_string(submitted.receive_elapsed_ns)},
        {"reported_ns", std::to_string(report.reported_ns)}};
    if (report.order.type == OrderType::limit)
        order.insert("limit_price", format_atoms(report.order.limit_price_atoms, spec.price_decimals));
    orders_.push_back(std::move(order));
    for (const auto& fill : result.fills) {
        fills_.push_back(toml::table{
            {"id", std::to_string(fill.id)}, {"order", std::to_string(fill.order_id)},
            {"symbol", spec.symbol}, {"side", side_name(fill.side)},
            {"executed_ns", std::to_string(report.executed_ns)},
            {"price", format_atoms(fill.price_atoms, spec.price_decimals)},
            {"quantity", format_atoms(fill.quantity_atoms, spec.quantity_decimals)},
            {"fee", format_atoms(fill.fee_quote_atoms, spec.quote_decimals)}, {"fee_asset", spec.quote_asset},
            {"price_atoms", std::to_string(fill.price_atoms)},
            {"quantity_atoms", std::to_string(fill.quantity_atoms)},
            {"fee_atoms", std::to_string(fill.fee_quote_atoms)},
            {"liquidity", fill.liquidity == Liquidity::maker ? "maker" : "taker"}});
    }
}

toml::table replay_body(const scenario::PaperScenario& scenario, const engine::Session& session,
                        const ReplayJournal& journal, std::int64_t events)
{
    const auto home = scenario.home_spec();
    const auto valuation = session.valuation();
    const auto& account = session.account();
    toml::array balances;
    const auto add_balance = [&](std::string_view asset, std::int64_t atoms, std::string amount) {
        balances.push_back(toml::table{{"asset", asset}, {"atoms", std::to_string(atoms)}, {"amount", std::move(amount)}});
    };
    if (account.multi_asset()) {
        for (const auto& [asset, holding] : account.assets())
            add_balance(asset, holding.total, format_atoms(holding.total, holding.decimals));
    } else {
        const auto& balance = account.balances();
        add_balance(home.quote_asset, balance.quote_total, format_atoms(balance.quote_total, home.quote_decimals));
        add_balance(home.base_asset, balance.base_total, format_atoms(balance.base_total, home.quantity_decimals));
    }
    toml::table body{
        {"events", std::to_string(events)}, {"requests", std::to_string(journal.requests())},
        {"symbols", scenario.config.instrument_count() == 1 ? home.symbol : "Multiple instruments"},
        {"home_asset", home.quote_asset},
        {"balances", std::move(balances)}, {"orders", journal.orders()}, {"fills", journal.fills()},
        {"series", journal.series(home.quote_decimals)},
    };
    // Without a trusted bid the position has no value: the keys are absent, not zero.
    if (valuation) {
        body.insert("equity", format_atoms(valuation->equity_quote, home.quote_decimals));
        body.insert("pnl", signed_format_atoms(valuation->total_pnl_quote, home.quote_decimals));
    }
    return body;
}

void seal(toml::table& report, std::string_view kind)
{
    report.insert_or_assign("format", "tickforge-report");
    report.insert_or_assign("version", 1);
    report.insert_or_assign("kind", kind);
    report.insert_or_assign("engine", toml::table{{"version", std::string(tickforge::version())}});
}

toml::table input_file(std::string_view name, std::string_view content)
{
    return toml::table{{"name", name}, {"bytes", static_cast<std::int64_t>(content.size())},
                       {"sha256", sha256_hex(content)}};
}

std::string to_json(const toml::table& report)
{
    std::ostringstream output;
    output << toml::json_formatter{report};
    return std::move(output).str();
}
} // namespace tickforge::report
