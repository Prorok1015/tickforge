#include "experiments.hpp"
#include "progress.hpp"
#include <tickforge/core/amounts.hpp>
#include <tickforge/core/replay.hpp>
#include <tickforge/core/units.hpp>
#include <tickforge/report/report.hpp>
#include <tickforge/research/experiment.hpp>
#include <tickforge/scenario/paper_scenario.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <format>
#include <iterator>
#include <memory>
#include <sstream>
#include <stdexcept>

// Browser comparison and search. Every run reads its recording in one pass, handing each
// event to all the runs at once (research::run_streamed), so memory holds the runs and
// not the recording. A search can be split over several workers: each trains a shard of
// the grid, and one worker ranks all the results and tests the leaders.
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

double size_of(const std::string& path) { return static_cast<double>(std::filesystem::file_size(path)); }

// The share of a recording read, as progress of `phase`.
research::StreamProgress progress_of(const char* phase, const std::string& path)
{
    const auto total = size_of(path);
    report_progress(phase, 0, total);
    return [phase, total](std::uint64_t read) { report_progress(phase, static_cast<double>(read), total); };
}

// First and last receive time (Unix ns) and whether there are events, in one pass.
struct Span {
    std::int64_t first = 0, last = 0;
    bool events = false;
};

Span span_of(const std::string& path)
{
    RecordingFile file(path);
    if (!file) throw std::runtime_error(std::format("cannot open session '{}'", path));
    auto& input = file.stream();
    Span span;
    replay(input, [&](const MarketEvent& event) {
        span.events = true;
        const auto time = event.time.receive_unix_ns;
        if (time <= 0) return;
        span.first = span.first == 0 ? time : std::min(span.first, time);
        span.last = std::max(span.last, time);
    }, {}, ignore_controls);
    return span;
}

InstrumentSpec checked_home(const std::string& config, const std::vector<std::string>& overrides,
                            const std::vector<InstrumentSpec>& specs, const InstrumentSpec& base)
{
    const auto home = scenario::load_paper_scenario(config, overrides, specs).home_spec();
    if (home.quote_asset != base.quote_asset || home.quote_decimals != base.quote_decimals)
        throw std::runtime_error("All candidates must use the same valuation currency as the base configuration.");
    return home;
}

struct Search {
    research::SearchDefinition definition;
    std::vector<research::Candidate> candidates;
    std::vector<InstrumentSpec> specs;
    InstrumentSpec home;
};

Search load(const std::vector<std::string>& recordings, const std::string& config, const std::string& search)
{
    Search out{research::load_search(search), {}, scenario::read_common_session_instruments(recordings), {}};
    out.candidates = research::grid(out.definition.parameters);
    out.home = scenario::load_paper_scenario(config, {}, out.specs).home_spec();
    for (const auto& candidate : out.candidates) checked_home(config, candidate.overrides, out.specs, out.home);
    return out;
}

toml::array values_of(const research::Candidate& candidate)
{
    toml::array values;
    for (const auto& value : candidate.overrides) values.push_back(value);
    return values;
}
} // namespace

toml::table compare(const std::string& recording, const std::string& config, const std::string& assumptions)
{
    const auto definition = research::load_assumptions(assumptions);
    const auto specs = scenario::read_session_instruments(recording);
    const auto home = scenario::load_paper_scenario(config, {}, specs).home_spec();
    std::vector<std::vector<std::string>> overrides;
    std::vector<std::unique_ptr<scenario::PaperScenario>> scenarios;
    std::vector<std::unique_ptr<report::ReplayJournal>> journals; // each scenario's equity, for one chart
    std::vector<research::Watch> watches;
    for (const auto& choice : definition.scenarios) {
        checked_home(config, choice.overrides, specs, home);
        overrides.push_back(choice.overrides);
        scenarios.push_back(std::make_unique<scenario::PaperScenario>(
            scenario::load_paper_scenario(config, choice.overrides, specs)));
        journals.push_back(std::make_unique<report::ReplayJournal>(scenarios.back()->config));
        auto* journal = journals.back().get();
        watches.push_back({journal, [journal](const engine::Session& session) { journal->attach(session); }});
    }
    std::int64_t skipped = 0;
    const auto runs = research::run_streamed(recording, config, overrides, specs, watches,
                                             progress_of("scenarios", recording), &skipped);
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
        const auto curve = journals[i]->series(home.quote_decimals);
        toml::table series;
        for (const auto* key : {"start_unix_ns", "initial_equity", "equity"})
            if (const auto* node = curve.get(key)) series.insert(key, *node);
        row.insert("series", std::move(series));
        rows.push_back(std::move(row));
    }
    toml::table body{{"home_asset", home.quote_asset}, {"rows", std::move(rows)}};
    // A run steered by hand: its commands are not replayed here, so the scenario without
    // overrides is not that run.
    if (skipped > 0) body.insert("skipped_controls", skipped);
    return body;
}

toml::table optimize_check(const std::string& train, const std::string& test, const std::string& search)
{
    const auto candidates = research::grid(research::load_search(search).parameters).size();
    const auto training = span_of(train);
    const auto holdout = span_of(test);
    if (!training.events || !holdout.events) throw std::runtime_error("Train and test recordings must contain events.");
    if (training.first && holdout.first && training.first <= holdout.last && holdout.first <= training.last)
        throw std::runtime_error("Train and test recording times overlap. Choose a separate held-out recording.");
    if (std::filesystem::file_size(train) == std::filesystem::file_size(test)) {
        RecordingFile left(train), right(test);
        using Reader = std::istreambuf_iterator<char>;
        if (std::equal(Reader(left.stream()), Reader(), Reader(right.stream()), Reader()))
            throw std::runtime_error("Train and test recordings are identical.");
    }
    return toml::table{{"candidate_count", static_cast<std::int64_t>(candidates)}};
}

