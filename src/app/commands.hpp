#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::app {
// Splits "BTCUSDT" or "BTCUSDT,ETHUSDT,ETHBTC" into non-empty parts; nullopt on empty items.
inline std::optional<std::vector<std::string>> split_symbol_list(std::string_view raw)
{
    if (raw.empty()) return std::nullopt;
    std::vector<std::string> out;
    std::size_t start = 0;
    for (;;) {
        const auto comma = raw.find(',', start);
        const auto part = raw.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start);
        if (part.empty()) return std::nullopt;
        out.emplace_back(part);
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return out;
}

void replay_session(std::string_view path);
void capture_session(std::string_view path, unsigned seconds, const std::vector<std::string>& symbols);
inline void capture_session(std::string_view path, unsigned seconds, std::string_view symbol = "BTCUSDT")
{
    capture_session(path, seconds, std::vector<std::string>{std::string(symbol)});
}

struct PaperOptions {
    bool tui = false;
    bool summary_only = false;
    bool automatic = false;          // strategy command: decisions come from [strategy]
    std::string session;
    std::string config;
    std::vector<std::string> overrides; // --set key=value, in command-line order
    std::string report_prefix;       // empty: no machine-readable report files
    std::string report_json;         // empty: none; else a new file with the report format v1 (as the web)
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
