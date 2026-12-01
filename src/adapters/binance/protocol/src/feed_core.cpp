#include <tickforge/adapters/binance/feed_core.hpp>
#include <tickforge/adapters/binance/binance_protocol.hpp>
#include <tickforge/core/units.hpp>

#include <algorithm>
#include <format>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>

namespace tickforge::adapters::binance {
namespace {
constexpr std::int64_t stale_after_ns = 5'000'000'000; // no depth for this long on one instrument
constexpr unsigned max_retries = 5;                     // reconnects within one recovery

std::vector<std::string> checked_symbols(const std::vector<std::string>& raw)
{
    if (raw.empty() || raw.size() > 64) throw std::runtime_error("feed requires 1..64 symbols");
    std::vector<std::string> out;
    out.reserve(raw.size());
    for (const auto& symbol : raw) {
        auto normalized = normalize_symbol(symbol);
        if (std::find(out.begin(), out.end(), normalized) != out.end())
            throw std::runtime_error(std::format("duplicate Binance symbol '{}'", normalized));
        out.push_back(std::move(normalized));
    }
    return out;
}
} // namespace

FeedCore::FeedCore(const std::vector<std::string>& symbols, Output output)
    : symbols_(checked_symbols(symbols)), stream_target_(combined_stream_target(symbols_)),
      output_(std::move(output)), trackers_(symbols_.size()), ever_synced_(symbols_.size(), false),
      snapshot_queued_(symbols_.size(), false), last_depth_ns_(symbols_.size(), 0)
{
}

std::string FeedCore::metadata_target() const { return exchange_info_target(symbols_); }

void FeedCore::metadata(std::string_view body)
{
    instruments_ = parse_instruments(body, symbols_);
    if (output_.instruments) output_.instruments(instruments_);
    if (!output_.note) return;
    for (const auto& spec : instruments_)
        output_.note(std::format("Metadata  | {} | tick={} {} | step={} {} | min notional={} {}\n", spec.symbol,
            format_atoms(spec.price_tick_atoms, spec.price_decimals), spec.quote_asset,
            format_atoms(spec.quantity_step_atoms, spec.quantity_decimals), spec.base_asset,
            format_atoms(spec.min_notional_quote_atoms, spec.quote_decimals), spec.quote_asset));
}

template<class Data>
BookResult FeedCore::emit(InstrumentId instrument, Data data, std::int64_t exchange_ns, ReceiveTime received)
{
    if (ordinal_ == std::numeric_limits<std::int64_t>::max()) throw std::runtime_error("event ordinal overflow");
    const MarketEvent event{{++ordinal_, exchange_ns, received.unix_ns, received.elapsed_ns}, std::move(data), instrument};
    if (output_.event) output_.event(event);
    auto& tracker = trackers_.at(instrument);
    const auto result = std::visit([&](const auto& value) -> BookResult {
        if constexpr (std::is_same_v<std::decay_t<decltype(value)>, Trade>) return BookResult::stale;
        else return tracker.apply(value);
    }, event.data);
    if (tracker.view().synchronized()) {
        ever_synced_[instrument] = true;
        if (!ever_ready_ && std::all_of(ever_synced_.begin(), ever_synced_.end(), [](bool ok) { return ok; }))
            ever_ready_ = true;
        // Every book is trusted again: the outage is over, so its retry budgets refill.
        // The budgets bound one recovery, not a whole day of ordinary reconnects.
        if (recovering_ && std::all_of(trackers_.begin(), trackers_.end(),
                                       [](const auto& t) { return t.view().synchronized(); })) {
            recovering_ = false;
            retries_ = 0;
            snapshot_requests_ = 0;
        }
    }
    if (output_.applied) output_.applied(event, result, tracker.view());
    return result;
}

void FeedCore::reset_all(const char* reason, ReceiveTime now)
{
    for (std::size_t i = 0; i < symbols_.size(); ++i)
        emit(static_cast<InstrumentId>(i), BookReset{reason}, 0, now);
}

void FeedCore::connecting(ReceiveTime now)
{
    if (!has_metadata()) throw std::logic_error("feed connects before its metadata");
    reset_all("connecting", now);
    std::fill(last_depth_ns_.begin(), last_depth_ns_.end(), now.elapsed_ns);
}

FeedCore::Delivery FeedCore::message(std::string_view text, ReceiveTime received)
{
    if (is_server_shutdown(text)) return Delivery::server_shutdown;
    auto parsed = parse_stream_message(text, instruments_);
    const auto id = parsed.instrument;
    if (auto* trade = std::get_if<Trade>(&parsed.data)) {
        // Trades never refresh depth staleness: a quiet market is not a broken feed,
        // and a live trade stream does not prove that depth updates still arrive.
        ++trades_;
        emit(id, std::move(*trade), parsed.exchange_ns, received);
        return Delivery::accepted;
    }
    last_depth_ns_.at(id) = received.elapsed_ns;
    emit(id, std::get<BookUpdate>(std::move(parsed.data)), parsed.exchange_ns, received);
    if (trackers_.at(id).needs_snapshot() && !snapshot_queued_.at(id)) {
        snapshot_queued_.at(id) = true;
        snapshot_queue_.push_back(id);
    }
    return Delivery::accepted;
}

std::optional<SnapshotRequest> FeedCore::next_snapshot()
{
    if (snapshot_in_flight_ || snapshot_queue_.empty()) return std::nullopt;
    const auto id = snapshot_queue_.front();
    snapshot_queue_.pop_front();
    const auto max_snapshots = static_cast<unsigned>(12 * symbols_.size());
    if (++snapshot_requests_ > max_snapshots) throw std::runtime_error("snapshot retry budget exhausted");
    const unsigned depth_limit = symbols_.size() == 1 ? 5000U : 1000U;
    if (output_.note) {
        if (symbols_.size() == 1)
            output_.note("Snapshot  | requesting up to 5000 levels per side; stream continues buffering\n");
        else
            output_.note(std::format("Snapshot  | [{}] requesting up to {} levels per side; stream continues buffering\n",
                                     symbols_[id], depth_limit));
    }
    snapshot_in_flight_ = true;
    return SnapshotRequest{id, std::format("/api/v3/depth?symbol={}&limit={}", symbols_[id], depth_limit)};
}

void FeedCore::snapshot(InstrumentId instrument, std::string_view body, ReceiveTime received)
{
    snapshot_in_flight_ = false;
    snapshot_queued_.at(instrument) = false;
    if (emit(instrument, parse_snapshot(body, instruments_.at(instrument)), 0, received) == BookResult::invalid)
        throw std::runtime_error("invalid REST snapshot/book");
    // A gap during bootstrap waits for the next depth message on that symbol before retrying.
}

bool FeedCore::stale(std::int64_t now_elapsed_ns) const
{
    return std::any_of(last_depth_ns_.begin(), last_depth_ns_.end(),
                       [&](std::int64_t t) { return now_elapsed_ns - t > stale_after_ns; });
}

unsigned FeedCore::disconnected(std::string_view reason, ReceiveTime now)
{
    snapshot_queue_.clear();
    std::fill(snapshot_queued_.begin(), snapshot_queued_.end(), false);
    snapshot_in_flight_ = false;
    if (has_metadata()) reset_all(reason == "stale_depth" ? "stale_depth" : "disconnect", now);
    ++reconnects_;
    recovering_ = true;
    if (++retries_ > max_retries) throw std::runtime_error("reconnect retry budget exhausted");
    const auto delay = std::min(1U << (retries_ - 1), 8U);
    if (output_.note)
        output_.note(std::format("Reconnect | {} | retry {}/{} in {} seconds\n", reason, retries_, max_retries, delay));
    return delay;
}

void FeedCore::continue_from(std::int64_t last_ordinal, bool had_market)
{
    if (last_ordinal < 0 || ordinal_ != 0) throw std::logic_error("a feed continues only before its first event");
    ordinal_ = last_ordinal;
    ever_ready_ = had_market;
}

void FeedCore::page_reloaded(ReceiveTime now) { reset_all("page_reload", now); }

void FeedCore::finish(ReceiveTime now)
{
    if (!ever_ready_) throw std::runtime_error("stream ended before any synchronized book was established");
    reset_all("shutdown", now);
}

} // namespace tickforge::adapters::binance
