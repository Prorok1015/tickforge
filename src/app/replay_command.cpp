#include "commands.hpp"
#include <tickforge/core/replay.hpp>
#include <tickforge/console/replay_reporter.hpp>

#include <format>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>

namespace tickforge::app {
void replay_session(std::string_view path)
{
    std::ifstream input{std::string(path)};
    if (!input) throw std::runtime_error(std::format("cannot open session '{}'", path));
    std::optional<ReplayReporter> reporter;
    // The market and its books; a recorded run's manual commands are not shown here.
    replay(input, [&](const MarketEvent& event) { reporter->on_event(event); },
           [&](const SessionMetadata& meta) { reporter.emplace(path, meta); }, ignore_controls);
    reporter->summary();
}
} // namespace tickforge::app
