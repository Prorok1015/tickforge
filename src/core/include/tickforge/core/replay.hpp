#pragma once

#include <tickforge/core/events.hpp>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge {

struct SessionMetadata {
    int version = 4;
    std::vector<InstrumentSpec> instruments = {btcusdt_legacy_spec()};
};

using EventHandler = std::function<void(const MarketEvent&)>;
using HeaderHandler = std::function<void(const SessionMetadata&)>;
// Manual control commands of a v6 recording, in order with the events. A reader that
// reproduces a run applies them; one that only reads the market says so with
// ignore_controls. Without a handler a control row is an error, never silently dropped.
using ControlHandler = std::function<void(const ControlEvent&)>;
inline const ControlHandler ignore_controls = [](const ControlEvent&) {};

// Reads only the header (and instrument table in v5) of a session stream or file.
SessionMetadata read_session_metadata(std::istream& input);
SessionMetadata read_session_metadata_file(std::string_view path);

// Calls `on_header` (if set) once after validating the header, then `handler` once per
// validated event in file order, and returns the session metadata.
// An error aborts replay; previously delivered events are not rolled back.
SessionMetadata replay(std::istream& input, const EventHandler& handler, const HeaderHandler& on_header = {},
                       const ControlHandler& on_control = {});

// Where an unfinished recording stands, for continuing it.
struct UnfinishedSession {
    SessionMetadata metadata;
    EventTime last{0, 0, 0, 0};     // the last whole event (ordinal 0: none)
    std::uint64_t complete_bytes = 0; // the file up to and including that event's line
};

// Only for continuing a live run after its page went away: replays a v5 or v6 recording
// that has no footer yet, and stops before a last line that was cut short (its bytes
// start at `complete_bytes`; the writer cuts them off and appends from there). Every
// whole line is validated as replay() does. A recording with its footer is finished
// and is refused; replay() still refuses recordings without one.
UnfinishedSession replay_unfinished(std::istream& input, const EventHandler& handler,
                                    const HeaderHandler& on_header = {}, const ControlHandler& on_control = {});

// A recording opened for one pass with a large read buffer. In the browser a recording
// is read in place through WORKERFS, where every read of the stream is a separate file
// slice; a 1 MiB buffer keeps those few.
class RecordingFile {
public:
    explicit RecordingFile(const std::string& path) : buffer_(std::size_t{1} << 20)
    {
        input_.rdbuf()->pubsetbuf(buffer_.data(), static_cast<std::streamsize>(buffer_.size()));
        input_.open(path, std::ios::binary);
    }
    RecordingFile(const RecordingFile&) = delete;
    RecordingFile& operator=(const RecordingFile&) = delete;
    explicit operator bool() const { return static_cast<bool>(input_); }
    std::ifstream& stream() { return input_; }
private:
    std::vector<char> buffer_;
    std::ifstream input_;
};

} // namespace tickforge
