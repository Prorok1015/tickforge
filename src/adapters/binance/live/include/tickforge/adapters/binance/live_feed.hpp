#pragma once
#include <tickforge/core/events.hpp>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::adapters::binance {

struct FeedOptions {
    unsigned seconds = 0;                   // wall-clock duration including connection
    std::optional<std::string> record_path; // a new session file, completed with a footer
    bool show_book = false;                 // print the book once per second (capture view)
    std::string symbol = "BTCUSDT";         // single-symbol default when `symbols` is empty
    std::vector<std::string> symbols = {};  // one or more Spot symbols in InstrumentId order
};

struct FeedSummary {
    std::int64_t events = 0;
    std::int64_t trades = 0;
    unsigned reconnects = 0;
    InstrumentSpec instrument = btcusdt_legacy_spec();
    std::vector<InstrumentSpec> instruments = {};
};

// Public Binance Spot depth and trades across one or more symbols on a single combined
// WebSocket stream. `on_instruments` (if set) runs once after exchangeInfo is validated
// and before any market event is emitted.
FeedSummary run_multi_feed(const FeedOptions& options, const std::function<void(const MarketEvent&)>& on_event,
                           const std::function<void(std::string_view)>& on_note,
                           const std::function<void(const std::vector<InstrumentSpec>&)>& on_instruments = {});

FeedSummary run_feed(const FeedOptions& options, const std::function<void(const MarketEvent&)>& on_event,
                     const std::function<void(std::string_view)>& on_note,
                     const std::function<void(const InstrumentSpec&)>& on_instrument = {});

} // namespace tickforge::adapters::binance
