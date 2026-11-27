#pragma once
#include <tickforge/accounting/account.hpp>
#include <tickforge/core/instrument.hpp>
#include <optional>

namespace tickforge::accounting {

// Mark-to-market at one price (in spec.price_decimals atoms), normally the best trusted
// bid: the price a market sale would start at. Exit fees and deeper levels are excluded.
struct Valuation {
    std::int64_t mark_price_atoms;
    std::int64_t market_value_quote;   // held base asset at the mark, rounded down like a sale
    std::int64_t unrealized_pnl_quote; // signed: market value minus remaining cost
    std::int64_t total_pnl_quote;      // signed: realized plus unrealized
    std::int64_t equity_quote;         // quote total plus market value
};

Valuation value_at(const Balances& balances, const Position& position, std::int64_t mark_price_atoms,
                   const InstrumentSpec& spec = btcusdt_legacy_spec());
Valuation value_at(const Account& account, std::int64_t mark_price_atoms,
                   const InstrumentSpec& spec = btcusdt_legacy_spec());

// Average cost in price atoms per unit of base asset, rounded up; nullopt when flat.
std::optional<std::int64_t> average_cost_price(const Balances& balances, const Position& position,
                                               const InstrumentSpec& spec = btcusdt_legacy_spec());

} // namespace tickforge::accounting
