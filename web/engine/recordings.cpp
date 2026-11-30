// What the recordings library shows about one recording, read with the same replay()
// that validates every recording: instruments, events, trades, the time it covers, and
// the stretches without a trusted book. A recording without its footer (the tab closed
// during the run) is reported as incomplete, with what could be read before the end.
#include <tickforge/core/replay.hpp>
#include <tickforge/report/report.hpp>
#include <toml.hpp>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>

namespace {
using namespace tickforge;

toml::table summarize(const char* path)
{
    RecordingFile file(path);
    if (!file) throw std::runtime_error("Could not open the recording.");
    auto& input = file.stream();
    std::int64_t events = 0, trades = 0;
    std::optional<std::int64_t> first_unix, first_elapsed, last_elapsed;
    std::map<std::string, std::int64_t> resets;
    SessionMetadata metadata;
    bool header = false;
    std::string problem;
    try {
        replay(input, [&](const MarketEvent& event) {
            ++events;
            if (!first_unix) {
                first_unix = event.time.receive_unix_ns;
                first_elapsed = event.time.receive_elapsed_ns;
            }
            last_elapsed = event.time.receive_elapsed_ns;
            if (std::holds_alternative<Trade>(event.data)) ++trades;
            if (const auto* reset = std::get_if<BookReset>(&event.data)) ++resets[reset->reason];
        }, [&](const SessionMetadata& read) {
            metadata = read;
            header = true;
        });
    } catch (const std::exception& error) {
        if (!header) throw;
        problem = error.what();
    }
    toml::array symbols;
    for (const auto& spec : metadata.instruments) symbols.push_back(spec.symbol);
    toml::table reasons;
    for (const auto& [reason, count] : resets) reasons.insert(reason, count);
    // Interruptions: the feed lost the books while running (not its start or end).
    const auto count = [&](const char* reason) { return resets.contains(reason) ? resets[reason] : 0; };
    toml::table out{{"version", metadata.version}, {"symbols", std::move(symbols)},
                    {"events", std::to_string(events)}, {"trades", std::to_string(trades)},
                    {"interruptions", count("disconnect") + count("stale_depth")}, {"resets", std::move(reasons)},
                    {"complete", problem.empty()}};
    if (first_unix) out.insert("start_unix_ns", std::to_string(*first_unix));
    if (first_elapsed && last_elapsed) out.insert("duration_ns", std::to_string(*last_elapsed - *first_elapsed));
    if (!problem.empty()) out.insert("problem", problem);
    return out;
}
} // namespace

extern "C" const char* tickforge_recording_summary(const char* path)
{
    static std::string result;
    toml::table document;
    try {
        document = summarize(path);
    } catch (const std::exception& error) {
        document = toml::table{{"error", error.what()}};
    }
    result = report::to_json(document);
    return result.c_str();
}
