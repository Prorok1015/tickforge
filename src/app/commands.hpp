#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::app {
void replay_session(std::string_view path);
void capture_session(std::string_view path, unsigned seconds, std::string_view symbol = "BTCUSDT");

struct PaperOptions {
    bool automatic = false;          // strategy command: decisions come from [strategy]
    std::string session;
    std::string config;
    std::vector<std::string> overrides; // --set key=value, in command-line order
    std::string report_prefix;       // empty: no machine-readable report files
    std::string state_path;          // empty: ephemeral run; non-empty: load/save ledger & open orders
};
void paper_session(const PaperOptions& options);

struct LiveOptions {
    std::string config;
    std::string symbol;       // empty: use config `instrument` if set, otherwise BTCUSDT
    std::vector<std::string> overrides;
    std::string report_prefix;
    std::string record_path;  // empty: the live session is not recorded
    std::string state_path;   // empty: ephemeral run; non-empty: load/save ledger & open orders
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

struct CompareOptions {
    std::string config;
    std::string assumptions;            // named scenarios and baseline (TOML)
    std::vector<std::string> overrides; // --set key=value, applied before each scenario
    std::vector<std::string> sessions;  // recorded sessions to run every scenario on
    std::string report_prefix;          // writes PREFIX-scenarios.csv and PREFIX-runs.csv
    unsigned threads = 0;               // 0: one per hardware thread
};
// Offline comparison of named scenarios across recorded sessions.
void compare_session(const CompareOptions& options);
}
