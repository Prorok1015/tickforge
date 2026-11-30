// FeedCore without a network: synthetic Binance texts in, numbered events and driver
// requests out. Every transport driver (native, browser) relies on this behaviour.
#include <tickforge/adapters/binance/feed_core.hpp>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace tickforge;
using namespace tickforge::adapters::binance;

void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class Function> void rejects(Function function, const char* message)
{
    bool failed = false;
    try { function(); } catch (const std::exception&) { failed = true; }
    check(failed, message);
}

constexpr auto exchange_info = R"({"symbols":[{"symbol":"BTCUSDT","status":"TRADING","baseAsset":"BTC","quoteAsset":"USDT","filters":[{"filterType":"PRICE_FILTER","tickSize":"0.01000000"},{"filterType":"LOT_SIZE","stepSize":"0.00001000"}]}]})";
constexpr auto depth = R"({"stream":"btcusdt@depth@100ms","data":{"e":"depthUpdate","s":"BTCUSDT","E":1000,"U":101,"u":102,"b":[["65000.00","0.00100000"]],"a":[]}})";
constexpr auto snapshot = R"({"lastUpdateId":100,"bids":[["65000.00","0.00200000"]],"asks":[["65001.00","0.00200000"]]})";
constexpr auto trade = R"({"stream":"btcusdt@trade","data":{"e":"trade","E":2000,"s":"BTCUSDT","t":7,"p":"65000.50","q":"0.00100000","T":1999,"m":false}})";
constexpr auto shutdown = R"({"stream":"btcusdt@trade","data":{"e":"serverShutdown","E":3000}})";

struct Seen {
    std::vector<MarketEvent> events;
    std::vector<std::string> notes;
    std::vector<bool> synchronized_before; // the book when `event` ran
    std::vector<BookResult> results;
    int instrument_calls = 0;
    const FeedCore* core = nullptr; // set once the core is in place
};

FeedCore make(Seen& seen, std::vector<std::string> symbols = {"btcusdt"})
{
    return FeedCore(symbols, FeedCore::Output{
        [&seen](const std::vector<InstrumentSpec>&) { ++seen.instrument_calls; },
        [&seen](const MarketEvent& event) {
            seen.events.push_back(event);
            seen.synchronized_before.push_back(seen.core && seen.core->book(event.instrument).synchronized());
        },
        [&seen](const MarketEvent&, BookResult result, const OrderBook&) { seen.results.push_back(result); },
        [&seen](std::string_view text) { seen.notes.emplace_back(text); }});
}

const char* reset_reason(const MarketEvent& event)
{
    const auto* reset = std::get_if<BookReset>(&event.data);
    return reset ? reset->reason.c_str() : "";
}

