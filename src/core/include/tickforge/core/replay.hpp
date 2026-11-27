#pragma once

#include <tickforge/core/events.hpp>
#include <functional>
#include <iosfwd>
#include <string_view>
#include <vector>

namespace tickforge {

struct SessionMetadata {
    int version = 4;
    std::vector<InstrumentSpec> instruments = {btcusdt_legacy_spec()};
};

using EventHandler = std::function<void(const MarketEvent&)>;
using HeaderHandler = std::function<void(const SessionMetadata&)>;

// Reads only the header (and instrument table in v5) of a session stream or file.
SessionMetadata read_session_metadata(std::istream& input);
SessionMetadata read_session_metadata_file(std::string_view path);

// Calls `on_header` (if set) once after validating the header, then `handler` once per
// validated event in file order, and returns the session metadata.
// An error aborts replay; previously delivered events are not rolled back.
SessionMetadata replay(std::istream& input, const EventHandler& handler, const HeaderHandler& on_header = {});

} // namespace tickforge
