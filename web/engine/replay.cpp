#include "experiments.hpp"
#include "progress.hpp"
#include <tickforge/core/replay.hpp>
#include <tickforge/core/units.hpp>
#include <tickforge/core/version.hpp>
#include <tickforge/research/experiment.hpp>
#include <tickforge/scenario/paper_scenario.hpp>
#include <toml.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

#ifndef __EMSCRIPTEN__
#include <iostream>
#endif

namespace {
using namespace tickforge;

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

struct Journal final : engine::SessionObserver {
    explicit Journal(const execution::PaperConfig& config) : config(config) {}

    void on_report(const execution::OrderReport& report, const EventTime& submitted,
                   std::string_view signal, bool first) override
    {
        const auto& spec = config.instrument_at(report.order.instrument);
        const auto& result = report.result;
        requests += first ? 1 : 0;
        orders.push_back(toml::table{
            {"event", std::to_string(submitted.ordinal)}, {"id", std::to_string(report.order.id)},
            {"symbol", spec.symbol}, {"side", side_name(report.order.side)}, {"signal", signal},
            {"status", status_name(result.status)}, {"reason", result.reason},
            {"quantity", format_atoms(report.order.quantity_atoms, spec.quantity_decimals)},
            {"remaining", format_atoms(result.remaining_quantity_atoms, spec.quantity_decimals)},
            {"reported_ns", std::to_string(report.reported_ns)}});
        for (const auto& fill : result.fills) {
            fills.push_back(toml::table{
                {"id", std::to_string(fill.id)}, {"order", std::to_string(fill.order_id)},
                {"symbol", spec.symbol}, {"side", side_name(fill.side)},
                {"price", format_atoms(fill.price_atoms, spec.price_decimals)}, {"quantity", format_atoms(fill.quantity_atoms, spec.quantity_decimals)},
                {"fee", format_atoms(fill.fee_quote_atoms, spec.quote_decimals)}, {"fee_asset", spec.quote_asset},
                {"price_atoms", std::to_string(fill.price_atoms)},
                {"quantity_atoms", std::to_string(fill.quantity_atoms)},
                {"fee_atoms", std::to_string(fill.fee_quote_atoms)},
                {"liquidity", fill.liquidity == Liquidity::maker ? "maker" : "taker"}});
        }
    }

