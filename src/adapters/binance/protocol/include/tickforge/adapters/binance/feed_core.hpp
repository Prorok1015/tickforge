#pragma once
#include <tickforge/core/book_tracker.hpp>
#include <tickforge/core/events.hpp>
#include <tickforge/core/instrument.hpp>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::adapters::binance {

// Public market data only: no keys, no account, no orders.
inline constexpr std::string_view rest_host = "data-api.binance.vision";
inline constexpr std::string_view stream_host = "data-stream.binance.vision";

// When a driver received a message: wall clock (labels only) and a monotonic clock
// since the feed started (the session's time).
struct ReceiveTime {
    std::int64_t unix_ns = 0;
    std::int64_t elapsed_ns = 0;
};

// A REST depth snapshot the driver must fetch next.
struct SnapshotRequest {
    InstrumentId instrument = 0;
    std::string target;
};

// The logic of a public Binance depth-and-trades feed without any transport: it turns
// received texts into numbered market events, keeps one BookTracker per instrument,
// decides which snapshot to fetch, when the feed is stale, how long to wait before a
// reconnect, and when a recovery has failed. A driver owns the network, timers, and
// storage, feeds every input here with the time it was received, and does what the
// returned values ask. The native driver (live_feed.cpp) and the browser driver run
// this same code, so both produce the same events from the same messages.
//
// Errors that end the feed (invalid data, exhausted retry budgets) are thrown.
class FeedCore {
public:
    struct Output {
        // After exchangeInfo was validated and before any market event.
        std::function<void(const std::vector<InstrumentSpec>&)> instruments;
        // Every event, numbered, before its book applies it: a driver records it here
        // first, so a storage failure stops the feed before the event takes effect.
        std::function<void(const MarketEvent&)> event;
        // After the instrument's book applied the event (optional, e.g. a book display).
        std::function<void(const MarketEvent&, BookResult, const OrderBook&)> applied;
        std::function<void(std::string_view)> note;
    };

    // 1..64 distinct Spot symbols, in InstrumentId order; normalized to upper case.
    FeedCore(const std::vector<std::string>& symbols, Output output);

    const std::vector<std::string>& symbols() const { return symbols_; }
    std::string metadata_target() const;                 // REST exchangeInfo for every symbol
    const std::string& stream_target() const { return stream_target_; } // combined WebSocket stream
    bool has_metadata() const { return !instruments_.empty(); }
    const std::vector<InstrumentSpec>& instruments() const { return instruments_; }

    // The exchangeInfo body (HTTP 200).
    void metadata(std::string_view body);
    // A new WebSocket connection is being opened: every book starts over.
    void connecting(ReceiveTime now);
    enum class Delivery { accepted, server_shutdown };
    // One WebSocket text message. On server_shutdown the driver reconnects.
    Delivery message(std::string_view text, ReceiveTime received);
    // The next snapshot to fetch, if none is in flight; at most one at a time.
    std::optional<SnapshotRequest> next_snapshot();
    // The body (HTTP 200) for the request next_snapshot() returned.
    void snapshot(InstrumentId instrument, std::string_view body, ReceiveTime received);
    // Polled by the driver about once a second: no depth for too long on some instrument.
    bool stale(std::int64_t now_elapsed_ns) const;
    // The connection (or a REST request) failed or was closed for `reason`; the driver
    // has already dropped its network objects. Returns seconds to wait before
    // reconnecting, or throws when the retry budget of this recovery is exhausted.
    unsigned disconnected(std::string_view reason, ReceiveTime now);
    // The run ends normally: every book is reset with "shutdown".
    void finish(ReceiveTime now);
    // Continues a run whose page went away, rebuilt from its recording: events go on
    // numbering after `last_ordinal`, and `had_market` says whether a book was ever
    // trusted before (so a run continued only to end it is not an error).
    void continue_from(std::int64_t last_ordinal, bool had_market);
    // The page is back: every book is reset with "page_reload" (the market went on
    // unseen), before the feed connects again.
    void page_reloaded(ReceiveTime now);

    std::int64_t events() const { return ordinal_; }
    std::int64_t trades() const { return trades_; }
    unsigned reconnects() const { return reconnects_; }
    const OrderBook& book(InstrumentId instrument) const { return trackers_.at(instrument).view(); }

private:
    template<class Data> BookResult emit(InstrumentId instrument, Data data, std::int64_t exchange_ns, ReceiveTime received);
    void reset_all(const char* reason, ReceiveTime now);

    std::vector<std::string> symbols_;
    std::string stream_target_;
    Output output_;
    std::vector<InstrumentSpec> instruments_;
    std::vector<BookTracker> trackers_;
    std::vector<bool> ever_synced_;
    std::vector<bool> snapshot_queued_;
    std::deque<InstrumentId> snapshot_queue_;
    std::vector<std::int64_t> last_depth_ns_;
    bool snapshot_in_flight_ = false;
    std::int64_t ordinal_ = 0, trades_ = 0;
    // reconnects_ counts the whole run; retries_ and snapshot_requests_ count the current
    // recovery and reset once every book is synchronized again.
    unsigned reconnects_ = 0, retries_ = 0, snapshot_requests_ = 0;
    bool recovering_ = true, ever_ready_ = false;
};

} // namespace tickforge::adapters::binance
