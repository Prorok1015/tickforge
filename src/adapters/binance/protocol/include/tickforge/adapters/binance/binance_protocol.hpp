#pragma once

#include <tickforge/core/events.hpp>
#include <tickforge/core/instrument.hpp>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace tickforge::adapters::binance {

using InstrumentRules = InstrumentSpec;

// Uppercases an ASCII symbol ("solusdt" -> "SOLUSDT") and validates its characters.
std::string normalize_symbol(std::string_view symbol);

std::int64_t decimal_atoms(std::string_view text, unsigned decimals);
// REST target path for `/api/v3/exchangeInfo` querying one or more symbols at once.
std::string exchange_info_target(const std::vector<std::string>& symbols);
InstrumentSpec parse_instrument(std::string_view json, std::string_view expected_symbol = "BTCUSDT");
std::vector<InstrumentSpec> parse_instruments(std::string_view json, const std::vector<std::string>& expected_symbols);
BookSnapshot parse_snapshot(std::string_view json, const InstrumentSpec& spec);
BookUpdate parse_depth(std::string_view json, const InstrumentSpec& spec, std::int64_t& exchange_ns);
// "trade" stream event; exchange_ns is the trade time T. "m" (buyer is maker) means the
// seller was the aggressor.
Trade parse_trade(std::string_view json, const InstrumentSpec& spec, std::int64_t& exchange_ns);

// One message of the combined stream {"stream":..., "data":{...}}: depth or trade.
struct StreamMessage {
    std::variant<BookUpdate, Trade> data;
    std::int64_t exchange_ns = 0;
    InstrumentId instrument = 0;
};
StreamMessage parse_stream_message(std::string_view json, const InstrumentSpec& spec);
StreamMessage parse_stream_message(std::string_view json, const std::vector<InstrumentSpec>& instruments);
// Combined WebSocket target path for one or more instruments, e.g.
// "/stream?streams=btcusdt@depth@100ms/btcusdt@trade/solusdt@depth@100ms/solusdt@trade".
std::string combined_stream_target(const std::vector<std::string>& symbols);
// True for a serverShutdown notice, bare or inside a combined-stream wrapper.
bool is_server_shutdown(std::string_view json);

} // namespace tickforge::adapters::binance
