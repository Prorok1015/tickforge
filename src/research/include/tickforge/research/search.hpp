#pragma once
#include <tickforge/core/events.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace tickforge::research {

// One searched setting and the values to try, in order (a grid axis).
struct Parameter {
    std::string key;                 // a config override key, e.g. "strategy.entry_below"
    std::vector<std::string> values; // config text, e.g. "0.10%"
};

// One point of the grid: an index per parameter.
struct Candidate {
    std::vector<std::size_t> position;
    std::vector<std::string> overrides; // "key=value" in parameter order
};

// The full grid in a fixed order: the last parameter varies fastest.
std::vector<Candidate> grid(const std::vector<Parameter>& parameters);

// Two candidates are neighbours when exactly one parameter differs by one step.
bool neighbours(const Candidate& left, const Candidate& right);

// What one run of a candidate on one recording produced.
struct RunMetrics {
    std::int64_t pnl_quote_atoms = 0;          // realized + unrealized at the last trusted bid
    std::int64_t round_trips = 0;              // sell orders that ended with a fill
    std::int64_t max_drawdown_quote_atoms = 0; // deepest equity fall from a previous peak
    std::int64_t fees_quote_atoms = 0;
};

// Sums over several recordings; drawdown is the worst single run.
struct Totals {
    std::int64_t pnl_quote_atoms = 0;
    std::int64_t round_trips = 0;
    std::int64_t max_drawdown_quote_atoms = 0;
    std::int64_t fees_quote_atoms = 0;
    void add(const RunMetrics& run);
};

using Session = std::vector<MarketEvent>;
// Runs the candidate's overrides on one recording. Called concurrently from several
// threads; it must use only its arguments and its own state.
using Evaluate = std::function<RunMetrics(const std::vector<std::string>& overrides, const Session& events)>;

// Every candidate on every session, split over `threads` workers. Results come back in
// candidate order, whatever the thread count, so a search is reproducible.
std::vector<Totals> evaluate(const std::vector<Candidate>& candidates, const std::vector<const Session*>& sessions,
                             const Evaluate& run, unsigned threads);

enum class Selection { best, plateau };

struct Ranked {
    std::size_t candidate;
    bool eligible;        // enough round trips to mean anything
    std::int64_t score;   // train PnL, or its average with the grid neighbours (plateau)
};

// Ranks candidates by their training results only: ineligible ones last, then by
// score (higher first), then by candidate order. A search never looks at test data.
std::vector<Ranked> rank(const std::vector<Candidate>& candidates, const std::vector<Totals>& train,
                         std::int64_t min_round_trips, Selection selection);

// Loads a recorded session into memory, once, for many runs.
Session load_session(const std::string& path);

} // namespace tickforge::research
