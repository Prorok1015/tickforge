#pragma once

#include <tickforge/research/search.hpp>
#include <functional>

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
} // namespace tickforge::research
