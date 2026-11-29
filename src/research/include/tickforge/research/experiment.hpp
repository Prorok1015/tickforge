#pragma once

#include <tickforge/research/search.hpp>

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
} // namespace tickforge::research