void bootstrap()
{
    Seen seen;
    auto core = make(seen);
    seen.core = &core;
    check(core.symbols() == std::vector<std::string>{"BTCUSDT"}, "symbols are normalized");
    check(core.stream_target().find("btcusdt@depth@100ms") != std::string::npos, "the stream covers depth");
    check(!core.has_metadata(), "no metadata before exchangeInfo");
    rejects([&] { core.connecting({1, 1}); }, "connecting needs metadata");

    core.metadata(exchange_info);
    check(core.has_metadata() && seen.instrument_calls == 1, "instruments are announced once");
    check(seen.notes.size() == 1 && seen.notes[0].starts_with("Metadata  | BTCUSDT | tick=0.01 USDT"), "metadata note");
    check(seen.events.empty(), "metadata emits no market event");

    core.connecting({1'000, 10});
    check(seen.events.size() == 1 && std::string(reset_reason(seen.events[0])) == "connecting", "connecting resets");
    check(!core.next_snapshot(), "no snapshot before the first depth message");

    check(core.message(depth, {1'001, 20}) == FeedCore::Delivery::accepted, "depth accepted");
    const auto& update = seen.events.back();
    check(update.time.ordinal == 2 && update.time.exchange_ns == 1'000'000'000 &&
          update.time.receive_unix_ns == 1'001 && update.time.receive_elapsed_ns == 20,
          "events carry the ordinal, exchange time, and the driver's receive times");
    check(seen.results.back() == BookResult::awaiting_snapshot || seen.results.back() == BookResult::buffering,
          "depth before a snapshot is buffered");

    const auto request = core.next_snapshot();
    check(request && request->instrument == 0 && request->target == "/api/v3/depth?symbol=BTCUSDT&limit=5000",
          "one snapshot is requested for the waiting book");
    check(!core.next_snapshot(), "only one snapshot request is in flight");
    check(seen.notes.back().starts_with("Snapshot  |"), "snapshot note");

    core.snapshot(0, snapshot, {1'002, 30});
    check(core.book(0).synchronized(), "the snapshot bridges the buffered depth");
    check(!seen.synchronized_before.back(), "events are handed out before the book applies them");
    check(!core.next_snapshot(), "a synchronized book needs no snapshot");

    check(core.message(trade, {1'003, 40}) == FeedCore::Delivery::accepted && core.trades() == 1, "trades counted");
    check(std::holds_alternative<Trade>(seen.events.back().data), "trade emitted");

    // Staleness counts from the last depth message (elapsed 20), not from trades.
    check(!core.stale(20 + 5'000'000'000), "five seconds without depth is not yet stale");
    check(core.stale(21 + 5'000'000'000), "more than five seconds without depth is stale");

    const auto before = seen.events.size();
    check(core.message(shutdown, {1'004, 50}) == FeedCore::Delivery::server_shutdown, "server shutdown reported");
    check(seen.events.size() == before, "a shutdown notice is not a market event");

    check(core.disconnected("stale_depth", {1'005, 60}) == 1, "the first retry waits one second");
    check(std::string(reset_reason(seen.events.back())) == "stale_depth" && core.reconnects() == 1,
          "a stale disconnect resets the books with its reason");
    check(seen.notes.back() == "Reconnect | stale_depth | retry 1/5 in 1 seconds\n", "reconnect note");

    core.connecting({1'006, 70});
    core.message(depth, {1'007, 80});
    check(core.next_snapshot().has_value(), "the reconnected book asks for a new snapshot");
    core.snapshot(0, snapshot, {1'008, 90});
    check(core.book(0).synchronized(), "the book recovers after a reconnect");

    core.finish({1'009, 100});
    check(std::string(reset_reason(seen.events.back())) == "shutdown", "finish resets with shutdown");
    check(core.events() == static_cast<std::int64_t>(seen.events.size()), "every event was handed out");
    for (std::size_t i = 0; i < seen.events.size(); ++i)
        check(seen.events[i].time.ordinal == static_cast<std::int64_t>(i + 1), "ordinals are consecutive");
}

void retry_budget()
{
    Seen seen;
    auto core = make(seen);
    core.metadata(exchange_info);
    const unsigned expected[] = {1, 2, 4, 8, 8};
    for (const auto delay : expected) check(core.disconnected("WebSocket: closed", {1, 1}) == delay, "backoff");
    check(std::string(reset_reason(seen.events.back())) == "disconnect", "other reasons reset as disconnect");
    rejects([&] { core.disconnected("WebSocket: closed", {1, 1}); }, "a sixth retry in one recovery fails");

    Seen early;
    auto fresh = make(early);
    check(fresh.disconnected("REST transport: timeout", {1, 1}) == 1 && early.events.empty(),
          "a failure before metadata retries without resetting books");
}

void refused_runs()
{
    Seen seen;
    auto core = make(seen);
    core.metadata(exchange_info);
    core.connecting({1, 1});
    rejects([&] { core.finish({2, 2}); }, "a run that never synchronized a book fails");
    rejects([&] { core.message("not json", {3, 3}); }, "invalid stream text fails");
    rejects([&] { core.snapshot(0, R"({"lastUpdateId":1,"bids":[["0","1"]],"asks":[]})", {4, 4}); },
            "an invalid snapshot fails");

    Seen other;
    rejects([&] { make(other, {}); }, "a feed needs a symbol");
    rejects([&] { make(other, {"BTCUSDT", "btcusdt"}); }, "symbols must be distinct");

    Seen two;
    auto multi = make(two, {"BTCUSDT", "ETHUSDT"});
    check(multi.metadata_target().find("BTCUSDT") != std::string::npos, "exchangeInfo asks for every symbol");
}
} // namespace

int main()
{
    try {
        bootstrap();
        retry_budget();
        refused_runs();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "feed_core_tests: %s\n", error.what());
        return 1;
    }
    std::puts("feed_core_tests: ok");
    return 0;
}
