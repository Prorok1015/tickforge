#pragma once
#include <tickforge/engine/session.hpp>
#include <tickforge/scenario/paper_scenario.hpp>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What a live paper-trading session looks like right now, as plain data and plain-text
// phrases: the result, what the bot is doing and why, the books with our orders, the
// wallet, and recent activity. It decides the content; a renderer only styles it (the
// terminal dashboard with ANSI colors, the browser with HTML), so both show the same.
namespace tickforge::live_view {

// How a renderer may style a line: good (green), bad (red), warn (yellow), accent (what
// the bot does now), muted (rules and hints), plain.
enum class Tone { plain, good, bad, warn, accent, muted };
std::string_view tone_name(Tone tone);

struct Line {
    Tone tone = Tone::plain;
    std::string text;
};

// Amounts are exact decimals, trimmed for reading (money to 4 decimals, with digit
// groups); `sign` is -1, 0, or 1 for coloring.
struct Signed {
    std::string text;
    int sign = 0;
};

struct Result {
    std::string asset;     // home asset
    Signed total;          // closed + open
    std::string percent;   // of the starting equity, signed
    Signed closed;
    Signed open;
    std::string equity;
    std::string start;
    std::string fees;
    std::string fees_percent;
    std::int64_t round_trips = 0;
};

struct StrategyRow {
    std::string id;
    Signed pnl;
    std::string cash;
    Line action;
};

// BOT (one strategy) or STRATEGIES (a portfolio).
struct Bot {
    std::optional<Line> banner;            // stopped, risk limit, or waiting for data
    std::vector<Line> lines;               // one strategy: open orders, plan, rules
    std::vector<StrategyRow> strategies;   // a portfolio: one row per strategy
};

struct OwnOrders {
    std::string quantity;
    std::string tags;      // portfolio strategies that own them, "a+b"
};

struct BookLevel {
    std::string price;
    std::string size;
    std::int64_t size_atoms = 0;          // for depth bars
    std::optional<OwnOrders> ours;
};

struct Market {
    std::string symbol;
    std::string base_asset;
    std::string quote_asset;
    bool live = false;                     // the book is trusted
    std::optional<std::string> spread;     // absent while a side is empty
    std::vector<BookLevel> asks;           // best first
    std::vector<BookLevel> bids;           // best first
    std::vector<Line> outside;             // our orders beyond the shown levels
};

struct WalletRow {
    std::string asset;
    std::string total;
    std::string free;
    std::string locked;
    std::string extra;                     // cost basis of a held asset
};

struct Wallet {
    std::vector<WalletRow> rows;           // home asset first
    std::vector<Line> notes;
};

struct Activity {
    std::int64_t elapsed_ns = 0;
    std::string clock;                     // "mm:ss" or "h:mm:ss" of session time
    Line line;
};

// Watches a live session (it is a SessionObserver; a renderer forwards the callbacks)
// and builds the panels on request. attach() the session once it exists.
class LiveView final : public engine::SessionObserver {
public:
    LiveView(const scenario::PaperScenario& scenario, std::size_t activity_limit);
    void attach(const engine::Session& session) { session_ = &session; }
    // A feed note (FeedCore): connected, loading a snapshot, reconnecting.
    void note(std::string_view text);

    void on_market(const MarketEvent& event, bool available, std::optional<Level> bid, std::optional<Level> ask) override;
    void on_report(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal,
                   bool first) override;
    void on_risk(const EventTime& time, std::size_t cancelled) override;
    void on_strategy_risk(const EventTime& time, std::string_view strategy_id, std::size_t cancelled) override;
    void on_signal(const EventTime& time, const strategy::Place& place) override;
    void on_cancel(const EventTime& time, std::int64_t order_id, bool requested) override;
    void on_notice(const EventTime& time, std::string_view text) override;
    void on_control(const EventTime& time, const ControlCommand& command) override;

    bool ready() const { return session_ != nullptr; }
    bool available() const { return available_; }  // every book trusted
    bool stopped() const { return stopped_; }      // the shutdown reset arrived
    std::int64_t now_ns() const { return now_ns_; }
    Result result() const;
    Bot bot() const;
    // `levels` per side for every instrument.
    std::vector<Market> markets(std::size_t levels) const;
    Wallet wallet() const;
    const std::deque<Activity>& activity() const { return activity_; }

    // Shared text helpers, so renderers write times and amounts the same way.
    static std::string clock_text(std::int64_t ns);
    static std::string grouped(std::string text);

private:
    const InstrumentSpec& spec() const { return scenario_.config.instrument; }
    bool multi_instrument() const { return scenario_.config.instrument_count() > 1; }
    bool all_books_available() const;
    std::string price(std::int64_t atoms) const;
    std::string price_for(std::int64_t atoms, const InstrumentSpec& spec) const;
    std::string base_qty(std::int64_t atoms) const;
    std::string qty_for(std::int64_t atoms, const InstrumentSpec& spec, std::int64_t step_atoms) const;
    std::string quote_amt(std::int64_t atoms) const;
    Signed signed_quote_amt(std::int64_t atoms) const;
    std::string active_tag() const;
    void remember(Tone tone, std::string text);
    void single_bot(Bot& bot) const;

    const scenario::PaperScenario& scenario_;
    const engine::Session* session_ = nullptr;
    std::size_t activity_limit_;
    std::deque<Activity> activity_;
    std::int64_t now_ns_ = 0, round_trips_ = 0, fees_ = 0;
    bool available_ = false, connected_ = false, stopped_ = false, manual_pause_ = false;
};

} // namespace tickforge::live_view
