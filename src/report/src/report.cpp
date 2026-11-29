#include <tickforge/report/report.hpp>
#include <tickforge/core/units.hpp>
#include <tickforge/core/version.hpp>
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
} // namespace

void ReplayJournal::on_report(const execution::OrderReport& report, const EventTime& submitted,
                              std::string_view signal, bool first)
{
    const auto& spec = config_.instrument_at(report.order.instrument);
    const auto& result = report.result;
    requests_ += first ? 1 : 0;
    orders_.push_back(toml::table{
        {"event", std::to_string(submitted.ordinal)}, {"id", std::to_string(report.order.id)},
        {"symbol", spec.symbol}, {"side", side_name(report.order.side)}, {"signal", signal},
        {"status", status_name(result.status)}, {"reason", result.reason},
        {"quantity", format_atoms(report.order.quantity_atoms, spec.quantity_decimals)},
        {"remaining", format_atoms(result.remaining_quantity_atoms, spec.quantity_decimals)},
        {"reported_ns", std::to_string(report.reported_ns)}});
    for (const auto& fill : result.fills) {
        fills_.push_back(toml::table{
            {"id", std::to_string(fill.id)}, {"order", std::to_string(fill.order_id)},
            {"symbol", spec.symbol}, {"side", side_name(fill.side)},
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
