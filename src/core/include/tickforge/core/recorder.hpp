#pragma once

#include <tickforge/core/events.hpp>
#include <cstdio>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge {

// Writes a session in format v6 (docs/session-format.md): the header, one row per market
// event in order with the manual control commands between them, and the footer that
// marks it complete. Where the text goes is the caller's:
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
    SessionRecorder(std::vector<InstrumentSpec> instruments, Sink sink, const EventTime& last, int version = 6);
    ~SessionRecorder();
    SessionRecorder(const SessionRecorder&) = delete;
    SessionRecorder& operator=(const SessionRecorder&) = delete;
    void append(const MarketEvent& event);
    // A control command, right after the last appended event (v6 only).
    void append(const ControlEvent& control);
    void finish();
private:
    void write(const std::string& text);
    void start();
    std::FILE* file_ = nullptr;
    Sink sink_;
    std::vector<InstrumentSpec> instruments_;
    std::int64_t ordinal_ = 0;
    std::int64_t elapsed_ = 0;
    int version_ = 6;
    bool finished_ = false;
};

} // namespace tickforge
