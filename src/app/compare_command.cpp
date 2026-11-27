#include "commands.hpp"
#include "paper_diagnostics.hpp"
#include "paper_journal.hpp"
#include "paper_reporter.hpp"
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/console/console.hpp>
#include <tickforge/core/amounts.hpp>
#include <tickforge/engine/session.hpp>
#include <tickforge/research/search.hpp>
#include <toml.hpp>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace tickforge::app {
namespace {
struct ScenarioSpec {
    std::string name;
    std::vector<std::string> scenario_overrides;
    std::vector<std::string> all_overrides;
    PaperScenario validated;
};

struct Assumptions {
    std::vector<ScenarioSpec> scenarios;
    std::size_t baseline = 0;
};

[[noreturn]] void fail(std::string_view key, std::string_view message)
{
    throw std::runtime_error(std::format("assumptions {}: {}", key, message));
}

void collect_overrides(const toml::table& table, const std::string& prefix, const std::string& label,
                       std::vector<std::string>& out)
{
    for (const auto& [key, node] : table) {
        const std::string name(key.str());
        if (prefix.empty() && name == "name") continue;
        const std::string dotted = prefix + name;
        const std::string where = label + "." + dotted;
        if (const auto* sub = node.as_table()) {
            if (sub->empty()) fail(where, "table must not be empty");
            collect_overrides(*sub, dotted + ".", label, out);
            continue;
        }
        if (prefix.empty())
            fail(where, "unknown key; write overrides inside tables, for example execution.fee = \"0.1%\"");
        if (const auto* text = node.as_string()) out.push_back(dotted + "=" + text->get());
        else if (const auto* integer = node.as_integer()) out.push_back(dotted + "=" + std::to_string(integer->get()));
        else if (const auto* flag = node.as_boolean()) out.push_back(dotted + "=" + (flag->get() ? "true" : "false"));
        else if (node.is_floating_point())
            fail(where, "write values as strings, for example \"0.10%\": TOML floats are inexact");
        else
            fail(where, "only single values inside tables can be overridden");
    }
}

Assumptions load_assumptions(const std::string& path)
{
    toml::table root;
    try {
        root = toml::parse_file(path);
    } catch (const toml::parse_error& error) {
        throw std::runtime_error(
            std::format("assumptions '{}' line {}: {}", path, error.source().begin.line, error.description()));
    }
    for (const auto& [key, node] : root) {
        static_cast<void>(node);
        if (key.str() != "version" && key.str() != "compare" && key.str() != "scenario")
            fail(key.str(), "unknown key");
    }
    if (root["version"].value<std::int64_t>() != 1) fail("version", "must be 1");

    std::optional<std::string> baseline_name;
    if (const auto* compare_node = root.get("compare")) {
        const auto* table = compare_node->as_table();
        if (!table) fail("compare", "must be a [compare] table");
        for (const auto& [key, node] : *table) {
            static_cast<void>(node);
            if (key.str() != "baseline") fail("compare." + std::string(key.str()), "unknown key");
        }
        if (const auto* node = table->get("baseline")) {
            const auto value = node->value<std::string>();
            if (!value || value->empty()) fail("compare.baseline", "must be a non-empty scenario name");
            baseline_name = *value;
        }
    }

    const auto* array = root["scenario"].as_array();
    if (!array || !root["scenario"].is_array_of_tables() || array->empty())
        fail("scenario", "at least one [[scenario]] table is required");

    Assumptions result;
    for (const auto& node : *array) {
        const auto index = std::format("scenario[{}]", result.scenarios.size());
        const auto* table = node.as_table();
        if (!table) fail(index, "must be a table");
        const auto name = (*table)["name"].value<std::string>();
        if (!name || name->empty()) fail(index + ".name", "is required and must be a non-empty string");
        for (const char c : *name)
            if (c == '\r' || c == '\n') fail(index + ".name", "must be a single line");
        for (const auto& existing : result.scenarios)
            if (existing.name == *name) fail(index + ".name", std::format("scenario '{}' is defined twice", *name));

        ScenarioSpec spec{*name, {}, {}, {}};
        collect_overrides(*table, "", index, spec.scenario_overrides);
        result.scenarios.push_back(std::move(spec));
    }

    if (baseline_name) {
        const auto found = std::find_if(result.scenarios.begin(), result.scenarios.end(),
            [&](const ScenarioSpec& s) { return s.name == *baseline_name; });
        if (found == result.scenarios.end())
            fail("compare.baseline", std::format("unknown scenario '{}'", *baseline_name));
        result.baseline = static_cast<std::size_t>(found - result.scenarios.begin());
    }
    return result;
}

struct RunOutcome {
    bool valued = true;
    std::int64_t pnl_quote_atoms = 0;
    std::int64_t realized_pnl_quote_atoms = 0;
    std::int64_t fees_quote_atoms = 0;
    std::int64_t round_trips = 0;
    std::int64_t max_drawdown_quote_atoms = 0;
    std::int64_t ending_quote_atoms = 0;
    std::int64_t ending_base_atoms = 0;
    execution::TradingState risk_state = execution::TradingState::normal;
    execution::RiskTrigger risk_trigger = execution::RiskTrigger::none;
    std::int64_t events = 0;
    std::int64_t requests = 0;
    std::int64_t rejected = 0;
    std::int64_t cancelled_no_book = 0;
    std::int64_t cancelled_at_end = 0;
    std::int64_t fills = 0;
    std::int64_t maker_fills = 0;
    FillStats fill_stats{};
    std::array<std::array<MarkoutTotal, 3>, 2> markouts{};
};

struct ScenarioTotals {
    bool valued = true;
    std::int64_t pnl_quote_atoms = 0;
    std::int64_t realized_pnl_quote_atoms = 0;
    std::int64_t fees_quote_atoms = 0;
    std::int64_t round_trips = 0;
    std::int64_t max_drawdown_quote_atoms = 0;
    std::int64_t ending_base_atoms = 0;
    execution::TradingState worst_risk = execution::TradingState::normal;
    std::size_t reduce_only_runs = 0;
    std::size_t halted_runs = 0;
    std::int64_t events = 0;
    std::int64_t requests = 0;
    std::int64_t rejected = 0;
    std::int64_t cancelled_no_book = 0;
    std::int64_t cancelled_at_end = 0;
    std::int64_t fills = 0;
    std::int64_t maker_fills = 0;
    FillStats fill_stats{};
    std::array<std::array<MarkoutTotal, 3>, 2> markouts{};

