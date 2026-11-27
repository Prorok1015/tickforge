#pragma once

#include <tickforge/core/book_tracker.hpp>
#include <tickforge/core/replay.hpp>
#include <string_view>
#include <vector>

namespace tickforge {

class ReplayReporter {
public:
    explicit ReplayReporter(std::string_view source, SessionMetadata metadata = {});
    void on_event(const MarketEvent& event);
    void summary() const;
private:
    void describe(const Trade& trade, BookTracker& tracker, const InstrumentSpec& spec, std::int64_t& last_trade_id);
    void describe(const BookSnapshot& snapshot, BookTracker& tracker);
    void describe(const BookUpdate& update, BookTracker& tracker);
    void describe(const BookReset& reset, BookTracker& tracker);
    void status(BookResult result);

    std::vector<InstrumentSpec> instruments_;
    std::vector<BookTracker> trackers_;
    std::vector<std::int64_t> last_trade_ids_;
    std::size_t events_ = 0, trades_ = 0, snapshots_ = 0, updates_ = 0, resets_ = 0, warnings_ = 0, trade_gaps_ = 0;
};

} // namespace tickforge