    const execution::PaperConfig& config;
    std::int64_t requests = 0;
    toml::array orders;
    toml::array fills;
};

toml::table run(const char* market_path, const char* config_path)
{
    const auto instruments = scenario::read_session_instruments(market_path);
    const auto config = scenario::load_paper_scenario(config_path, {}, instruments);
    if (!config.has_strategy()) throw std::runtime_error("Replay requires [strategy] or [[strategies]].");
    Journal journal(config.config);
    auto session = scenario::make_session(config, journal);
    std::ifstream market(market_path);
    if (!market) throw std::runtime_error("Could not open the recording.");
    // Progress is the share of the recording read, every few thousand events.
    const auto bytes = static_cast<double>(std::filesystem::file_size(market_path));
    std::int64_t events = 0;
    replay(market, [&](const MarketEvent& event) {
        session->on_event(event);
        events = event.time.ordinal;
        if (events % 5000 == 0)
            if (const auto read = market.tellg(); read >= 0) web::report_progress("replay", static_cast<double>(read), bytes);
    });
    web::report_progress("replay", bytes, bytes);
    session->finish();

    const auto home = config.home_spec();
    const auto valuation = session->valuation();
    const auto& account = session->account();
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
    toml::table report{
        {"events", std::to_string(events)}, {"requests", std::to_string(journal.requests)},
        {"symbols", config.config.instrument_count() == 1 ? home.symbol : "Multiple instruments"},
        {"home_asset", home.quote_asset},
        {"balances", std::move(balances)}, {"orders", std::move(journal.orders)}, {"fills", std::move(journal.fills)},
    };
    // Without a trusted bid the position has no value: the keys are absent, not zero.
    if (valuation) {
        report.insert("equity", format_atoms(valuation->equity_quote, home.quote_decimals));
        report.insert("pnl", signed_format_atoms(valuation->total_pnl_quote, home.quote_decimals));
    }
    return report;
}

// Report format v1 (docs/web-research.md): an envelope that names the format, its
// version, the kind of report, and the engine that produced it. The page adds the
// input hashes. Errors are not reports and carry only `error`.
const char* json_report(std::string_view kind, const auto& execute)
{
    static std::string result;
    toml::table report;
    try {
        report = execute();
        report.insert("format", "tickforge-report");
        report.insert("version", 1);
        report.insert("kind", kind);
        report.insert("engine", toml::table{{"version", std::string(tickforge::version())}});
    } catch (const std::exception& error) {
        report = toml::table{{"error", error.what()}};
    }
    std::ostringstream output;
    output << toml::json_formatter{report};
    result = std::move(output).str();
    return result.c_str();
}
// Checks inputs without running them: the strategy config against the recording's
// instruments (only its header is read), and the research file for compare/optimize.
// {"ok": true} or {"ok": false, "target": "recording"|"config"|"research", "error": "..."}.
toml::table validate(std::string_view kind, const char* config_path, const char* research_path,
                     const char* recording_path)
{
    const auto failure = [](std::string_view target, const std::exception& error) {
        return toml::table{{"ok", false}, {"target", target}, {"error", error.what()}};
    };
    std::vector<InstrumentSpec> instruments{btcusdt_legacy_spec()};
    if (*recording_path != '\0') {
        try {
            instruments = scenario::read_session_instruments(recording_path);
        } catch (const std::exception& error) {
            return failure("recording", error);
        }
    }
    try {
        if (!scenario::load_paper_scenario(config_path, {}, instruments).has_strategy())
            throw std::runtime_error("the config needs a [strategy] or [[strategies]] section");
    } catch (const std::exception& error) {
        return failure("config", error);
    }
    try {
        if (kind == "compare") research::load_assumptions(research_path);
        else if (kind == "optimize") research::load_search(research_path);
    } catch (const std::exception& error) {
        return failure("research", error);
    }
    return toml::table{{"ok", true}};
}
} // namespace

extern "C" const char* tickforge_validate(const char* kind, const char* config_path, const char* research_path,
                                          const char* recording_path)
{
    static std::string result;
    std::ostringstream output;
    output << toml::json_formatter{validate(kind, config_path, research_path, recording_path)};
    result = std::move(output).str();
    return result.c_str();
}

extern "C" const char* tickforge_replay(const char* market_path, const char* config_path)
{
    return json_report("replay", [&] { return run(market_path, config_path); });
}

extern "C" const char* tickforge_compare(const char* market_path, const char* config_path, const char* assumptions)
{
    return json_report("compare", [&] { return tickforge::web::compare(market_path, config_path, assumptions); });
}

extern "C" const char* tickforge_optimize(const char* train, const char* test, const char* config, const char* search)
{
    return json_report("optimize", [&] { return tickforge::web::optimize(train, test, config, search); });
}

#ifndef __EMSCRIPTEN__
int main(int argc, char** argv)
{
    if (argc == 3) {
        std::cout << tickforge_replay(argv[1], argv[2]) << '\n';
    } else if (argc == 5 && std::string_view(argv[1]) == "compare") {
        std::cout << tickforge_compare(argv[2], argv[3], argv[4]) << '\n';
    } else if (argc == 6 && std::string_view(argv[1]) == "optimize") {
        std::cout << tickforge_optimize(argv[2], argv[3], argv[4], argv[5]) << '\n';
    } else if (argc == 6 && std::string_view(argv[1]) == "validate") {
        std::cout << tickforge_validate(argv[2], argv[3], argv[4], argv[5]) << '\n';
    } else {
        std::cerr << "Usage: tickforge_web RECORDING CONFIG | compare RECORDING CONFIG ASSUMPTIONS"
                     " | optimize TRAIN TEST CONFIG SEARCH | validate KIND CONFIG RESEARCH RECORDING\n";
        return 2;
    }
}
#endif