    void add(const RunOutcome& run)
    {
        valued = valued && run.valued;
        if (valued) pnl_quote_atoms = signed_add(pnl_quote_atoms, run.pnl_quote_atoms);
        realized_pnl_quote_atoms = signed_add(realized_pnl_quote_atoms, run.realized_pnl_quote_atoms);
        fees_quote_atoms = amount_add(fees_quote_atoms, run.fees_quote_atoms);
        round_trips = amount_add(round_trips, run.round_trips);
        max_drawdown_quote_atoms = std::max(max_drawdown_quote_atoms, run.max_drawdown_quote_atoms);
        ending_base_atoms = amount_add(ending_base_atoms, run.ending_base_atoms);
        if (static_cast<int>(run.risk_state) > static_cast<int>(worst_risk)) worst_risk = run.risk_state;
        if (run.risk_state == execution::TradingState::reduce_only) ++reduce_only_runs;
        if (run.risk_state == execution::TradingState::halted) ++halted_runs;
        events = amount_add(events, run.events);
        requests = amount_add(requests, run.requests);
        rejected = amount_add(rejected, run.rejected);
        cancelled_no_book = amount_add(cancelled_no_book, run.cancelled_no_book);
        cancelled_at_end = amount_add(cancelled_at_end, run.cancelled_at_end);
        fills = amount_add(fills, run.fills);
        maker_fills = amount_add(maker_fills, run.maker_fills);
        for (std::size_t i = 0; i < fill_stats.by_source.size(); ++i)
            fill_stats.by_source[i] += run.fill_stats.by_source[i];
        fill_stats.near_gap += run.fill_stats.near_gap;
        fill_stats.max_level_share_ppm = std::max(fill_stats.max_level_share_ppm, run.fill_stats.max_level_share_ppm);
        for (std::size_t liq = 0; liq < 2; ++liq) {
            for (std::size_t h = 0; h < markout_horizons_ns.size(); ++h) {
                auto& dst = markouts[liq][h];
                const auto& src = run.markouts[liq][h];
                dst.fills += src.fills;
                dst.quantity_atoms = amount_add(dst.quantity_atoms, src.quantity_atoms);
                dst.quote_atoms = signed_add(dst.quote_atoms, src.quote_atoms);
            }
        }
    }
};

class CompareObserver final : public engine::SessionObserver {
public:
    explicit CompareObserver(const PaperScenario& scenario) : scenario_(scenario) {}
    void attach(const engine::Session& session) { session_ = &session; }
    RunOutcome outcome;
    Markouts markouts;

