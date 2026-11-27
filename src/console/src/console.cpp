#include <tickforge/console/console.hpp>

#include <cstdint>
#include <format>
#include <stdexcept>

namespace tickforge {
namespace {
std::uint64_t pow10_u64(int decimals)
{
    std::uint64_t scale = 1;
    for (int i = 0; i < decimals; ++i) scale *= 10;
    return scale;
}
} // namespace

std::string format_atoms(std::int64_t atoms, int decimals)
{
    if (atoms < 0) throw std::invalid_argument("negative display amount");
    if (decimals < 0 || decimals > 18) throw std::invalid_argument("invalid display decimals");
    if (decimals == 0) return std::format("{}", atoms);
    const auto scale = static_cast<std::int64_t>(pow10_u64(decimals));
    return std::format("{}.{:0{}}", atoms / scale, atoms % scale, decimals);
}

std::string signed_format_atoms(std::int64_t atoms, int decimals)
{
    if (decimals < 0 || decimals > 18) throw std::invalid_argument("invalid display decimals");
    const auto magnitude = atoms < 0 ? 0 - static_cast<std::uint64_t>(atoms) : static_cast<std::uint64_t>(atoms);
    const char* sign = atoms < 0 ? "-" : "+";
    if (decimals == 0) return std::format("{}{}", sign, magnitude);
    const auto scale = pow10_u64(decimals);
    return std::format("{}{}.{:0{}}", sign, magnitude / scale, magnitude % scale, decimals);
}

std::string price_text(std::int64_t atoms) { return format_atoms(atoms, 2); }
std::string quantity_text(std::int64_t atoms) { return format_atoms(atoms, 8); }
std::string price_text(std::int64_t atoms, const InstrumentSpec& spec) { return format_atoms(atoms, spec.price_decimals); }
std::string quantity_text(std::int64_t atoms, const InstrumentSpec& spec)
{
    return format_atoms(atoms, spec.quantity_decimals);
}
std::string quote_text(std::int64_t atoms, const InstrumentSpec& spec) { return format_atoms(atoms, spec.quote_decimals); }

void write_console(std::string_view text, std::FILE* stream)
{
    if (std::fwrite(text.data(), 1, text.size(), stream) != text.size())
        throw std::runtime_error("console write failed");
}

std::string_view result_text(BookResult result)
{
    switch (result) {
    case BookResult::snapshot: return "SNAPSHOT | replaced local book";
    case BookResult::applied: return "APPLIED | absolute quantities updated";
    case BookResult::stale: return "IGNORED | update already covered";
    case BookResult::awaiting_snapshot: return "WAITING | depth ignored until a snapshot arrives";
    case BookResult::buffering: return "BUFFERING | depth retained while awaiting a REST snapshot";
    case BookResult::awaiting_bridge: return "WAITING | snapshot received; waiting for a bridging depth range";
    case BookResult::reset: return "RESET | quotes unavailable; connection lifecycle changed";
    case BookResult::gap: return "GAP | book cleared; fresh snapshot required";
    case BookResult::invalid: return "INVALID | book cleared; fresh snapshot required";
    }
    return "UNKNOWN";
}

std::string book_text(const OrderBook& book)
{
    return book_text(book, btcusdt_legacy_spec());
}

std::string book_text(const OrderBook& book, const InstrumentSpec& spec)
{
    if (!book.synchronized())
        return "  BOOK   | UNAVAILABLE | no trusted snapshot/update sequence\n";
    const auto bid = book.best_bid();
    const auto ask = book.best_ask();
    const auto spread = book.spread_atoms();
    return std::format(
        "  BOOK   | synchronized at ID {} | levels: {} bid / {} ask\n"
        "  BID    | {}\n  ASK    | {}\n  SPREAD | {}\n",
        *book.last_update_id(), book.bid_levels(), book.ask_levels(),
        bid ? std::format("{} {} x {} {}", price_text(bid->price_atoms, spec), spec.quote_asset,
                          quantity_text(bid->quantity_atoms, spec), spec.base_asset)
            : "unavailable (no known bid levels)",
        ask ? std::format("{} {} x {} {}", price_text(ask->price_atoms, spec), spec.quote_asset,
                          quantity_text(ask->quantity_atoms, spec), spec.base_asset)
            : "unavailable (no known ask levels)",
        spread ? std::format("{} {} (ask - bid)", price_text(*spread, spec), spec.quote_asset) : "unavailable");
}
} // namespace tickforge
