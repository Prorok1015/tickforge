#pragma once
#include <tickforge/engine/session.hpp>
#include <tickforge/scenario/paper_scenario.hpp>
#include <toml.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Report format version 1, shared by the CLI (--report-json) and the browser workspace
// (docs/web-research.md): an envelope naming the format, version, kind, and engine, a
// kind-specific body, and the inputs the run read with their SHA-256.
namespace tickforge::report {

// Stretches of session time (whole seconds) without a trusted value. A second with no
// row and no gap is quiet (nothing changed), not missing.
class Gaps {
public:
    struct Gap { std::int64_t from; std::optional<std::int64_t> to; }; // to: absent until the end
    void missing(std::int64_t second);
    void present(std::int64_t second);
    const std::vector<Gap>& list() const { return gaps_; }
private:
    std::vector<Gap> gaps_;
    bool open_ = false;
};

// One-second candles of the mid price, kept as twice the mid so they stay exact, with
// the closing trusted bid (the valuation price).
struct Candles {
    std::vector<std::int64_t> t, open2, high2, low2, close2, bid;
    Gaps gaps;
    void add(std::int64_t second, std::int64_t mid2, std::int64_t bid_atoms);
};

// Account equity at the end of each second, with total and unrealized PnL.
struct EquityRows {
    std::vector<std::int64_t> t, equity, pnl, unrealized;
    Gaps gaps;
    void add(std::int64_t second, std::int64_t equity_atoms, std::int64_t pnl_atoms, std::int64_t unrealized_atoms);
};

// How much of the series a reader already has: rows per instrument and equity rows.
struct SeriesCursor {
    std::vector<std::size_t> prices;
    std::size_t equity = 0;
};

// Collects the order reports, fills, and chart series of one session for a replay report.
// attach() the session once it exists: equity samples read its valuation.
class ReplayJournal final : public engine::SessionObserver {
public:
    explicit ReplayJournal(const execution::PaperConfig& config) : config_(config) {}
    void attach(const engine::Session& session) { session_ = &session; }
    void on_market(const MarketEvent& event, bool available, std::optional<Level> bid,
                   std::optional<Level> ask) override;
    void on_report(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal,
                   bool first) override;
    std::int64_t requests() const { return requests_; }
    const toml::array& orders() const { return orders_; }
    const toml::array& fills() const { return fills_; }
    // The `series` table: per-instrument candles and account equity (docs/web-research.md).
    toml::table series(int home_decimals) const;
    // The same table with only the rows from `from` on, for a live view that already has
    // the earlier ones. It repeats the last row the reader has (the second may have gone
    // on since) and always lists every gap. `from` moves to the end.
    toml::table series_since(int home_decimals, SeriesCursor& from) const;
    // Only the `equity` table of series_since, from row `from` on (the same rule).
    toml::table equity_since(int home_decimals, std::size_t& from) const;
private:
    const execution::PaperConfig& config_;
    const engine::Session* session_ = nullptr;
    std::int64_t requests_ = 0;
    toml::array orders_;
    toml::array fills_;
    std::optional<std::int64_t> start_unix_ns_;
    std::optional<std::int64_t> initial_equity_;
    std::vector<Candles> prices_; // by instrument ID
    EquityRows equity_;
};

// The body of a replay report after Session::finish(): events, requests, balances,
// journal, chart series, and, when a trusted bid valued the position, equity and pnl.
toml::table replay_body(const scenario::PaperScenario& scenario, const engine::Session& session,
                        const ReplayJournal& journal, std::int64_t events);

// Adds the envelope: format, version 1, kind, and the engine version.
void seal(toml::table& report, std::string_view kind);

// One entry of `inputs`: name, size in bytes, and SHA-256 of the content.
toml::table input_file(std::string_view name, std::string_view content);

std::string to_json(const toml::table& report);

// SHA-256 of `bytes` as 64 lowercase hex digits (FIPS 180-4).
std::string sha256_hex(std::string_view bytes);
// The same of a file, read in pieces.
std::string sha256_file(const std::string& path);

} // namespace tickforge::report
