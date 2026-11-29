#include "experiments.hpp"
#include "progress.hpp"
#include <tickforge/core/amounts.hpp>
#include <tickforge/core/units.hpp>
#include <tickforge/report/report.hpp>
#include <tickforge/research/experiment.hpp>
#include <tickforge/scenario/paper_scenario.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace tickforge::web {
namespace {
toml::table metrics(const research::RunMetrics& run, const InstrumentSpec& home)
{
    return toml::table{
        {"pnl", signed_format_atoms(run.pnl_quote_atoms, home.quote_decimals)},
        {"fees", format_atoms(run.fees_quote_atoms, home.quote_decimals)},
        {"drawdown", format_atoms(run.max_drawdown_quote_atoms, home.quote_decimals)},
        {"round_trips", std::to_string(run.round_trips)}};
}

std::pair<std::int64_t, std::int64_t> time_range(const research::Session& events)
{
    std::int64_t first = 0, last = 0;
    for (const auto& event : events) {
        const auto time = event.time.receive_unix_ns;
        if (time <= 0) continue;
        first = first == 0 ? time : std::min(first, time);
        last = std::max(last, time);
    }
    return {first, last};
}

void check_holdout(const std::string& train, const std::string& test,
                   const research::Session& training, const research::Session& holdout)
{
    if (training.empty() || holdout.empty()) throw std::runtime_error("Train and test recordings must contain events.");
    const auto [train_start, train_end] = time_range(training);
    const auto [test_start, test_end] = time_range(holdout);
    if (train_start && test_start && train_start <= test_end && test_start <= train_end)
        throw std::runtime_error("Train and test recording times overlap. Choose a separate held-out recording.");
    if (std::filesystem::file_size(train) != std::filesystem::file_size(test)) return;
    std::ifstream left(train, std::ios::binary), right(test, std::ios::binary);
    using Reader = std::istreambuf_iterator<char>;
    if (std::equal(Reader(left), Reader(), Reader(right), Reader()))
        throw std::runtime_error("Train and test recordings are identical.");
}

InstrumentSpec checked_home(const std::string& config, const std::vector<std::string>& overrides,
                            const std::vector<InstrumentSpec>& specs, const InstrumentSpec& base)
{
    const auto home = scenario::load_paper_scenario(config, overrides, specs).home_spec();
    if (home.quote_asset != base.quote_asset || home.quote_decimals != base.quote_decimals)
        throw std::runtime_error("All candidates must use the same valuation currency as the base configuration.");
    return home;
}
} // namespace

toml::table compare(const std::string& recording, const std::string& config, const std::string& assumptions)
{
    const auto definition = research::load_assumptions(assumptions);
    const auto specs = scenario::read_session_instruments(recording);
    const auto home = scenario::load_paper_scenario(config, {}, specs).home_spec();
    const auto events = research::load_session(recording);
    std::vector<research::RunMetrics> runs;
    std::vector<toml::table> curves; // each scenario's equity series, for one chart of all of them
    const auto scenarios = static_cast<double>(definition.scenarios.size());
    for (const auto& choice : definition.scenarios) {
        report_progress("scenarios", static_cast<double>(runs.size()), scenarios);
        checked_home(config, choice.overrides, specs, home);
        const auto scenario = scenario::load_paper_scenario(config, choice.overrides, specs);
        report::ReplayJournal journal(scenario.config);
        research::Watch watch{&journal, [&](const engine::Session& session) { journal.attach(session); }};
        runs.push_back(research::run_strategy(config, choice.overrides, events, specs, watch));
        curves.push_back(journal.series(home.quote_decimals));
    }
    report_progress("scenarios", scenarios, scenarios);
    const auto baseline = runs[definition.baseline].pnl_quote_atoms;
    toml::array rows;
    for (std::size_t i = 0; i < runs.size(); ++i) {
        const auto& choice = definition.scenarios[i];
        auto row = metrics(runs[i], home);
        row.insert("name", choice.name);
        row.insert("baseline", i == definition.baseline);
        row.insert("delta", signed_format_atoms(signed_subtract(runs[i].pnl_quote_atoms, baseline), home.quote_decimals));
        row.insert("config", scenario::effective_config_text(config, choice.overrides, specs));
        // Same shape as a replay's series, without the prices every scenario shares.
        auto& curve = curves[i];
        toml::table series;
        for (const auto* key : {"start_unix_ns", "initial_equity", "equity"})
            if (auto* node = curve.get(key)) series.insert(key, *node);
        row.insert("series", std::move(series));
        rows.push_back(std::move(row));
    }
    return toml::table{{"home_asset", home.quote_asset}, {"rows", std::move(rows)}};
}

