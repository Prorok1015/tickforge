#pragma once
#include <tickforge/engine/session.hpp>
#include <initializer_list>
#include <vector>

namespace tickforge::engine {
// Forwards every session callback to several observers, in the given order, so one
// run can feed a console journal and a report at the same time.
class ObserverFanout final : public SessionObserver {
public:
    ObserverFanout(std::initializer_list<SessionObserver*> observers) : observers_(observers) {}
    void on_market(const MarketEvent& event, bool available, std::optional<Level> bid, std::optional<Level> ask) override
    {
        for (auto* observer : observers_) observer->on_market(event, available, bid, ask);
    }
    void on_report(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal,
                   bool first) override
    {
        for (auto* observer : observers_) observer->on_report(report, submitted, signal, first);
    }
    void on_request(const EventTime& time, const Order& order) override
    {
        for (auto* observer : observers_) observer->on_request(time, order);
    }
    void on_accepted(const EventTime& time, const Order& order) override
    {
        for (auto* observer : observers_) observer->on_accepted(time, order);
    }
    void on_risk(const EventTime& time, std::size_t cancelled) override
    {
        for (auto* observer : observers_) observer->on_risk(time, cancelled);
    }
    void on_strategy_risk(const EventTime& time, std::string_view strategy_id, std::size_t cancelled) override
    {
        for (auto* observer : observers_) observer->on_strategy_risk(time, strategy_id, cancelled);
    }
    void on_signal(const EventTime& time, const strategy::Place& place) override
    {
        for (auto* observer : observers_) observer->on_signal(time, place);
    }
    void on_cancel(const EventTime& time, std::int64_t order_id, bool requested) override
    {
        for (auto* observer : observers_) observer->on_cancel(time, order_id, requested);
    }
    void on_notice(const EventTime& time, std::string_view text) override
    {
        for (auto* observer : observers_) observer->on_notice(time, text);
    }
    void on_control(const EventTime& time, const ControlCommand& command) override
    {
        for (auto* observer : observers_) observer->on_control(time, command);
    }
private:
    std::vector<SessionObserver*> observers_;
};
} // namespace tickforge::engine
