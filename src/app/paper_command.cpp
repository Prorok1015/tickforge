#include "commands.hpp"
#include "paper_journal.hpp"
#include "paper_reporter.hpp"
#include "paper_tui.hpp"
#include "session_state.hpp"
#include <tickforge/core/replay.hpp>
#include <tickforge/engine/observer_fanout.hpp>
#include <tickforge/engine/session.hpp>
#include <tickforge/report/report.hpp>
#include <tickforge/console/console.hpp>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace tickforge::app {
namespace {
std::string read_file(std::string_view path)
{
    std::ifstream input{std::string(path), std::ios::binary};
    if (!input) throw std::runtime_error(std::format("cannot read '{}'", path));
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

// The report format v1 of the browser workspace: same body, plus the inputs this run read.
void write_json_report(const PaperOptions& options, const tickforge::scenario::PaperScenario& scenario,
                       const engine::Session& session, const report::ReplayJournal& journal, std::int64_t events)
{
    auto document = report::replay_body(scenario, session, journal, events);
    report::seal(document, "replay");
    toml::table inputs{
        {"recording", report::input_file(std::filesystem::path(options.session).filename().string(), read_file(options.session))},
        {"config", report::input_file(std::filesystem::path(options.config).filename().string(), read_file(options.config))}};
    // Overrides change the config that ran; they are part of what makes the run repeatable.
    if (!options.overrides.empty()) {
        toml::array overrides;
        for (const auto& item : options.overrides) overrides.push_back(item);
        inputs.insert("overrides", std::move(overrides));
    }
    document.insert("inputs", std::move(inputs));
    const auto text = report::to_json(document) + "\n";
    std::FILE* file = std::fopen(options.report_json.c_str(), "wx");
    if (!file) throw std::runtime_error(std::format("cannot create new report '{}': {}", options.report_json, std::strerror(errno)));
    const bool written = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    if (std::fclose(file) != 0 || !written) throw std::runtime_error(std::format("report write failed: '{}'", options.report_json));
}

std::string_view state_label(execution::TradingState s)
{
    return s == execution::TradingState::normal ? "normal"
         : s == execution::TradingState::reduce_only ? "reduce_only" : "halted";
}
} // namespace

void paper_session(const PaperOptions& options)
{
    const std::string_view session_path = options.session, scenario_path = options.config;
    const bool automatic = options.automatic;
    const auto session_instruments = tickforge::scenario::read_session_instruments(session_path);
    const auto scenario = tickforge::scenario::load_paper_scenario(scenario_path, options.overrides, session_instruments);
    if (automatic != scenario.has_strategy())
        throw std::runtime_error("strategy command requires [strategy] or [[strategies]]; paper command requires [[orders]] instead");
    const auto symbols = scenario.symbols();
    const auto restored = load_session_state_if_exists(options.state_path, symbols);
    std::ifstream input{std::string(session_path)};
    if (!input) throw std::runtime_error(std::format("cannot open session '{}'", session_path));
    // Created before the run so that an existing report fails fast and is never overwritten.
    std::optional<PaperExport> exporter;
    if (!options.report_prefix.empty()) exporter.emplace(options.report_prefix, !scenario.strategies.empty());
    if (!options.report_json.empty() && std::filesystem::exists(options.report_json))
        throw std::runtime_error(std::format("report '{}' already exists", options.report_json));
    const bool compact = options.summary_only || options.tui;
    Screen screen(options.tui, true);
    std::optional<PaperTui> tui;
    if (screen.available()) tui.emplace();
    PaperJournal journal(scenario, exporter,
        {.journal = !compact, .market_lines = !compact, .compact_summary = compact}, options.state_path);
    if (tui) journal.attach_tui(*tui);
    // The JSON report listens to the same session as the console journal.
    report::ReplayJournal report_journal(scenario.config);
    engine::ObserverFanout observers{&journal, &report_journal};
    auto session_ptr = tickforge::scenario::make_session(scenario, observers, restored ? &*restored : nullptr);
    report_journal.attach(*session_ptr);
    auto& session = *session_ptr;
    journal.attach(session);
    std::size_t next = 0, next_cancel = 0;
    if (compact)
        write_console(std::format("Market replay | {}\nConfiguration | {}\n", session_path, scenario_path));
    else
        paper_header(session_path, scenario_path, scenario);
    if (restored)
        write_console(std::format("State     | restored from {} | {} open order(s) | risk {}\n\n",
            options.state_path, restored->open_orders.size(), state_label(restored->risk.state)));
    if (automatic && !compact) write_console(strategy_header(scenario));
    std::int64_t events = 0;
    replay(input, [&](const MarketEvent& event) {
        session.on_event(event);
        events = event.time.ordinal;
        if (automatic) return;
        while (next < scenario.orders.size() && scenario.orders[next].after_ordinal == event.time.ordinal)
            session.submit(scenario.orders[next++].order, "script");
        // Scripted cancels follow the orders of the same event.
        while (next_cancel < scenario.cancels.size() && scenario.cancels[next_cancel].after_ordinal == event.time.ordinal) {
            const auto id = scenario.cancels[next_cancel++].order_id;
            const bool cancelled = session.cancel(id);
            if (!compact)
                write_console(cancelled ? std::format("Cancel    | order #{} | requested\n", id)
                                             : std::format("Cancel    | order #{} | nothing open to cancel\n", id));
        }
    }, {}, [&](const ControlEvent& control) { session.apply_recorded(control); }); // a recorded run's manual commands
    if (!automatic && (next != scenario.orders.size() || next_cancel != scenario.cancels.size()))
        throw std::runtime_error("scenario references an event beyond the recorded session");
    const bool keep_resting = !options.state_path.empty();
    session.finish(keep_resting);
    if (keep_resting) {
        const auto saved = session.snapshot();
        save_session_state(options.state_path, saved, symbols);
        journal.complete(automatic ? "strategy" : "paper", session_path, scenario_path);
        write_console(std::format("State     | saved to {} | {} open order(s)\n",
            options.state_path, saved.open_orders.size()));
    } else {
        journal.complete(automatic ? "strategy" : "paper", session_path, scenario_path);
    }
    if (!options.report_json.empty()) {
        write_json_report(options, scenario, session, report_journal, events);
        if (!compact) write_console(std::format("Report    | {}\n", options.report_json));
    }
    if (tui) tui->show(screen, session, scenario, journal.totals, session_path, scenario_path);
}
} // namespace tickforge::app
