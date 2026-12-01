#include "experiments.hpp"
#include "live.hpp"
#include "progress.hpp"
#include <tickforge/core/replay.hpp>
#include <tickforge/core/units.hpp>
#include <tickforge/report/report.hpp>
#include <tickforge/research/experiment.hpp>
#include <tickforge/scenario/paper_scenario.hpp>
#include <toml.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <sstream>
#include <stdexcept>

#ifndef __EMSCRIPTEN__
#include <iostream>
#endif

namespace {
using namespace tickforge;

toml::table run(const char* market_path, const char* config_path)
{
    const auto instruments = scenario::read_session_instruments(market_path);
    const auto config = scenario::load_paper_scenario(config_path, {}, instruments);
    if (!config.has_strategy()) throw std::runtime_error("Replay requires [strategy] or [[strategies]].");
    report::ReplayJournal journal(config.config);
    auto session = scenario::make_session(config, journal);
    journal.attach(*session);
    RecordingFile file(market_path);
    if (!file) throw std::runtime_error("Could not open the recording.");
    auto& market = file.stream();
    // Progress is the share of the recording read, every few thousand events.
    const auto bytes = static_cast<double>(std::filesystem::file_size(market_path));
    std::int64_t events = 0;
    replay(market, [&](const MarketEvent& event) {
        session->on_event(event);
        events = event.time.ordinal;
        if (events % 5000 == 0)
            if (const auto read = market.tellg(); read >= 0) web::report_progress("replay", static_cast<double>(read), bytes);
    }, {}, [&](const ControlEvent& control) { session->apply_recorded(control); }); // the run's manual commands
    web::report_progress("replay", bytes, bytes);
    session->finish();
    return report::replay_body(config, *session, journal, events);
}

// Report format v1 (docs/web-research.md): an envelope that names the format, its
// version, the kind of report, and the engine that produced it. The page adds the
// input hashes. Errors are not reports and carry only `error`.
const char* json_report(std::string_view kind, const auto& execute)
{
    static std::string result;
    toml::table document;
    try {
        document = execute();
        report::seal(document, kind);
    } catch (const std::bad_alloc&) {
        document = toml::table{{"error", std::string(web::out_of_memory)}};
    } catch (const std::exception& error) {
        document = toml::table{{"error", error.what()}};
    }
    result = report::to_json(document);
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

// A step of a search split over workers: not a report, just its JSON or {"error": ...}.
const char* json_step(const auto& execute)
{
    static std::string result;
    toml::table document;
    try {
        document = execute();
    } catch (const std::bad_alloc&) {
        document = toml::table{{"error", std::string(tickforge::web::out_of_memory)}};
    } catch (const std::exception& error) {
        document = toml::table{{"error", error.what()}};
    }
    result = tickforge::report::to_json(document);
    return result.c_str();
}

extern "C" const char* tickforge_optimize_check(const char* train, const char* test, const char* search)
{
    return json_step([&] { return tickforge::web::optimize_check(train, test, search); });
}

extern "C" const char* tickforge_optimize_train(const char* train, const char* config, const char* search, int shard,
                                                int shards)
{
    return json_step([&] {
        return tickforge::web::optimize_train(train, config, search, static_cast<std::size_t>(shard),
                                              static_cast<std::size_t>(shards));
    });
}

// trained: a file holding the JSON array of every shard's output.
extern "C" const char* tickforge_optimize_finish(const char* train, const char* test, const char* config,
                                                 const char* search, const char* trained)
{
    return json_report("optimize", [&] {
        std::ifstream input(trained, std::ios::binary);
        if (!input) throw std::runtime_error("cannot open the search results");
        const std::string json{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        return tickforge::web::optimize_finish(train, test, config, search, json);
    });
}

// SHA-256 of a file read in pieces, or "" when it cannot be read.
extern "C" const char* tickforge_sha256_file(const char* path)
{
    static std::string result;
    try {
        result = tickforge::report::sha256_file(path);
    } catch (const std::exception&) {
        result.clear();
    }
    return result.c_str();
}

extern "C" const char* tickforge_recording_summary(const char* path);

#ifndef __EMSCRIPTEN__
int main(int argc, char** argv)
{
    if (argc == 3 && std::string_view(argv[1]) == "summary") {
        std::cout << tickforge_recording_summary(argv[2]) << '\n';
    } else if (argc == 3 && std::string_view(argv[1]) == "sha256") {
        std::cout << tickforge_sha256_file(argv[2]) << '\n';
    } else if (argc == 3) {
        std::cout << tickforge_replay(argv[1], argv[2]) << '\n';
    } else if (argc == 5 && std::string_view(argv[1]) == "compare") {
        std::cout << tickforge_compare(argv[2], argv[3], argv[4]) << '\n';
    } else if (argc == 6 && std::string_view(argv[1]) == "optimize") {
        std::cout << tickforge_optimize(argv[2], argv[3], argv[4], argv[5]) << '\n';
    } else if (argc == 7 && std::string_view(argv[1]) == "optimize-train") {
        std::cout << tickforge_optimize_train(argv[2], argv[3], argv[4], std::stoi(argv[5]), std::stoi(argv[6])) << '\n';
    } else if (argc == 7 && std::string_view(argv[1]) == "optimize-finish") {
        std::cout << tickforge_optimize_finish(argv[2], argv[3], argv[4], argv[5], argv[6]) << '\n';
    } else if (argc >= 5 && argc <= 7 && (std::string_view(argv[1]) == "live" || std::string_view(argv[1]) == "live-states")) {
        // [RECORDING ("-": none) [VARIANTS]]
        const std::string recording = argc >= 6 && std::string_view(argv[5]) != "-" ? argv[5] : "";
        const std::string variants = argc == 7 ? argv[6] : "";
        std::cout << tickforge::web::run_live_transcript(argv[2], argv[3], argv[4],
                                                         std::string_view(argv[1]) == "live-states", recording, variants)
                  << '\n';
    } else if (argc == 6 && std::string_view(argv[1]) == "validate") {
        std::cout << tickforge_validate(argv[2], argv[3], argv[4], argv[5]) << '\n';
    } else {
        std::cerr << "Usage: tickforge_web RECORDING CONFIG | compare RECORDING CONFIG ASSUMPTIONS"
                     " | optimize TRAIN TEST CONFIG SEARCH | optimize-train TRAIN CONFIG SEARCH SHARD SHARDS"
                     " | optimize-finish TRAIN TEST CONFIG SEARCH TRAINED_JSON"
                     " | live[-states] TRANSCRIPT CONFIG SYMBOLS [RECORDING|- [VARIANTS]] | summary RECORDING | sha256 FILE"
                     " | validate KIND CONFIG RESEARCH RECORDING\n";
        return 2;
    }
}
#endif
