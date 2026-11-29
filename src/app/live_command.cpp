#include "commands.hpp"
#ifdef TICKFORGE_ENABLE_LIVE
#include "live_dashboard.hpp"
#include "paper_journal.hpp"
#include "paper_reporter.hpp"
#include "session_state.hpp"
#include <tickforge/adapters/binance/binance_protocol.hpp>
#include <tickforge/adapters/binance/live_feed.hpp>
#include <tickforge/engine/session.hpp>
#include <tickforge/console/console.hpp>
#include <tickforge/console/screen.hpp>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#endif
#include <stdexcept>

namespace tickforge::app {
#ifdef TICKFORGE_ENABLE_LIVE
namespace {
std::string join_symbols(const std::vector<std::string>& syms)
{
    std::string out;
    for (const auto& s : syms) out += (out.empty() ? "" : ",") + s;
    return out;
}

struct LiveRuntime {
    PaperScenario scenario;
    std::optional<PaperExport> exporter;
    PaperJournal journal;
    LiveDashboard dashboard;
    std::unique_ptr<engine::Session> session;
    std::string source;

    LiveRuntime(PaperScenario scen, const LiveOptions& opts, Screen& screen, const engine::SessionState* restored)
        : scenario(std::move(scen)),
          exporter(opts.report_prefix.empty() ? std::nullopt
                   : std::optional<PaperExport>(std::in_place, opts.report_prefix, !scenario.strategies.empty())),
          journal(scenario, exporter, {.journal = !screen.available(), .market_lines = false}, opts.state_path),
          dashboard(scenario, journal, screen, static_cast<std::int64_t>(opts.seconds) * 1000000000),
          session(tickforge::scenario::make_session(scenario, screen.available() ? static_cast<engine::SessionObserver&>(dashboard) : journal, restored)),
          source(opts.record_path.empty()
              ? std::format("live Binance {} (not recorded)", join_symbols(scenario.symbols()))
              : std::format("live Binance {}, recorded to {}", join_symbols(scenario.symbols()), opts.record_path))
    {
        journal.attach(*session);
        dashboard.attach(*session);
        if (!screen.available()) {
            paper_header(source, opts.config, scenario);
            write_console(strategy_header(scenario));
        } else {
            screen.open(true);
        }
    }
};
} // namespace
#endif

void live_session(const LiveOptions& options)
{
#ifdef TICKFORGE_ENABLE_LIVE
    bool has_strategy = false;
    const auto config_symbols = tickforge::scenario::peek_config_instruments(options.config, options.overrides, &has_strategy);
    if (!has_strategy) throw std::runtime_error("live command requires [strategy] or [[strategies]]");

    std::vector<std::string> cli_symbols;
    if (!options.symbol.empty()) {
        const auto split = split_symbol_list(options.symbol);
        if (!split) throw std::runtime_error("invalid --symbol list");
        for (const auto& raw : *split) cli_symbols.push_back(adapters::binance::normalize_symbol(raw));
    }
    if (!cli_symbols.empty() && !config_symbols.empty() && cli_symbols != config_symbols) {
        throw std::runtime_error(std::format("live --symbol '{}' does not match config instruments '{}'",
                                             join_symbols(cli_symbols), join_symbols(config_symbols)));
    }
    const std::vector<std::string> symbols = !cli_symbols.empty() ? cli_symbols
        : (!config_symbols.empty() ? config_symbols : std::vector<std::string>{"BTCUSDT"});

    if (!options.report_prefix.empty()) {
        for (const auto* suffix : {"-orders.csv", "-fills.csv", "-markouts.csv", "-strategies.csv", "-summary.csv"}) {
            const auto path = options.report_prefix + suffix;
            if (std::filesystem::exists(path))
                throw std::runtime_error(std::format("report '{}' already exists", path));
        }
    }
    const auto restored = load_session_state_if_exists(options.state_path, symbols);
    // The full-screen view needs a terminal; piped output gets the plain journal.
    Screen screen(!options.plain);
    std::optional<LiveRuntime> runtime;

    adapters::binance::FeedOptions feed{options.seconds, std::nullopt, false, symbols.front(), symbols};
    if (!options.record_path.empty()) feed.record_path = options.record_path;
    // `on_instruments` builds the scenario and session with the exact venue scales and filters
    // fetched from Binance before the first market event is emitted.
    const auto summary = adapters::binance::run_multi_feed(
        feed,
        [&](const MarketEvent& event) {
            if (runtime) runtime->session->on_event(event);
        },
        [&](std::string_view text) {
            if (screen.available()) {
                if (runtime) runtime->dashboard.note(text);
            } else {
                write_console(text);
            }
        },
        [&](const std::vector<InstrumentSpec>& specs) {
            auto scenario = tickforge::scenario::load_paper_scenario(options.config, options.overrides, specs);
            if (!scenario.has_strategy())
                throw std::runtime_error("live command requires [strategy] or [[strategies]]");
            runtime.emplace(std::move(scenario), options, screen, restored ? &*restored : nullptr);
        });

    auto& rt = *runtime;
    const bool keep_resting = !options.state_path.empty();
    rt.session->finish(keep_resting);
    if (keep_resting) save_session_state(options.state_path, rt.session->snapshot(), rt.scenario.symbols());
    rt.dashboard.close();
    if (screen.available()) {
        paper_header(rt.source, options.config, rt.scenario);
        write_console(strategy_header(rt.scenario));
    }
    write_console(std::format("Live      | {} events ({} trades) | {} reconnects\n", summary.events, summary.trades,
                              summary.reconnects));
    rt.journal.complete("live", options.record_path.empty() ? std::string_view("live") : options.record_path, options.config);
    if (keep_resting)
        write_console(std::format("State     | saved to {} | {} open order(s)\n",
            options.state_path, rt.session->open_orders().size()));
    if (!options.record_path.empty()) {
        std::string command = std::format("tickforge strategy {} --config {}", options.record_path, options.config);
        for (const auto& item : options.overrides) command += " --set " + item;
        write_console(std::format("Replay    | {} reproduces this run exactly\n", command));
    }
#else
    static_cast<void>(options);
    throw std::runtime_error("live is disabled; configure with -DTICKFORGE_ENABLE_LIVE=ON and install its dependencies");
#endif
}
} // namespace tickforge::app
