#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::app {
void replay_session(std::string_view path);
void capture_session(std::string_view path, unsigned seconds);

struct PaperOptions {
    bool automatic = false;          // strategy command: decisions come from [strategy]
    std::string session;
    std::string config;
    std::vector<std::string> overrides; // --set key=value, in command-line order
    std::string report_prefix;       // empty: no machine-readable report files
};
void paper_session(const PaperOptions& options);

struct LiveOptions {
    std::string config;
    std::vector<std::string> overrides;
    std::string report_prefix;
    std::string record_path;  // empty: the live session is not recorded
    unsigned seconds = 600;
    bool plain = false;       // journal lines instead of the full-screen view
};
// Forward paper trading on the live public feed (requires a live-enabled build).
void live_session(const LiveOptions& options);

struct OptimizeOptions {
    std::string config;
    std::string search;                 // grid and selection rules (TOML)
    std::vector<std::string> overrides; // applied to every candidate first
    std::vector<std::string> train;     // sessions the choice is made on
    std::vector<std::string> test;      // sessions only the leading candidates are checked on
    std::string report_prefix;
    unsigned threads = 0;               // 0: one per hardware thread
};
// Offline parameter search over recorded sessions.
void optimize_session(const OptimizeOptions& options);
}
