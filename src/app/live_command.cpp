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
#include <unistd.h>
#include <cstdio>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#endif
#include <stdexcept>

namespace tickforge::app {
#ifdef TICKFORGE_ENABLE_LIVE
namespace {
struct LiveRuntime {
    PaperScenario scenario;
    std::optional<PaperExport> exporter;
    PaperJournal journal;
    LiveDashboard dashboard;
    std::unique_ptr<engine::Session> session;
    std::string source;

    LiveRuntime(PaperScenario scen, const LiveOptions& opts, bool screen, const engine::SessionState* restored)
        : scenario(std::move(scen)),
          exporter(opts.report_prefix.empty() ? std::nullopt
                   : std::optional<PaperExport>(std::in_place, opts.report_prefix, !scenario.strategies.empty())),
          journal(scenario, exporter, {.journal = !screen, .market_lines = false}, opts.state_path),
          dashboard(scenario, journal, static_cast<std::int64_t>(opts.seconds) * 1000000000),
          session(make_session(scenario, screen ? static_cast<engine::SessionObserver&>(dashboard) : journal, restored)),
          source(opts.record_path.empty()
              ? std::format("live Binance {} (not recorded)", scenario.config.instrument.symbol)
              : std::format("live Binance {}, recorded to {}", scenario.config.instrument.symbol, opts.record_path))
    {
        journal.attach(*session);
        dashboard.attach(*session);
        if (!screen) {
            paper_header(source, opts.config, scenario);
            write_console(strategy_header(scenario));
        } else {
            dashboard.open();
        }
    }
};
} // namespace
#endif

void live_session(const LiveOptions& options)
{
#ifdef TICKFORGE_ENABLE_LIVE
    bool has_strategy = false;
    const auto config_symbol = peek_config_instrument(options.config, options.overrides, &has_strategy);
    if (!has_strategy) throw std::runtime_error("live command requires [strategy] or [[strategies]]");
    const std::string cli_symbol = options.symbol.empty() ? std::string{}
                                                          : adapters::binance::normalize_symbol(options.symbol);
    if (!cli_symbol.empty() && config_symbol && cli_symbol != *config_symbol)
        throw std::runtime_error(std::format("live --symbol '{}' does not match config instrument '{}'",
                                             cli_symbol, *config_symbol));
    const std::string symbol = !cli_symbol.empty() ? cli_symbol : config_symbol.value_or("BTCUSDT");

    if (!options.report_prefix.empty()) {
        for (const auto* suffix : {"-orders.csv", "-fills.csv", "-markouts.csv", "-strategies.csv", "-summary.csv"}) {
            const auto path = options.report_prefix + suffix;
            if (std::filesystem::exists(path))
                throw std::runtime_error(std::format("report '{}' already exists", path));
        }
    }
    const auto restored = load_session_state_if_exists(options.state_path, symbol);
    // The full-screen view needs a terminal; piped output gets the plain journal.
    const bool screen = !options.plain && isatty(fileno(stdout)) == 1;
    std::optional<LiveRuntime> runtime;

    adapters::binance::FeedOptions feed{options.seconds, std::nullopt, false, symbol};
    if (!options.record_path.empty()) feed.record_path = options.record_path;
    // `on_instrument` builds the scenario and session with the exact venue scales and filters
    // fetched from Binance before the first market event is emitted.
    const auto summary = adapters::binance::run_feed(
        feed,
        [&](const MarketEvent& event) {
            if (runtime) runtime->session->on_event(event);
        },
        [&](std::string_view text) {
            if (screen) {
                if (runtime) runtime->dashboard.note(text);
            } else {
                write_console(text);
            }
        },
        [&](const InstrumentSpec& spec) {
            auto scenario = load_paper_scenario(options.config, options.overrides, spec);
            if (!scenario.has_strategy())
                throw std::runtime_error("live command requires [strategy] or [[strategies]]");
            runtime.emplace(std::move(scenario), options, screen, restored ? &*restored : nullptr);
        });

    auto& rt = *runtime;
    const bool keep_resting = !options.state_path.empty();
    rt.session->finish(keep_resting);
    if (keep_resting) save_session_state(options.state_path, rt.session->snapshot(), rt.scenario.config.instrument.symbol);
    rt.dashboard.close();
    if (screen) {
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