    void on_market(const MarketEvent& event, bool available, std::optional<Level> bid, std::optional<Level> ask) override
    {
        ++outcome.events;
        if (!available) return;
        if (scenario_.config.instrument_count() > 1) {
            const auto& pspec = scenario_.config.instrument_at(event.instrument);
            const bool needs_bridge = !scenario_.home_asset.empty() && pspec.quote_asset != scenario_.home_asset;
            std::optional<std::pair<InstrumentSpec, std::int64_t>> bridge;
            if (needs_bridge) {
                for (std::size_t i = 0; i < scenario_.config.instrument_count(); ++i) {
                    const auto id = static_cast<InstrumentId>(i);
                    const auto& bs = scenario_.config.instrument_at(id);
                    if (bs.base_asset != pspec.quote_asset || bs.quote_asset != scenario_.home_asset) continue;
                    if (session_->available(id))
                        if (const auto b = session_->book(id).best_bid()) { bridge = std::pair{bs, b->price_atoms}; break; }
                    if (const auto m = session_->mark(id)) { bridge = std::pair{bs, m->price_atoms}; break; }
                }
            }
            markouts.observe(event.instrument, event.time.receive_elapsed_ns, bid, ask, pspec, bridge, needs_bridge);
        } else {
            markouts.observe(event.time.receive_elapsed_ns, bid, ask, scenario_.config.instrument);
        }
        static_cast<void>(markouts.take_done());
        if (!bid) return;
        std::optional<std::int64_t> equity;
        if (session_->account().multi_asset()) {
            const auto n = scenario_.config.instrument_count();
            std::vector<std::optional<std::int64_t>> live_bids(n);
            for (std::size_t i = 0; i < n; ++i) {
                const auto id = static_cast<InstrumentId>(i);
                if (session_->available(id))
                    if (const auto b = session_->book(id).best_bid()) live_bids[i] = b->price_atoms;
            }
            if (const auto val = accounting::value_portfolio(session_->account(), live_bids))
                equity = val->equity_quote;
        } else {
            equity = accounting::value_at(session_->account(), bid->price_atoms, scenario_.config.instrument).equity_quote;
        }
        if (!equity) return;
        peak_ = std::max(peak_.value_or(session_->initial_equity()), *equity);
        outcome.max_drawdown_quote_atoms = std::max(outcome.max_drawdown_quote_atoms, *peak_ - *equity);
    }

    void on_request(const EventTime&, const Order&) override { ++outcome.requests; }

    void on_risk(const EventTime&, std::size_t) override
    {
        const auto& risk = session_->risk();
        if (static_cast<int>(risk.state()) > static_cast<int>(outcome.risk_state)) {
            outcome.risk_state = risk.state();
            outcome.risk_trigger = risk.trigger();
        }
    }