toml::table optimize_train(const std::string& train, const std::string& config, const std::string& search,
                           std::size_t shard, std::size_t shards)
{
    if (shards == 0 || shard >= shards) throw std::runtime_error("invalid search shard");
    const auto input = load({train}, config, search);
    std::vector<std::size_t> mine;
    std::vector<std::vector<std::string>> overrides;
    for (std::size_t i = shard; i < input.candidates.size(); i += shards) {
        mine.push_back(i);
        overrides.push_back(input.candidates[i].overrides);
    }
    const auto runs = research::run_streamed(train, config, overrides, input.specs, {}, progress_of("train", train));
    toml::array results;
    for (std::size_t k = 0; k < runs.size(); ++k)
        results.push_back(toml::table{
            {"candidate", static_cast<std::int64_t>(mine[k])}, {"pnl", std::to_string(runs[k].pnl_quote_atoms)},
            {"round_trips", std::to_string(runs[k].round_trips)},
            {"drawdown", std::to_string(runs[k].max_drawdown_quote_atoms)},
            {"fees", std::to_string(runs[k].fees_quote_atoms)}});
    return toml::table{{"candidate_count", static_cast<std::int64_t>(input.candidates.size())},
                       {"results", std::move(results)}};
}

toml::table optimize_finish(const std::string& train, const std::string& test, const std::string& config,
                            const std::string& search, const std::string& trained_json)
{
    const auto input = load({train, test}, config, search);
    const auto& candidates = input.candidates;
    const auto& home = input.home;
    // The shards' training results, every candidate exactly once.
    std::vector<research::RunMetrics> runs(candidates.size());
    std::vector<bool> seen(candidates.size(), false);
    for (const auto& shard : nlohmann::json::parse(trained_json)) {
        for (const auto& result : shard.at("results")) {
            const auto index = result.at("candidate").get<std::size_t>();
            if (index >= candidates.size() || seen[index]) throw std::runtime_error("search shards do not match the grid");
            seen[index] = true;
            runs[index] = {std::stoll(result.at("pnl").get<std::string>()),
                           std::stoll(result.at("round_trips").get<std::string>()),
                           std::stoll(result.at("drawdown").get<std::string>()),
                           std::stoll(result.at("fees").get<std::string>())};
        }
    }
    if (std::find(seen.begin(), seen.end(), false) != seen.end()) throw std::runtime_error("a search shard is missing");
    std::vector<research::Totals> trained(candidates.size());
    for (std::size_t i = 0; i < candidates.size(); ++i) trained[i].add(runs[i]);
    const auto ranked = research::rank(candidates, trained, input.definition.min_round_trips, input.definition.selection);
    // Every candidate's training result, for the heat map: the plateau and the spikes
    // are visible only with the whole grid, not with the leaders.
    toml::array grid;
    for (std::size_t i = 0; i < ranked.size(); ++i) {
        const auto& rank = ranked[i];
        grid.push_back(toml::table{
            {"rank", std::to_string(i + 1)}, {"eligible", rank.eligible},
            {"score", signed_format_atoms(rank.score, home.quote_decimals)},
            {"train", signed_format_atoms(trained[rank.candidate].pnl_quote_atoms, home.quote_decimals)},
            {"round_trips", std::to_string(trained[rank.candidate].round_trips)},
            {"parameters", values_of(candidates[rank.candidate])}});
    }
    // The leaders on the held-out recording, all in one pass.
    const auto shown = std::min(input.definition.show, ranked.size());
    std::vector<std::vector<std::string>> leaders;
    for (std::size_t i = 0; i < shown; ++i) leaders.push_back(candidates[ranked[i].candidate].overrides);
    const auto tested = research::run_streamed(test, config, leaders, input.specs, {}, progress_of("test", test));
    toml::array rows;
    for (std::size_t i = 0; i < shown; ++i) {
        const auto& rank = ranked[i];
        const auto& candidate = candidates[rank.candidate];
        auto row = toml::table{
            {"rank", std::to_string(i + 1)}, {"eligible", rank.eligible},
            {"score", signed_format_atoms(rank.score, home.quote_decimals)},
            {"train", signed_format_atoms(trained[rank.candidate].pnl_quote_atoms, home.quote_decimals)},
            {"test", metrics(tested[i], home)},
            {"round_trips", std::to_string(trained[rank.candidate].round_trips)},
            {"parameters", values_of(candidate)}};
        if (rank.eligible)
            row.insert("config", scenario::effective_config_text(config, candidate.overrides, input.specs));
        rows.push_back(std::move(row));
    }
    return toml::table{{"home_asset", home.quote_asset},
        {"candidate_count", std::to_string(candidates.size())}, {"rows", std::move(rows)}, {"grid", std::move(grid)}};
}

toml::table optimize(const std::string& train, const std::string& test, const std::string& config,
                     const std::string& search)
{
    optimize_check(train, test, search);
    const auto shard = optimize_train(train, config, search, 0, 1);
    std::ostringstream json;
    json << '[' << toml::json_formatter{shard} << ']';
    return optimize_finish(train, test, config, search, json.str());
}
} // namespace tickforge::web
