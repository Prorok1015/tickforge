#pragma once

#include <tickforge/core/events.hpp>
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

// Reads only the header (and instrument table in v5) of a session stream or file.
SessionMetadata read_session_metadata(std::istream& input);
SessionMetadata read_session_metadata_file(std::string_view path);

// Calls `on_header` (if set) once after validating the header, then `handler` once per
// validated event in file order, and returns the session metadata.
// An error aborts replay; previously delivered events are not rolled back.
SessionMetadata replay(std::istream& input, const EventHandler& handler, const HeaderHandler& on_header = {});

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
