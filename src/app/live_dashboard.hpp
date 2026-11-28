#pragma once
#include <tickforge/console/screen.hpp>
#include "paper_journal.hpp"
#include <tickforge/engine/session.hpp>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::app {
class LiveDashboard final : public engine::SessionObserver {
public:
    LiveDashboard(const PaperScenario& scenario, PaperJournal& journal, Screen& screen, std::int64_t duration_ns);
    LiveDashboard(const LiveDashboard&) = delete;
    LiveDashboard& operator=(const LiveDashboard&) = delete;
    void attach(const engine::Session& session) { session_ = &session; }
    void close();
    void note(std::string_view text);

    void on_market(const MarketEvent& event, bool available, std::optional<Level> bid, std::optional<Level> ask) override;
    void on_report(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal,
                   bool first) override;
    void on_request(const EventTime& time, const Order& order) override;
    void on_accepted(const EventTime& time, const Order& order) override;
    void on_risk(const EventTime& time, std::size_t cancelled) override;
    void on_strategy_risk(const EventTime& time, std::string_view strategy_id, std::size_t cancelled) override;
    void on_signal(const EventTime& time, const strategy::Place& place) override;
    void on_cancel(const EventTime& time, std::int64_t order_id, bool requested) override;
    void on_notice(const EventTime& time, std::string_view text) override;
private:
    const InstrumentSpec& spec() const { return scenario_.config.instrument; }
    bool multi_instrument() const { return scenario_.config.instrument_count() > 1; }
    std::string price(std::int64_t atoms) const;
    std::string price_for(std::int64_t atoms, const InstrumentSpec& s) const;
    std::string base_qty(std::int64_t atoms) const;
    std::string qty_for(std::int64_t atoms, const InstrumentSpec& s, std::int64_t step_atoms) const;
    std::string quote_amt(std::int64_t atoms) const;
    std::string signed_quote_amt(std::int64_t atoms) const;
    bool all_books_available() const;
    void remember(std::string line);
    void render();
    std::vector<std::string> result_panel() const;
    std::vector<std::string> status_panel() const;
    std::vector<std::string> strategies_panel() const;
    std::vector<std::string> market_panel() const;
    std::vector<std::string> money_panel() const;
    const PaperScenario& scenario_;
    PaperJournal& journal_;
    const engine::Session* session_ = nullptr;
    std::int64_t duration_ns_;
    std::deque<std::string> recent_;
    std::int64_t now_ns_ = 0, last_draw_ns_ = -1, round_trips_ = 0;
    Screen& screen_;
    bool available_ = false, connected_ = false, stopped_ = false;
};
} // namespace tickforge::app
