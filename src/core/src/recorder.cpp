#include <tickforge/core/recorder.hpp>
#include <cerrno>
#include <cstring>
#include <format>
#include <limits>
#include <stdexcept>

namespace tickforge {

SessionRecorder::SessionRecorder(const std::string& path)
    : SessionRecorder(path, {btcusdt_legacy_spec()})
{
}

SessionRecorder::SessionRecorder(const std::string& path, std::vector<InstrumentSpec> instruments)
    : instruments_(std::move(instruments))
{
    if (instruments_.empty() || instruments_.size() > 65535)
        throw std::invalid_argument("recording requires 1..65535 instruments");
    for (const auto& spec : instruments_) validate_instrument(spec);

    file_ = std::fopen(path.c_str(), "wx");
    if (!file_) throw std::runtime_error(std::format("cannot create new recording '{}': {}", path, std::strerror(errno)));
    sink_ = [this](std::string_view text) {
        if (std::fwrite(text.data(), 1, text.size(), file_) != text.size() || std::fflush(file_) != 0)
            throw std::runtime_error("recording write/flush failed");
    };
    try {
        start();
    } catch (...) {
        std::fclose(file_);
        file_ = nullptr;
        throw;
    }
}

SessionRecorder::SessionRecorder(std::vector<InstrumentSpec> instruments, Sink sink)
    : sink_(std::move(sink)), instruments_(std::move(instruments))
{
    if (instruments_.empty() || instruments_.size() > 65535)
        throw std::invalid_argument("recording requires 1..65535 instruments");
    for (const auto& spec : instruments_) validate_instrument(spec);
    if (!sink_) throw std::invalid_argument("recording requires a sink");
    start();
}

SessionRecorder::SessionRecorder(std::vector<InstrumentSpec> instruments, Sink sink, const EventTime& last, int version)
    : sink_(std::move(sink)), instruments_(std::move(instruments)), ordinal_(last.ordinal),
      elapsed_(last.receive_elapsed_ns), version_(version)
{
    if (version != 5 && version != 6) throw std::invalid_argument("only v5 and v6 recordings can be continued");
    if (instruments_.empty() || instruments_.size() > 65535)
        throw std::invalid_argument("recording requires 1..65535 instruments");
    if (!sink_) throw std::invalid_argument("recording requires a sink");
    if (last.ordinal < 0 || last.receive_elapsed_ns < 0) throw std::invalid_argument("invalid point to continue from");
}

void SessionRecorder::start()
{
    {
        std::string header = std::format("tickforge,6,instruments={}\n", instruments_.size());
        for (std::size_t i = 0; i < instruments_.size(); ++i) {
            const auto& s = instruments_[i];
            header += std::format(
                "instrument,{},{},{},base={},quote={},price_decimals={},quantity_decimals={},quote_decimals={},"
                "price_tick={},quantity_step={},min_qty={},max_qty={},market_step={},max_market_qty={},"
                "min_notional={},market_min_notional={}\n",
                i, s.venue, s.symbol, s.base_asset, s.quote_asset, s.price_decimals, s.quantity_decimals,
                s.quote_decimals, s.price_tick_atoms, s.quantity_step_atoms, s.min_quantity_atoms,
                s.max_quantity_atoms, s.market_step_atoms, s.max_market_quantity_atoms,
                s.min_notional_quote_atoms, s.market_min_notional ? 1 : 0);
        }
        write(header);
    }
}

SessionRecorder::~SessionRecorder() { if (file_) std::fclose(file_); }

void SessionRecorder::write(const std::string& text) { sink_(text); }

void SessionRecorder::append(const MarketEvent& event)
{
    const auto& t = event.time;
    if (finished_ || event.instrument >= instruments_.size() || ordinal_ == std::numeric_limits<std::int64_t>::max() ||
        t.ordinal != ordinal_ + 1 || t.receive_elapsed_ns < elapsed_ ||
        t.exchange_ns < 0 || t.receive_unix_ns < 0)
        throw std::runtime_error("invalid recording event order/timestamps/instrument");
    std::string row;
    const auto prefix = std::format(",{},{},{},{},{}", event.instrument, t.ordinal, t.exchange_ns,
                                    t.receive_unix_ns, t.receive_elapsed_ns);
    if (const auto* trade = std::get_if<Trade>(&event.data)) {
        // v4+ trades carry the venue ID (for gap detection) and the aggressor side.
        if (trade->price_atoms <= 0 || trade->quantity_atoms <= 0 || trade->trade_id <= 0 ||
            trade->aggressor == Aggressor::unknown) throw std::runtime_error("invalid trade");
        row = std::format("trade{},{},{},{},{}", prefix, trade->price_atoms, trade->quantity_atoms, trade->trade_id,
            trade->aggressor == Aggressor::buy ? "buy" : "sell");
    } else if (const auto* reset = std::get_if<BookReset>(&event.data)) {
        if (reset->reason.empty() || reset->reason.find_first_not_of("abcdefghijklmnopqrstuvwxyz_") != std::string::npos)
            throw std::runtime_error("invalid reset reason");
        row = std::format("reset{},{}", prefix, reset->reason);
    } else {
        const std::vector<Level>* bids;
        const std::vector<Level>* asks;
        if (const auto* snapshot = std::get_if<BookSnapshot>(&event.data)) {
            if (snapshot->last_update_id < 0) throw std::runtime_error("invalid snapshot ID");
            row = std::format("{}{},{},{},{}", snapshot->requires_bridge ? "snapshot_pending" : "snapshot",
                prefix, snapshot->last_update_id, snapshot->bids.size(), snapshot->asks.size());
            bids = &snapshot->bids;
            asks = &snapshot->asks;
        } else {
            const auto& update = std::get<BookUpdate>(event.data);
            if (update.first_update_id < 0 || update.last_update_id < update.first_update_id)
                throw std::runtime_error("invalid depth ID range");
            row = std::format("depth{},{},{},{},{}", prefix, update.first_update_id, update.last_update_id,
                update.bids.size(), update.asks.size());
            bids = &update.bids;
            asks = &update.asks;
        }
        for (const auto* side : {bids, asks})
            for (const auto& level : *side) {
                if (level.price_atoms <= 0 || level.quantity_atoms < 0)
                    throw std::runtime_error("invalid recorded level");
                row += std::format(",{},{}", level.price_atoms, level.quantity_atoms);
            }
    }
    write(row + '\n');
    ordinal_ = t.ordinal;
    elapsed_ = t.receive_elapsed_ns;
}

void SessionRecorder::append(const ControlEvent& control)
{
    if (finished_ || version_ < 6) throw std::runtime_error("this recording's format has no control commands");
    if (control.after_ordinal != ordinal_ || control.receive_elapsed_ns < elapsed_ || control.receive_unix_ns < 0)
        throw std::runtime_error("invalid control command order/timestamps");
    std::string row = std::format("control,{},{},{},{}", control.after_ordinal, control.receive_unix_ns,
                                  control.receive_elapsed_ns, control_name(control.command.action));
    if (control.command.action == ControlAction::cancel) row += std::format(",{}", control.command.order_id);
    if (control.command.action == ControlAction::close) row += std::format(",{}", control.command.instrument);
    write(row + '\n');
    elapsed_ = control.receive_elapsed_ns;
}

void SessionRecorder::finish()
{
    if (finished_) throw std::runtime_error("recording already finished");
    write(std::format("end,{}\n", ordinal_));
    finished_ = true;
}
} // namespace tickforge
