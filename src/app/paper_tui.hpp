#pragma once

#include "paper_export.hpp"
#include <map>
#include <tickforge/console/screen.hpp>

namespace tickforge::app {

class PaperTui {
public:
    void record(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal);
    void show(Screen& screen, const engine::Session& session, const PaperScenario& scenario, const PaperTotals& totals,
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