    void on_report(const execution::OrderReport& report, const EventTime&, std::string_view, bool) override
    {
        outcome.fills = amount_add(outcome.fills, static_cast<std::int64_t>(report.result.fills.size()));
        for (const auto& fill : report.result.fills) {
            outcome.fees_quote_atoms = amount_add(outcome.fees_quote_atoms, session_->fee_in_home_atoms(fill));
            if (fill.liquidity == Liquidity::maker) ++outcome.maker_fills;
            markouts.fill(fill, report.executed_ns);
        }
        for (const auto& diagnostic : report.diagnostics) outcome.fill_stats.add(diagnostic);
        if (!report.final) return;
        if (report.result.status == OrderStatus::rejected) ++outcome.rejected;
        if (report.interruption == execution::Interruption::no_trusted_book) ++outcome.cancelled_no_book;
        if (report.interruption == execution::Interruption::session_ended) ++outcome.cancelled_at_end;
        if (report.filled_quantity_atoms > 0 && report.order.side == Side::sell) {
            if (!session_->account().multi_asset() ||
                scenario_.config.instrument_at(report.order.instrument).quote_asset == session_->account().home_asset()) {
                ++outcome.round_trips;
            }
        }
    }

private:
    const PaperScenario& scenario_;
    const engine::Session* session_ = nullptr;
    std::optional<std::int64_t> peak_;
};

RunOutcome run_scenario(const std::string& config_path, const ScenarioSpec& spec, const research::Session& events,
                        const std::vector<InstrumentSpec>& instruments)
{
    const auto scenario = load_paper_scenario(config_path, spec.all_overrides, instruments);
    CompareObserver observer(scenario);
    auto session_ptr = make_session(scenario, observer);
    auto& session = *session_ptr;
    observer.attach(session);
    std::size_t next_order = 0, next_cancel = 0;
    for (const auto& event : events) {
        session.on_event(event);
        if (scenario.has_strategy()) continue;
        while (next_order < scenario.orders.size() && scenario.orders[next_order].after_ordinal == event.time.ordinal)
            session.submit(scenario.orders[next_order++].order, "script");
        while (next_cancel < scenario.cancels.size() && scenario.cancels[next_cancel].after_ordinal == event.time.ordinal)
            session.cancel(scenario.cancels[next_cancel++].order_id);
    }
    if (!scenario.has_strategy() && (next_order != scenario.orders.size() || next_cancel != scenario.cancels.size()))
        throw std::runtime_error("scenario references an event beyond the recorded session");
    session.finish();

    auto out = observer.outcome;
    const auto& account = session.account();
    out.ending_quote_atoms = account.balances().quote_total;
    out.ending_base_atoms = account.balances().base_total;
    out.realized_pnl_quote_atoms = account.position().realized_pnl_quote;
    if (const auto val = session.valuation()) {
        out.pnl_quote_atoms = val->total_pnl_quote;
    } else if (account.flat_in_home()) {
        out.pnl_quote_atoms = out.realized_pnl_quote_atoms;
    } else {
        out.valued = false;
    }
    if (static_cast<int>(session.risk().state()) > static_cast<int>(out.risk_state)) {
        out.risk_state = session.risk().state();
        out.risk_trigger = session.risk().trigger();
    }
    for (std::size_t liq = 0; liq < 2; ++liq)
        for (std::size_t h = 0; h < markout_horizons_ns.size(); ++h)
            out.markouts[liq][h] = observer.markouts.total(liq == 1 ? Liquidity::maker : Liquidity::taker, h);
    return out;
}

std::string csv(std::string_view text)
{
    if (text.find_first_of(",\"\r\n") == std::string_view::npos) return std::string(text);
    std::string quoted = "\"";
    for (const char c : text) {
        if (c == '"') quoted += '"';
        quoted += c;
    }
    return quoted + '"';
}

std::string_view risk_state_name(execution::TradingState state)
{
    switch (state) {
    case execution::TradingState::normal: return "normal";
    case execution::TradingState::reduce_only: return "reduce_only";
    case execution::TradingState::halted: return "halted";
    }
    return "unknown";
}

std::FILE* create_report(const std::string& path)
{
    if (std::filesystem::exists(path)) throw std::runtime_error(std::format("report '{}' already exists", path));
    auto* file = std::fopen(path.c_str(), "wx");
    if (!file) throw std::runtime_error(std::format("cannot create new report '{}': {}", path, std::strerror(errno)));
    return file;
}

void write_text(std::FILE* file, std::string_view text)
{
    if (std::fwrite(text.data(), 1, text.size(), file) != text.size()) throw std::runtime_error("report write failed");
}

std::string joined(const std::vector<std::string>& items, std::string_view separator)
{
    std::string text;
    for (const auto& item : items) text += (text.empty() ? "" : std::string(separator)) + item;
    return text;
}

std::string markout_columns_header()
{
    std::string header;
    for (const auto* name : {"taker", "maker"}) {
        for (const auto ns : markout_horizons_ns) {
            const auto label = std::format(",{}_markout_{}s", name, ns / 1000000000);
            header += label + "_fills" + label + "_quantity_atoms" + label + "_quote_atoms";
        }
    }
    return header;
}

std::string markout_columns_values(const std::array<std::array<MarkoutTotal, 3>, 2>& markouts)
{
    std::string text;
    for (std::size_t liq = 0; liq < 2; ++liq)
        for (std::size_t h = 0; h < markout_horizons_ns.size(); ++h) {
            const auto& m = markouts[liq][h];
            text += std::format(",{},{},{}", m.fills, m.quantity_atoms, m.quote_atoms);
        }
    return text;
}
} // namespace

