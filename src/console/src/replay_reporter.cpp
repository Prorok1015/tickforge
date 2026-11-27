#include <tickforge/console/replay_reporter.hpp>
#include <tickforge/console/console.hpp>
#include <algorithm>
#include <format>
#include <stdexcept>

namespace tickforge {
namespace {
std::string venue_label(std::string_view venue)
{
    return venue == "BINANCE_SPOT" ? "Binance Spot" : std::string(venue);
}
} // namespace

ReplayReporter::ReplayReporter(std::string_view source, SessionMetadata metadata)
    : instruments_(metadata.instruments.empty() ? std::vector<InstrumentSpec>{btcusdt_legacy_spec()}
                                                : std::move(metadata.instruments)),
      trackers_(instruments_.size()),
      last_trade_ids_(instruments_.size(), 0)
{
    if (instruments_.size() == 1) {
        const auto& spec = instruments_.front();
        write_console(std::format(
            "tickforge | Offline market replay\n"
            "Source    | {}\n"
            "Market    | {} / {}\n"
            "Mode      | SIMULATION ONLY | no network or orders\n"
            "Units     | price: {} | quantity: {}\n"
            "Time      | exchange/received: Unix ns | replay: monotonic session offset\n"
            "Book      | known recorded levels only; trade prices do not update the book\n\n",
            source, venue_label(spec.venue), spec.symbol, spec.quote_asset, spec.base_asset));
        return;
    }
    std::string symbols;
    for (const auto& spec : instruments_) symbols += (symbols.empty() ? "" : ", ") + spec.symbol;
    write_console(std::format(
        "tickforge | Offline market replay\n"
        "Source    | {}\n"
        "Market    | {} / {} ({} instruments)\n"
        "Mode      | SIMULATION ONLY | no network or orders\n"
        "Units     | per-instrument scales from v5 header\n"
        "Time      | exchange/received: Unix ns | replay: monotonic session offset\n"
        "Book      | known recorded levels only; trade prices do not update the book\n\n",
        source, venue_label(instruments_.front().venue), symbols, instruments_.size()));
}

void ReplayReporter::on_event(const MarketEvent& event)
{
    if (event.instrument >= instruments_.size()) throw std::runtime_error("event instrument ID out of range");
    ++events_;
    const auto& spec = instruments_[event.instrument];
    auto& tracker = trackers_[event.instrument];
    const auto& time = event.time;
    const auto exchange_time = time.exchange_ns == 0 && !std::holds_alternative<Trade>(event.data)
        ? std::string("unavailable (snapshot/local event)") : std::format("{} ns", time.exchange_ns);
    const auto sym_tag = instruments_.size() > 1 ? std::format(" | [{}]", spec.symbol) : std::string();
    write_console(std::format(
        "Event #{:<4} | replay +{} ns{}\n"
        "  TIME   | exchange={} | received={} ns\n",
        time.ordinal, time.receive_elapsed_ns, sym_tag, exchange_time, time.receive_unix_ns));
    std::visit([&](const auto& data) {
        using T = std::decay_t<decltype(data)>;
        if constexpr (std::is_same_v<T, Trade>) describe(data, tracker, spec, last_trade_ids_[event.instrument]);
        else describe(data, tracker);
    }, event.data);
    write_console(book_text(tracker.view(), spec));
    write_console("\n");
}

void ReplayReporter::describe(const Trade& trade, BookTracker&, const InstrumentSpec& spec, std::int64_t& last_trade_id)
{
    ++trades_;
    if (trade.trade_id == 0) {
        write_console(std::format("  TRADE  | price={} {} | quantity={} {}\n",
            price_text(trade.price_atoms, spec), spec.quote_asset,
            quantity_text(trade.quantity_atoms, spec), spec.base_asset));
        return;
    }
    write_console(std::format("  TRADE  | id={} | {} aggressor | price={} {} | quantity={} {}\n", trade.trade_id,
        trade.aggressor == Aggressor::buy ? "BUY" : "SELL",
        price_text(trade.price_atoms, spec), spec.quote_asset,
        quantity_text(trade.quantity_atoms, spec), spec.base_asset));
    // Venue IDs are consecutive per symbol: a jump means trades were missed.
    if (last_trade_id != 0 && trade.trade_id - 1 != last_trade_id) {
        ++trade_gaps_;
        write_console(trade.trade_id > last_trade_id
            ? std::format("  STATUS | TRADE GAP | ids {}..{} missing\n", last_trade_id + 1, trade.trade_id - 1)
            : std::format("  STATUS | TRADE ORDER | id {} after {}\n", trade.trade_id, last_trade_id));
    }
    last_trade_id = trade.trade_id;
}

void ReplayReporter::describe(const BookSnapshot& snapshot, BookTracker& tracker)
{
    ++snapshots_;
    write_console(std::format("  INPUT  | snapshot last_id={} | {} bid / {} ask levels\n",
        snapshot.last_update_id, snapshot.bids.size(), snapshot.asks.size()));
    status(tracker.apply(snapshot));
}

void ReplayReporter::describe(const BookUpdate& update, BookTracker& tracker)
{
    ++updates_;
    const auto previous_id = tracker.view().last_update_id();
    write_console(std::format(
        "  INPUT  | depth IDs=[{}, {}] | {} bid / {} ask changes | previous book ID={}\n",
        update.first_update_id, update.last_update_id, update.bids.size(), update.asks.size(),
        previous_id ? std::format("{}", *previous_id) : "unavailable"));
    status(tracker.apply(update));
}

void ReplayReporter::describe(const BookReset& reset, BookTracker& tracker)
{
    ++resets_;
    write_console(std::format("  INPUT  | local reset: {}\n", reset.reason));
    status(tracker.apply(reset));
}

void ReplayReporter::status(BookResult result)
{
    if (result == BookResult::gap || result == BookResult::invalid || result == BookResult::awaiting_snapshot)
        ++warnings_;
    write_console(std::format("  STATUS | {}\n", result_text(result)));
}

void ReplayReporter::summary() const
{
    const bool all_sync = std::all_of(trackers_.begin(), trackers_.end(),
                                      [](const BookTracker& t) { return t.view().synchronized(); });
    write_console(std::format(
        "Replay complete | {} events: {} trades, {} snapshots, {} depth updates\n"
        "Lifecycle       | {} local resets\n"
        "Trade feed      | {} ID gaps or reorders\n"
        "Integrity       | {} warnings | final book: {}\n",
        events_, trades_, snapshots_, updates_, resets_, trade_gaps_, warnings_,
        all_sync ? "synchronized (known levels only)" : "unavailable"));
}
} // namespace tickforge
