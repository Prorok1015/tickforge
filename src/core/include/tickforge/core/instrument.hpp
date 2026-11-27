#pragma once

#include <cstdint>
#include <string>

namespace tickforge {

// Compact zero-based index into a session's instrument table. Avoids string copies and
// hash lookups in the hot event/order loop while scaling naturally from 1 to N symbols.
using InstrumentId = std::uint16_t;

// Complete fixed-point specification and venue order filters of one spot instrument.
struct InstrumentSpec {
    std::string venue = "BINANCE_SPOT";
    std::string symbol = "BTCUSDT";
    std::string base_asset = "BTC";
    std::string quote_asset = "USDT";

    int price_decimals = 2;       // 0..8 -> 1 price unit = 10^price_decimals atoms
    int quantity_decimals = 8;    // 0..8 -> 1 base unit  = 10^quantity_decimals atoms
    int quote_decimals = 8;       // 0..8 -> 1 quote unit = 10^quote_decimals atoms

    std::int64_t price_tick_atoms = 1;          // PRICE_FILTER.tickSize (>= 1)
    std::int64_t quantity_step_atoms = 1;       // LOT_SIZE.stepSize (>= 1)
    std::int64_t min_quantity_atoms = 0;        // LOT_SIZE.minQty (0 = none)
    std::int64_t max_quantity_atoms = 0;        // LOT_SIZE.maxQty (0 = uncapped)
    std::int64_t market_step_atoms = 0;         // MARKET_LOT_SIZE.stepSize (0 = same as quantity_step_atoms)
    std::int64_t max_market_quantity_atoms = 0; // MARKET_LOT_SIZE.maxQty (0 = same as max_quantity_atoms)
    std::int64_t min_notional_quote_atoms = 0;  // NOTIONAL / MIN_NOTIONAL in quote atoms (0 = none)
    bool market_min_notional = true;            // applyMinToMarket

    std::int64_t price_scale() const;
    std::int64_t quantity_scale() const;
    std::int64_t quote_scale() const;

    // Exact quote atoms for price_atoms * quantity_atoms, rounded up (buy) or down (sell).
    std::int64_t notional_atoms(std::int64_t price_atoms, std::int64_t quantity_atoms, bool round_up) const;
    // Exact price atoms for quote_atoms / quantity_atoms, rounded up or down.
    std::int64_t implied_price_atoms(std::int64_t quote_atoms, std::int64_t quantity_atoms, bool round_up) const;

    bool operator==(const InstrumentSpec&) const = default;
};

void validate_instrument(const InstrumentSpec& spec);

// Default specification matching v1-v4 BTCUSDT recordings and legacy single-pair tests.
InstrumentSpec btcusdt_legacy_spec();

} // namespace tickforge