void compare_session(const CompareOptions& options)
{
    for (const auto* suffix : {"-scenarios.csv", "-runs.csv"})
        if (!options.report_prefix.empty() && std::filesystem::exists(options.report_prefix + suffix))
            throw std::runtime_error(std::format("report '{}{}' already exists", options.report_prefix, suffix));
    if (options.sessions.empty()) throw std::runtime_error("compare needs at least one --session");

    auto assumptions = load_assumptions(options.assumptions);
    const auto instruments = read_common_session_instruments(options.sessions);
    const auto base = load_paper_scenario(options.config, options.overrides, instruments);
    const auto home_spec = base.home_spec();
    for (auto& spec : assumptions.scenarios) {
        spec.all_overrides = options.overrides;
        spec.all_overrides.insert(spec.all_overrides.end(), spec.scenario_overrides.begin(),
                                  spec.scenario_overrides.end());
        spec.validated = load_paper_scenario(options.config, spec.all_overrides, instruments);
    }

    const auto threads = options.threads != 0 ? options.threads : std::max(1U, std::thread::hardware_concurrency());
    const auto mode = !base.strategies.empty() ? std::format("{} strategies", base.strategies.size())
                    : base.has_strategy() ? std::format("strategy {}", base.strategy_type)
                                          : std::format("script ({} orders)", base.orders.size());
    write_console(std::format(
        "tickforge   | Offline scenario comparison (virtual funds, recorded sessions only)\n"
        "Config      | {} | {}\n"
        "Assumptions | {} | {} scenarios | baseline {}\n"
        "Overrides   | {}\n"
        "Threads     | {}\n",
        options.config, mode, options.assumptions, assumptions.scenarios.size(),
        assumptions.scenarios[assumptions.baseline].name, overrides_text(options.overrides), threads));

    std::vector<std::unique_ptr<research::Session>> loaded;
    std::vector<const research::Session*> pointers;
    for (const auto& path : options.sessions) {
        loaded.push_back(std::make_unique<research::Session>(research::load_session(path)));
        pointers.push_back(loaded.back().get());
        write_console(std::format("Session     | {} | {} events\n", path, loaded.back()->size()));
    }

    const auto matrix = research::evaluate_matrix<ScenarioSpec, RunOutcome>(assumptions.scenarios, pointers,
        [&](const ScenarioSpec& spec, const research::Session& events) {
            return run_scenario(options.config, spec, events, instruments);
        }, threads);

    std::vector<ScenarioTotals> totals(assumptions.scenarios.size());
    for (std::size_t i = 0; i < assumptions.scenarios.size(); ++i)
        for (const auto& run : matrix[i]) totals[i].add(run);

    const std::size_t trim = home_spec.quote_decimals > 4 ? static_cast<std::size_t>(home_spec.quote_decimals - 4) : 0;
    const auto money = [&](std::int64_t atoms) {
        const auto text = money_text(atoms, home_spec);
        return text.substr(0, text.size() - trim);
    };
    const auto signed_money = [&](std::int64_t atoms) {
        const auto text = signed_money_text(atoms, home_spec);
        return text.substr(0, text.size() - trim);
    };
    std::size_t name_width = 8;
    for (const auto& spec : assumptions.scenarios) name_width = std::max(name_width, spec.name.size());

    const auto& base_totals = totals[assumptions.baseline];
    write_console(std::format("\n{:<{}}  {:>10} {:>10} {:>9} {:>5} {:>9}  {:<11}  {}\n",
        "scenario", name_width, "PnL", "dPnL", "fees", "trips", "max DD", "risk", "scenario overrides"));
    for (std::size_t i = 0; i < assumptions.scenarios.size(); ++i) {
        const auto& spec = assumptions.scenarios[i];
        const auto& t = totals[i];
        const auto pnl_text = t.valued ? signed_money(t.pnl_quote_atoms) : std::string("n/a");
        const auto delta_text = (t.valued && base_totals.valued)
            ? signed_money(signed_subtract(t.pnl_quote_atoms, base_totals.pnl_quote_atoms))
            : std::string("n/a");
        const std::string risk_label = t.worst_risk == execution::TradingState::normal ? "normal"
            : loaded.size() == 1 ? (t.worst_risk == execution::TradingState::halted ? "halted" : "reduce-only")
            : t.halted_runs > 0 ? std::format("{}/{} halted", t.halted_runs, loaded.size())
                                : std::format("{}/{} reduce", t.reduce_only_runs, loaded.size());
        const auto changes = spec.scenario_overrides.empty() ? std::string("(as configured)")
                                                             : joined(spec.scenario_overrides, " ");
        write_console(std::format("{:<{}}  {:>10} {:>10} {:>9} {:>5} {:>9}  {:<11}  {}\n",
            spec.name, name_width, pnl_text, delta_text, money(t.fees_quote_atoms), t.round_trips,
            money(t.max_drawdown_quote_atoms), risk_label, changes));
    }

    write_console(std::format("\n{:<{}}  {:>5} {:>4} {:>4}  {:>5} {:>4} {:>5} {:>5}  {:>4} {:>7}  {:>9} {:>9} {:>9}\n",
        "scenario", name_width, "req", "rej", "nobk", "take", "thru", "cross", "queue", "gap", "max shr",
        "mkt 1s", "mkt 10s", "mkt 60s"));
    for (std::size_t i = 0; i < assumptions.scenarios.size(); ++i) {
        const auto& spec = assumptions.scenarios[i];
        const auto& t = totals[i];
        const auto src = [&](execution::FillSource s) { return t.fill_stats.by_source[static_cast<std::size_t>(s)]; };
        const auto share = std::format("{}.{:02}%", t.fill_stats.max_level_share_ppm / 10000,
                                       t.fill_stats.max_level_share_ppm / 100 % 100);
        const auto markout_cell = [&](std::size_t h) {
            const auto fills = t.markouts[0][h].fills + t.markouts[1][h].fills;
            if (fills == 0) return std::string("-");
            return signed_money(signed_add(t.markouts[0][h].quote_atoms, t.markouts[1][h].quote_atoms));
        };
        write_console(std::format(
            "{:<{}}  {:>5} {:>4} {:>4}  {:>5} {:>4} {:>5} {:>5}  {:>4} {:>7}  {:>9} {:>9} {:>9}\n",
            spec.name, name_width, t.requests, t.rejected, t.cancelled_no_book,
            src(execution::FillSource::take), src(execution::FillSource::trade_through),
            src(execution::FillSource::book_cross), src(execution::FillSource::queue),
            t.fill_stats.near_gap, share, markout_cell(0), markout_cell(1), markout_cell(2)));
    }
    write_console(std::format(
        "dPnL: PnL minus baseline ({}); nobk: cancelled without a trusted book; mkt: post-fill markout in {}\n",
        assumptions.scenarios[assumptions.baseline].name, home_spec.quote_asset));

    if (options.report_prefix.empty()) return;

    const auto scenarios_path = options.report_prefix + "-scenarios.csv";
    const auto runs_path = options.report_prefix + "-runs.csv";
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> scenarios_file(create_report(scenarios_path), std::fclose);
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> runs_file(create_report(runs_path), std::fclose);

    write_text(scenarios_file.get(),
        "scenario,baseline,overrides,sessions,initial_quote_atoms,initial_base_atoms,fee_ppm,maker_fee_ppm,queue_model,"
        "order_latency_ns,report_latency_ns,stale_after_ns,risk_max_loss_quote_atoms,risk_max_drawdown_quote_atoms,"
        "risk_max_orders_per_minute,pnl_quote_atoms,delta_pnl_quote_atoms,realized_pnl_quote_atoms,fees_quote_atoms,"
        "round_trips,max_drawdown_quote_atoms,ending_base_atoms,risk_state,reduce_only_runs,halted_runs,"
        "events,requests,rejected,cancelled_no_trusted_book,cancelled_session_ended,fills,taker_fills,maker_fills,"
        "fills_take,fills_trade_through,fills_book_cross,fills_queue,fills_near_data_gap,max_level_share_ppm" +
        markout_columns_header() + "\n");

    for (std::size_t i = 0; i < assumptions.scenarios.size(); ++i) {
        const auto& spec = assumptions.scenarios[i];
        const auto& cfg = spec.validated;
        const auto& t = totals[i];
        const auto pnl = t.valued ? std::format("{}", t.pnl_quote_atoms) : std::string();
        const auto delta = (t.valued && base_totals.valued)
            ? std::format("{}", signed_subtract(t.pnl_quote_atoms, base_totals.pnl_quote_atoms))
            : std::string();
        const auto src = [&](execution::FillSource s) { return t.fill_stats.by_source[static_cast<std::size_t>(s)]; };
        const auto taker_fills = t.fills - t.maker_fills;
        write_text(scenarios_file.get(), std::format(
            "{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}{}\n",
            csv(spec.name), i == assumptions.baseline ? 1 : 0, csv(overrides_text(spec.scenario_overrides)),
            loaded.size(), cfg.initial_quote_atoms, cfg.initial_base_atoms, cfg.config.fee_ppm, cfg.config.maker_fee_ppm,
            execution::queue_model_name(cfg.config.queue_model),
            cfg.config.order_latency_ns, cfg.config.report_latency_ns, cfg.config.stale_after_ns,
            cfg.risk.max_loss_quote, cfg.risk.max_drawdown_quote, cfg.risk.max_orders_per_minute,
            pnl, delta, t.realized_pnl_quote_atoms, t.fees_quote_atoms, t.round_trips, t.max_drawdown_quote_atoms,
            t.ending_base_atoms, risk_state_name(t.worst_risk), t.reduce_only_runs, t.halted_runs,
            t.events, t.requests, t.rejected, t.cancelled_no_book, t.cancelled_at_end, t.fills, taker_fills, t.maker_fills,
            src(execution::FillSource::take), src(execution::FillSource::trade_through),
            src(execution::FillSource::book_cross), src(execution::FillSource::queue),
            t.fill_stats.near_gap, t.fill_stats.max_level_share_ppm, markout_columns_values(t.markouts)));
    }

    write_text(runs_file.get(),
        "scenario,session,pnl_quote_atoms,delta_pnl_quote_atoms,realized_pnl_quote_atoms,fees_quote_atoms,"
        "round_trips,max_drawdown_quote_atoms,ending_quote_atoms,ending_base_atoms,risk_state,risk_trigger,"
        "events,requests,rejected,cancelled_no_trusted_book,cancelled_session_ended,fills,taker_fills,maker_fills,"
        "fills_take,fills_trade_through,fills_book_cross,fills_queue,fills_near_data_gap,max_level_share_ppm" +
        markout_columns_header() + "\n");

    for (std::size_t i = 0; i < assumptions.scenarios.size(); ++i) {
        const auto& spec = assumptions.scenarios[i];
        for (std::size_t s = 0; s < options.sessions.size(); ++s) {
            const auto& r = matrix[i][s];
            const auto& base_run = matrix[assumptions.baseline][s];
            const auto pnl = r.valued ? std::format("{}", r.pnl_quote_atoms) : std::string();
            const auto delta = (r.valued && base_run.valued)
                ? std::format("{}", signed_subtract(r.pnl_quote_atoms, base_run.pnl_quote_atoms))
                : std::string();
            const auto src = [&](execution::FillSource source) {
                return r.fill_stats.by_source[static_cast<std::size_t>(source)];
            };
            const auto taker_fills = r.fills - r.maker_fills;
            write_text(runs_file.get(), std::format(
                "{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}{}\n",
                csv(spec.name), csv(options.sessions[s]), pnl, delta, r.realized_pnl_quote_atoms, r.fees_quote_atoms,
                r.round_trips, r.max_drawdown_quote_atoms, r.ending_quote_atoms, r.ending_base_atoms,
                risk_state_name(r.risk_state), execution::trigger_name(r.risk_trigger),
                r.events, r.requests, r.rejected, r.cancelled_no_book, r.cancelled_at_end, r.fills, taker_fills,
                r.maker_fills, src(execution::FillSource::take), src(execution::FillSource::trade_through),
                src(execution::FillSource::book_cross), src(execution::FillSource::queue),
                r.fill_stats.near_gap, r.fill_stats.max_level_share_ppm, markout_columns_values(r.markouts)));
        }
    }

    if (std::fclose(runs_file.release()) != 0 || std::fclose(scenarios_file.release()) != 0)
        throw std::runtime_error("report close failed");
    write_console(std::format("Report      | {}\nReport      | {}\n", scenarios_path, runs_path));
}
} // namespace tickforge::app
