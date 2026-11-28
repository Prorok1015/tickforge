#pragma once

#include "paper_export.hpp"
#include <map>

namespace tickforge::app {

class PaperTui {
public:
    static bool supported();
    void record(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal);
    void show(const engine::Session& session, const PaperScenario& scenario, const PaperTotals& totals,
              std::string_view recording, std::string_view config) const;

private:
    struct OrderEntry {
        Order order;
        OrderStatus status;
        std::int64_t filled;
        std::int64_t event;
        std::string signal;
        std::string reason;
        std::vector<Fill> fills;
    };
    std::vector<OrderEntry> orders_;
    std::map<std::int64_t, std::size_t> index_;
};

} // namespace tickforge::app
