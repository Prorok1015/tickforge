#pragma once
#include <tickforge/engine/session.hpp>
#include <tickforge/scenario/paper_scenario.hpp>
#include <toml.hpp>
#include <cstdint>
#include <string>
#include <string_view>

// Report format version 1, shared by the CLI (--report-json) and the browser workspace
// (docs/web-research.md): an envelope naming the format, version, kind, and engine, a
// kind-specific body, and the inputs the run read with their SHA-256.
namespace tickforge::report {

// Collects the order reports and fills of one session for a replay report.
class ReplayJournal final : public engine::SessionObserver {
public:
    explicit ReplayJournal(const execution::PaperConfig& config) : config_(config) {}
    void on_report(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal,
                   bool first) override;
    std::int64_t requests() const { return requests_; }
    const toml::array& orders() const { return orders_; }
    const toml::array& fills() const { return fills_; }
private:
    const execution::PaperConfig& config_;
    std::int64_t requests_ = 0;
    toml::array orders_;
    toml::array fills_;
};

// The body of a replay report after Session::finish(): events, requests, balances,
// journal, and, when a trusted bid valued the position, equity and pnl.
toml::table replay_body(const scenario::PaperScenario& scenario, const engine::Session& session,
                        const ReplayJournal& journal, std::int64_t events);

// Adds the envelope: format, version 1, kind, and the engine version.
void seal(toml::table& report, std::string_view kind);

// One entry of `inputs`: name, size in bytes, and SHA-256 of the content.
toml::table input_file(std::string_view name, std::string_view content);

std::string to_json(const toml::table& report);

// SHA-256 of `bytes` as 64 lowercase hex digits (FIPS 180-4).
std::string sha256_hex(std::string_view bytes);

} // namespace tickforge::report
