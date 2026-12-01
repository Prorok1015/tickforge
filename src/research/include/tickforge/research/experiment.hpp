#pragma once

#include <tickforge/research/search.hpp>
#include <cstdint>
#include <functional>
#include <memory>

namespace tickforge::engine {
class Session;
class SessionObserver;
} // namespace tickforge::engine

namespace tickforge::research {
struct SearchDefinition {
    std::vector<Parameter> parameters;
    std::int64_t min_round_trips = 1;
    Selection selection = Selection::plateau;
    std::size_t show = 10;
};

struct ComparisonScenario {
    std::string name;
    std::vector<std::string> overrides;
};

struct ComparisonDefinition {
    std::vector<ComparisonScenario> scenarios;
    std::size_t baseline = 0;
};

SearchDefinition load_search(const std::string& path);
ComparisonDefinition load_assumptions(const std::string& path);
RunMetrics run_strategy(const std::string& config, const std::vector<std::string>& overrides,
                        const Session& events, const std::vector<InstrumentSpec>& instruments);

// Another observer of the same run (a report journal, say): `observer` sees every
// callback after the metrics do, and `started` receives the session before its first event.
struct Watch {
    engine::SessionObserver* observer = nullptr;
    std::function<void(const engine::Session&)> started;
};
RunMetrics run_strategy(const std::string& config, const std::vector<std::string>& overrides,
                        const Session& events, const std::vector<InstrumentSpec>& instruments, const Watch& watch);

// One strategy run fed one event at a time: what run_strategy does over a loaded
// session, for callers that read the recording as they go.
class StrategyRun {
public:
    StrategyRun(const std::string& config, const std::vector<std::string>& overrides,
                const std::vector<InstrumentSpec>& instruments, const Watch& watch = {});
    ~StrategyRun();
    StrategyRun(StrategyRun&&) noexcept;
    StrategyRun& operator=(StrategyRun&&) noexcept;
    void on_event(const MarketEvent& event);
    RunMetrics finish();
    // The run's session, for a live view of it and for manual commands.
    engine::Session& session();
    const engine::Session& session() const;
private:
    struct State;
    std::unique_ptr<State> state_;
};

// Bytes of the recording read so far, every few thousand events.
using StreamProgress = std::function<void(std::uint64_t read)>;

// Runs every set of overrides on one recording in a single pass: each event is read
// once and handed to every run, and no event is kept, so memory holds the runs, not
// the recording. Results are those of run_strategy, in the order of `overrides`;
// `watches[i]` (when given) observes run i. A recording's manual control commands
// belong to the run that was steered, not to the market, so they are skipped;
// `skipped_controls` (when given) counts them.
std::vector<RunMetrics> run_streamed(const std::string& recording, const std::string& config,
                                     const std::vector<std::vector<std::string>>& overrides,
                                     const std::vector<InstrumentSpec>& instruments,
                                     const std::vector<Watch>& watches = {}, const StreamProgress& progress = {},
                                     std::int64_t* skipped_controls = nullptr);
} // namespace tickforge::research
