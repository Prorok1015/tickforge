#include <tickforge/core/replay.hpp>

#include <charconv>
#include <format>
#include <fstream>
#include <istream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tickforge {
namespace {
std::vector<std::string_view> fields(std::string_view line)
{
    std::vector<std::string_view> result;
    for (;;) {
        const auto separator = line.find(',');
        result.push_back(line.substr(0, separator));
        if (separator == std::string_view::npos) return result;
        line.remove_prefix(separator + 1);
    }
}

std::int64_t integer(std::string_view value)
{
    if (value.empty() || value.find_first_not_of("0123456789") != std::string_view::npos)
        throw std::runtime_error("expected decimal digits");
    std::int64_t result{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
    if (value.empty() || error != std::errc{} || end != value.data() + value.size() || result < 0)
        throw std::runtime_error("expected nonnegative int64");
    return result;
}

bool read_line(std::istream& input, std::string& line)
{
    if (!std::getline(input, line)) return false;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return true;
}

void levels(const std::vector<std::string_view>& values, std::size_t offset,
            std::vector<Level>& bids, std::vector<Level>& asks)
{
    if (values.size() < offset + 2) throw std::runtime_error("missing level counts");
    const auto bid_count = integer(values[offset]);
    const auto ask_count = integer(values[offset + 1]);
    const auto available = (values.size() - offset - 2) / 2;
    // Bound counts before adding/multiplying untrusted input.
    if (static_cast<std::uint64_t>(bid_count) > available ||
        static_cast<std::uint64_t>(ask_count) > available ||
        static_cast<std::uint64_t>(bid_count) + static_cast<std::uint64_t>(ask_count) != available ||
        (values.size() - offset - 2) % 2 != 0)
        throw std::runtime_error("level counts do not match price/quantity pairs");
    std::size_t cursor = offset + 2;
    for (auto* side : {&bids, &asks}) {
        const auto count = side == &bids ? bid_count : ask_count;
        for (std::int64_t i = 0; i < count; ++i) {
            const auto price = integer(values[cursor++]);
            const auto quantity = integer(values[cursor++]);
            if (price == 0) throw std::runtime_error("level price must be positive");
            side->push_back({price, quantity});
        }
    }
}
std::string_view strip_prefix(std::string_view token, std::string_view key)
{
    if (!token.starts_with(key)) throw std::runtime_error(std::format("expected '{}'", key));
    token.remove_prefix(key.size());
    if (token.empty()) throw std::runtime_error(std::format("empty value for '{}'", key));
    return token;
}

InstrumentSpec parse_instrument_row(std::string_view line, std::size_t expected_id)
{
    const auto cols = fields(line);
    if (cols.size() != 17 || cols[0] != "instrument")
        throw std::runtime_error("invalid v5 instrument definition row");
    if (static_cast<std::size_t>(integer(cols[1])) != expected_id)
        throw std::runtime_error("v5 instrument IDs must be sequential from 0");
    InstrumentSpec spec;
    spec.venue = std::string(cols[2]);
    spec.symbol = std::string(cols[3]);
    spec.base_asset = std::string(strip_prefix(cols[4], "base="));
    spec.quote_asset = std::string(strip_prefix(cols[5], "quote="));
    spec.price_decimals = static_cast<int>(integer(strip_prefix(cols[6], "price_decimals=")));
    spec.quantity_decimals = static_cast<int>(integer(strip_prefix(cols[7], "quantity_decimals=")));
    spec.quote_decimals = static_cast<int>(integer(strip_prefix(cols[8], "quote_decimals=")));
    spec.price_tick_atoms = integer(strip_prefix(cols[9], "price_tick="));
    spec.quantity_step_atoms = integer(strip_prefix(cols[10], "quantity_step="));
    spec.min_quantity_atoms = integer(strip_prefix(cols[11], "min_qty="));
    spec.max_quantity_atoms = integer(strip_prefix(cols[12], "max_qty="));
    spec.market_step_atoms = integer(strip_prefix(cols[13], "market_step="));
    spec.max_market_quantity_atoms = integer(strip_prefix(cols[14], "max_market_qty="));
    spec.min_notional_quote_atoms = integer(strip_prefix(cols[15], "min_notional="));
    const auto market_min = integer(strip_prefix(cols[16], "market_min_notional="));
    if (market_min != 0 && market_min != 1)
        throw std::runtime_error("market_min_notional must be 0 or 1");
    spec.market_min_notional = market_min == 1;
    try {
        validate_instrument(spec);
    } catch (const std::invalid_argument& error) {
        throw std::runtime_error(error.what());
    }
    return spec;
}

SessionMetadata parse_header(std::istream& input, std::size_t& line_number)
{
    std::string line;
    if (!read_line(input, line)) throw std::runtime_error("missing session header");
    line_number = 1;
    if (line.starts_with("tickforge,5,") || line.starts_with("tickforge,6,")) {
        const int version = line.starts_with("tickforge,6,") ? 6 : 5;
        const auto cols = fields(line);
        if (cols.size() != 3) throw std::runtime_error("invalid v5 session header");
        const auto count = integer(strip_prefix(cols[2], "instruments="));
        if (count < 1 || count > 65535) throw std::runtime_error("invalid v5 instrument count");
        SessionMetadata meta{version, {}};
        meta.instruments.reserve(static_cast<std::size_t>(count));
        for (std::int64_t i = 0; i < count; ++i) {
            if (!read_line(input, line)) throw std::runtime_error("missing v5 instrument row");
            ++line_number;
            meta.instruments.push_back(parse_instrument_row(line, static_cast<std::size_t>(i)));
        }
        return meta;
    }

    for (const int ver : {4, 3, 2, 1}) {
        if (line == std::format("tickforge,{},BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000", ver))
            return {ver, {btcusdt_legacy_spec()}};
    }
    throw std::runtime_error("invalid or unsupported session header");
}
} // namespace

SessionMetadata read_session_metadata(std::istream& input)
{
    std::size_t line_number = 0;
    return parse_header(input, line_number);
}

SessionMetadata read_session_metadata_file(std::string_view path)
{
    std::ifstream input{std::string(path)};
    if (!input) throw std::runtime_error(std::format("cannot open session '{}'", path));
    return read_session_metadata(input);
}

namespace {
// The one parser. `unfinished` (only for continuing a recording) accepts a v5 session
// without its footer and stops before a last line cut short; it fills `rest`.
SessionMetadata parse_session(std::istream& input, const EventHandler& handler, const HeaderHandler& on_header,
                              const ControlHandler& on_control, UnfinishedSession* rest)
{
    std::size_t line_number = 0;
    auto meta = parse_header(input, line_number);
    if (on_header) on_header(meta);
    const bool version6 = meta.version >= 6;
    const bool version5 = meta.version >= 5;
    const bool version4 = meta.version >= 4;
    const bool version3 = meta.version >= 3;
    const bool version2 = meta.version >= 2;

    if (rest && !version5) throw std::runtime_error("only a v5 or v6 recording can be continued");
    std::int64_t previous_ordinal = 0;
    std::int64_t previous_elapsed = 0;
    bool ended = false;
    std::string line;
    if (rest) rest->complete_bytes = static_cast<std::uint64_t>(input.tellg());
    while (read_line(input, line)) {
        ++line_number;
        // A line without its newline was being written when the page went away.
        if (rest && input.eof()) break;
        MarketEvent event{};
        try {
            const auto values = fields(line);
            // v6: a control command right after the event the session had processed.
            if (version6 && !values.empty() && values[0] == "control") {
                if (values.size() < 5 || values.size() > 6) throw std::runtime_error("invalid control row");
                ControlEvent control{integer(values[1]), integer(values[2]), integer(values[3]), {}};
                const auto action = parse_control_action(values[4]);
                if (!action) throw std::runtime_error("unknown control action");
                control.command.action = *action;
                const bool argument = *action == ControlAction::cancel || *action == ControlAction::close;
                if (values.size() != (argument ? 6U : 5U)) throw std::runtime_error("invalid control row");
                if (*action == ControlAction::cancel) control.command.order_id = integer(values[5]);
                if (*action == ControlAction::close) {
                    const auto inst = integer(values[5]);
                    if (inst >= static_cast<std::int64_t>(meta.instruments.size()))
                        throw std::runtime_error("control instrument ID out of range");
                    control.command.instrument = static_cast<InstrumentId>(inst);
                }
                if (control.after_ordinal != previous_ordinal)
                    throw std::runtime_error("a control row must follow the event it was given after");
                if (control.receive_elapsed_ns < previous_elapsed)
                    throw std::runtime_error("monotonic receive time moved backwards");
                if (!on_control)
                    throw std::runtime_error("this recording has manual control commands, which this reader cannot apply");
                previous_elapsed = control.receive_elapsed_ns;
                on_control(control);
                if (rest) rest->complete_bytes = static_cast<std::uint64_t>(input.tellg());
                continue;
            }
            if (version3 && values.size() == 2 && values[0] == "end") {
                if (integer(values[1]) != previous_ordinal)
                    throw std::runtime_error("session footer event count mismatch");
                ended = true;
                break;
            }
            const std::size_t t = version5 ? 2U : 1U;
            if (values.size() < t + 4) throw std::runtime_error("missing event metadata");
            if (version5) {
                const auto inst = integer(values[1]);
                if (inst >= static_cast<std::int64_t>(meta.instruments.size()))
                    throw std::runtime_error("event instrument ID out of range");
                event.instrument = static_cast<InstrumentId>(inst);
            }
            event.time = {integer(values[t]), integer(values[t + 1]), integer(values[t + 2]), integer(values[t + 3])};
            if (values[0] == "trade" && values.size() == (version4 ? t + 8 : t + 6)) {
                Trade trade{integer(values[t + 4]), integer(values[t + 5])};
                if (trade.price_atoms == 0 || trade.quantity_atoms == 0)
                    throw std::runtime_error("trade price and quantity must be positive");
                if (version4) {
                    trade.trade_id = integer(values[t + 6]);
                    if (trade.trade_id == 0) throw std::runtime_error("trade ID must be positive");
                    if (values[t + 7] == "buy") trade.aggressor = Aggressor::buy;
                    else if (values[t + 7] == "sell") trade.aggressor = Aggressor::sell;
                    else throw std::runtime_error("trade aggressor must be buy or sell");
                }
                event.data = trade;
            } else if (version2 && (values[0] == "snapshot" ||
                       (version3 && values[0] == "snapshot_pending")) && values.size() >= t + 7) {
                BookSnapshot snapshot{integer(values[t + 4]), {}, {}, values[0] == "snapshot_pending"};
                levels(values, t + 5, snapshot.bids, snapshot.asks);
                event.data = std::move(snapshot);
            } else if (version2 && values[0] == "depth" && values.size() >= t + 8) {
                BookUpdate update{integer(values[t + 4]), integer(values[t + 5]), {}, {}};
                if (update.first_update_id > update.last_update_id)
                    throw std::runtime_error("depth update ID range is reversed");
                levels(values, t + 6, update.bids, update.asks);
                event.data = std::move(update);
            } else if (version3 && values[0] == "reset" && values.size() == t + 5 &&
                       !values[t + 4].empty() &&
                       values[t + 4].find_first_not_of("abcdefghijklmnopqrstuvwxyz_") == std::string_view::npos) {
                event.data = BookReset{std::string(values[t + 4])};
            } else {
                throw std::runtime_error("unsupported event type or field count for session version");
            }
            if (previous_ordinal == INT64_MAX || event.time.ordinal != previous_ordinal + 1)
                throw std::runtime_error("noncontiguous local ordinal");
            if (event.time.receive_elapsed_ns < previous_elapsed)
                throw std::runtime_error("monotonic receive time moved backwards");
        } catch (const std::runtime_error& error) {
            throw std::runtime_error(std::format("line {}: {}", line_number, error.what()));
        }
        previous_ordinal = event.time.ordinal;
        previous_elapsed = event.time.receive_elapsed_ns;
        handler(event);
        if (rest) {
            rest->last = event.time;
            rest->complete_bytes = static_cast<std::uint64_t>(input.tellg());
        }
    }
    if (rest) {
        if (ended) throw std::runtime_error("the recording is complete; a finished run cannot be continued");
        if (input.bad()) throw std::runtime_error("session read failed");
        rest->metadata = meta;
        return meta;
    }
    if (version3 && (!ended || read_line(input, line)))
        throw std::runtime_error("incomplete session or data after footer");
    if (input.bad() || (input.fail() && !input.eof()))
        throw std::runtime_error("session read failed");
    return meta;
}
} // namespace

SessionMetadata replay(std::istream& input, const EventHandler& handler, const HeaderHandler& on_header,
                       const ControlHandler& on_control)
{
    return parse_session(input, handler, on_header, on_control, nullptr);
}

UnfinishedSession replay_unfinished(std::istream& input, const EventHandler& handler, const HeaderHandler& on_header,
                                    const ControlHandler& on_control)
{
    UnfinishedSession rest;
    parse_session(input, handler, on_header, on_control, &rest);
    return rest;
}

std::string_view control_name(ControlAction action)
{
    switch (action) {
    case ControlAction::pause: return "pause";
    case ControlAction::resume: return "resume";
    case ControlAction::cancel: return "cancel";
    case ControlAction::close: return "close";
    case ControlAction::kill: return "kill";
    }
    return "pause";
}

std::optional<ControlAction> parse_control_action(std::string_view name)
{
    for (const auto action : {ControlAction::pause, ControlAction::resume, ControlAction::cancel, ControlAction::close,
                              ControlAction::kill})
        if (control_name(action) == name) return action;
    return std::nullopt;
}
} // namespace tickforge