toml::table optimize(const std::string& train, const std::string& test, const std::string& config,
                     const std::string& search)
{
    const auto definition = research::load_search(search);
    const auto candidates = research::grid(definition.parameters);
    const auto specs = scenario::read_common_session_instruments({train, test});
    const auto training = research::load_session(train);
    const auto holdout = research::load_session(test);
    check_holdout(train, test, training, holdout);
    const auto home = scenario::load_paper_scenario(config, {}, specs).home_spec();
    const auto run = [&](const auto& overrides, const auto& events) {
        return research::run_strategy(config, overrides, events, specs);
    };
    // The browser build evaluates one candidate at a time, so a counter tells the progress.
    const auto total = static_cast<double>(candidates.size());
    double trained_count = 0;
    const auto train_run = [&](const auto& overrides, const auto& events) {
        report_progress("train", trained_count, total);
        auto result = run(overrides, events);
        report_progress("train", ++trained_count, total);
        return result;
    };
    for (const auto& candidate : candidates) checked_home(config, candidate.overrides, specs, home);
    const auto trained = research::evaluate(candidates, {&training}, train_run, 1);
    const auto ranked = research::rank(candidates, trained, definition.min_round_trips, definition.selection);
    // Every candidate's training result, for the heat map: the plateau and the spikes
    // are visible only with the whole grid, not with the leaders.
    toml::array grid;
    for (std::size_t i = 0; i < ranked.size(); ++i) {
        const auto& rank = ranked[i];
        toml::array values;
        for (const auto& value : candidates[rank.candidate].overrides) values.push_back(value);
        grid.push_back(toml::table{
            {"rank", std::to_string(i + 1)}, {"eligible", rank.eligible},
            {"score", signed_format_atoms(rank.score, home.quote_decimals)},
            {"train", signed_format_atoms(trained[rank.candidate].pnl_quote_atoms, home.quote_decimals)},
            {"round_trips", std::to_string(trained[rank.candidate].round_trips)}, {"parameters", std::move(values)}});
    }
    toml::array rows;
    const auto shown = std::min(definition.show, ranked.size());
    for (std::size_t i = 0; i < shown; ++i) {
        report_progress("test", static_cast<double>(i), static_cast<double>(shown));
        const auto& rank = ranked[i];
        const auto& candidate = candidates[rank.candidate];
        const auto& training_result = trained[rank.candidate];
        auto row = toml::table{
            {"rank", std::to_string(i + 1)}, {"eligible", rank.eligible},
            {"score", signed_format_atoms(rank.score, home.quote_decimals)},
            {"train", signed_format_atoms(training_result.pnl_quote_atoms, home.quote_decimals)},
            {"test", metrics(run(candidate.overrides, holdout), home)},
            {"round_trips", std::to_string(training_result.round_trips)}};
        toml::array values;
        for (const auto& value : candidate.overrides) values.push_back(value);
        row.insert("parameters", std::move(values));
        if (rank.eligible)
            row.insert("config", scenario::effective_config_text(config, candidate.overrides, specs));
        rows.push_back(std::move(row));
    }
    report_progress("test", static_cast<double>(shown), static_cast<double>(shown));
    return toml::table{{"home_asset", home.quote_asset},
        {"candidate_count", std::to_string(candidates.size())}, {"rows", std::move(rows)}, {"grid", std::move(grid)}};
}
} // namespace tickforge::web
