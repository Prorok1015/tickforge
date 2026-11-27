#pragma once
#include <tickforge/core/events.hpp>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace tickforge::adapters::binance {

struct FeedOptions {
    unsigned seconds = 0;                   // wall-clock duration including connection
    std::optional<std::string> record_path; // a new session file, completed with a footer
    bool show_book = false;                 // print the book once per second (capture view)
    std::string symbol = "BTCUSDT";         // Binance Spot symbol, e.g. "BTCUSDT", "SOLUSDT"
};

struct FeedSummary {
    std::int64_t events = 0;
    std::int64_t trades = 0;
    unsigned reconnects = 0;
    InstrumentSpec instrument = btcusdt_legacy_spec();
};

// Public Binance Spot depth and trades as normalized market events. No authentication or
// order-submission code exists. `on_instrument` (if set) runs once after exchangeInfo is
// validated and before any event is emitted. Every event is recorded first (when
// recording), then handed to `on_event`, so a recording holds exactly what the handler saw.
FeedSummary run_feed(const FeedOptions& options, const std::function<void(const MarketEvent&)>& on_event,
                     const std::function<void(std::string_view)>& on_note,
                     const std::function<void(const InstrumentSpec&)>& on_instrument = {});

} // namespace tickforge::adapters::binance
