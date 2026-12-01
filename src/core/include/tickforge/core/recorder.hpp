#pragma once

#include <tickforge/core/events.hpp>
#include <cstdio>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge {

// Writes a session in format v5 (docs/session-format.md): the header, one row per event
// in order, and the footer that marks it complete. Where the text goes is the caller's:
// a new file (created exclusively and flushed after every row), or any sink, such as the
// browser's buffer to the Origin Private File System. A sink that throws stops the run.
class SessionRecorder {
public:
    using Sink = std::function<void(std::string_view)>;
    explicit SessionRecorder(const std::string& path);
    SessionRecorder(const std::string& path, std::vector<InstrumentSpec> instruments);
    SessionRecorder(std::vector<InstrumentSpec> instruments, Sink sink);
    // Continues an unfinished recording (see replay_unfinished): no header is written,
    // and the next event must follow `last`.
    SessionRecorder(std::vector<InstrumentSpec> instruments, Sink sink, const EventTime& last);
    ~SessionRecorder();
    SessionRecorder(const SessionRecorder&) = delete;
    SessionRecorder& operator=(const SessionRecorder&) = delete;
    void append(const MarketEvent& event);
    void finish();
private:
    void write(const std::string& text);
    void start();
    std::FILE* file_ = nullptr;
    Sink sink_;
    std::vector<InstrumentSpec> instruments_;
    std::int64_t ordinal_ = 0;
    std::int64_t elapsed_ = 0;
    bool finished_ = false;
};

} // namespace tickforge
