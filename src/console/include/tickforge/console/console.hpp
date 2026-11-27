#pragma once

#include <tickforge/core/events.hpp>
#include <tickforge/core/order_book.hpp>
#include <cstdio>
#include <string>
#include <string_view>

namespace tickforge {

// Exact decimal display of nonnegative atomic values, without floating point.
std::string format_atoms(std::int64_t atoms, int decimals);
std::string signed_format_atoms(std::int64_t atoms, int decimals);
std::string price_text(std::int64_t atoms);
std::string quantity_text(std::int64_t atoms);
std::string price_text(std::int64_t atoms, const InstrumentSpec& spec);
std::string quantity_text(std::int64_t atoms, const InstrumentSpec& spec);
std::string quote_text(std::int64_t atoms, const InstrumentSpec& spec);
void write_console(std::string_view text, std::FILE* stream = stdout);
std::string book_text(const OrderBook& book);
std::string book_text(const OrderBook& book, const InstrumentSpec& spec);
std::string_view result_text(BookResult result);

} // namespace tickforge
