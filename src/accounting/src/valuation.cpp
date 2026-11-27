#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <stdexcept>

namespace tickforge::accounting {

Valuation value_at(const Balances& balances, const Position& position, std::int64_t mark_price_atoms,
                   const InstrumentSpec& spec)
{
    if (mark_price_atoms <= 0) throw std::invalid_argument("mark price must be positive");
    const auto value = spec.notional_atoms(mark_price_atoms, balances.base_total, false);
    const auto unrealized = signed_subtract(value, position.base_cost_quote);
    return {mark_price_atoms, value, unrealized, signed_add(position.realized_pnl_quote, unrealized),
            amount_add(balances.quote_total, value)};
}

Valuation value_at(const Account& account, std::int64_t mark_price_atoms, const InstrumentSpec& spec)
{
    return value_at(account.balances(), account.position(), mark_price_atoms, spec);
}

std::optional<std::int64_t> average_cost_price(const Balances& balances, const Position& position,
                                               const InstrumentSpec& spec)
{
    if (balances.base_total == 0) return std::nullopt;
    return spec.implied_price_atoms(position.base_cost_quote, balances.base_total, true);
}

} // namespace tickforge::accounting
