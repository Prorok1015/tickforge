#pragma once
#include <tickforge/console/screen.hpp>
#include "paper_journal.hpp"
#include <tickforge/engine/session.hpp>
#include <tickforge/live_view/live_view.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::app {
// The full-screen terminal view of a live run: it draws the shared LiveView panels
// (result, bot, market, wallet, activity) with ANSI styling and forwards every callback
// to the journal. The browser draws the same LiveView with HTML.
class LiveDashboard final : public engine::SessionObserver {
public:
    LiveDashboard(const PaperScenario& scenario, PaperJournal& journal, Screen& screen, std::int64_t duration_ns);
    LiveDashboard(const LiveDashboard&) = delete;
    LiveDashboard& operator=(const LiveDashboard&) = delete;
    void attach(const engine::Session& session)
    {
        session_ = &session;
        view_.attach(session);
    }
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
    void render();
    std::vector<std::string> result_panel() const;
    std::vector<std::string> bot_panel() const;
    std::vector<std::string> market_panel() const;
    std::vector<std::string> money_panel() const;
    const PaperScenario& scenario_;
    PaperJournal& journal_;
    live_view::LiveView view_;
    const engine::Session* session_ = nullptr;
    std::int64_t duration_ns_;
    std::int64_t last_draw_ns_ = -1;
    Screen& screen_;
};
} // namespace tickforge::app
