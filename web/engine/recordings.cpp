// What the recordings library shows about one recording, read with the same replay()
// that validates every recording: instruments, events, trades, the time it covers, and
// the stretches without a trusted book (gaps). A recording without its footer (the tab closed
// during the run) is reported as incomplete, with what could be read before the end.
#include <tickforge/core/book_tracker.hpp>
#include <tickforge/core/replay.hpp>
#include <tickforge/report/report.hpp>
#include <toml.hpp>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace tickforge;

toml::table summarize(const char* path)
{
    RecordingFile file(path);
    if (!file) throw std::runtime_error("Could not open the recording.");
    auto& input = file.stream();
    std::int64_t events = 0, trades = 0, controls = 0;
    std::optional<std::int64_t> first_unix, first_elapsed, last_elapsed;
    std::map<std::string, std::int64_t> resets;
    SessionMetadata metadata;
    bool header = false;
    std::string problem;
    // Gaps: a book that was trusted stops being trusted (a disconnect, a stale feed, a
    // sequence gap) until it is synchronized again, by the engine's own BookTracker. The
    // start before the first snapshot and the shutdown at the end are not gaps.
    struct Gap { InstrumentId instrument; std::string reason; std::int64_t from; std::optional<std::int64_t> to; };
    constexpr std::size_t listed_gaps = 50;
    std::vector<BookTracker> trackers;
    std::vector<bool> trusted;
    std::vector<std::optional<std::size_t>> open; // the instrument's open gap, by index
    std::vector<Gap> gaps;
    std::int64_t gap_count = 0;
    try {
        replay(input, [&](const MarketEvent& event) {
            ++events;
            if (!first_unix) {
                first_unix = event.time.receive_unix_ns;
                first_elapsed = event.time.receive_elapsed_ns;
            }
            last_elapsed = event.time.receive_elapsed_ns;
            if (std::holds_alternative<Trade>(event.data)) ++trades;
            const auto* reset = std::get_if<BookReset>(&event.data);
            if (reset) ++resets[reset->reason];
            const auto id = event.instrument;
            if (id >= trackers.size() || std::holds_alternative<Trade>(event.data)) return;
            std::visit([&](const auto& data) {
                if constexpr (!std::is_same_v<std::decay_t<decltype(data)>, Trade>) trackers[id].apply(data);
            }, event.data);
            const bool now = trackers[id].view().synchronized();
            const auto at = event.time.receive_elapsed_ns - *first_elapsed;
            if (trusted[id] && !now && !(reset && reset->reason == "shutdown")) {
                ++gap_count;
                if (gaps.size() < listed_gaps) {
                    gaps.push_back({id, reset ? reset->reason : std::string("book_invalid"), at, std::nullopt});
                    open[id] = gaps.size() - 1;
                }
            } else if (!trusted[id] && now && open[id]) {
                gaps[*open[id]].to = at;
                open[id].reset();
            }
            trusted[id] = now;
        }, [&](const SessionMetadata& read) {
            metadata = read;
            header = true;
            trackers.assign(read.instruments.size(), BookTracker{});
            trusted.assign(read.instruments.size(), false);
            open.assign(read.instruments.size(), std::nullopt);
        }, [&](const ControlEvent&) { ++controls; });
    } catch (const std::exception& error) {
        if (!header) throw;
        problem = error.what();
    }
    toml::array symbols;
    for (const auto& spec : metadata.instruments) symbols.push_back(spec.symbol);
    toml::table reasons;
    for (const auto& [reason, count] : resets) reasons.insert(reason, count);
    // Gaps as session time since the first event; `to` is absent when the book never
    // came back before the recording ended.
    toml::array gap_list;
    for (const auto& gap : gaps) {
        toml::table entry{{"symbol", metadata.instruments.at(gap.instrument).symbol}, {"reason", gap.reason},
                          {"from_ns", std::to_string(gap.from)}};
        if (gap.to) entry.insert("to_ns", std::to_string(*gap.to));
        gap_list.push_back(std::move(entry));
    }
    toml::table out{{"version", metadata.version}, {"symbols", std::move(symbols)},
                    {"events", std::to_string(events)}, {"trades", std::to_string(trades)},
                    {"interruptions", gap_count}, {"gaps", std::move(gap_list)}, {"resets", std::move(reasons)},
                    {"controls", controls},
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
