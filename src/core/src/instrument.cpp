#include <tickforge/core/instrument.hpp>
#include <tickforge/core/amounts.hpp>
#include <stdexcept>
#include <string_view>

namespace tickforge {
namespace {
bool valid_token(std::string_view text, bool allow_underscore, std::size_t max_len)
{
    if (text.empty() || text.size() > max_len) return false;
    for (const char c : text) {
        const bool upper = c >= 'A' && c <= 'Z';
        const bool digit = c >= '0' && c <= '9';
        if (!upper && !digit && !(allow_underscore && c == '_')) return false;
    }
    return true;
}

std::int64_t power10(int exp)
{
    if (exp < 0 || exp > 18) throw std::invalid_argument("decimal exponent out of range");
    std::int64_t value = 1;
    for (int i = 0; i < exp; ++i) value = amount_multiply(value, 10);
    return value;
}
} // namespace

std::int64_t InstrumentSpec::price_scale() const { return power10(price_decimals); }
std::int64_t InstrumentSpec::quantity_scale() const { return power10(quantity_decimals); }
std::int64_t InstrumentSpec::quote_scale() const { return power10(quote_decimals); }

std::int64_t InstrumentSpec::notional_atoms(std::int64_t price_atoms, std::int64_t quantity_atoms, bool round_up) const
{
    if (price_atoms < 0 || quantity_atoms < 0) throw std::invalid_argument("negative price or quantity");
    const int exp = price_decimals + quantity_decimals - quote_decimals;
    if (exp > 0) return amount_multiply_divide(price_atoms, quantity_atoms, power10(exp), round_up);
    if (exp == 0) return amount_multiply(price_atoms, quantity_atoms);
    return amount_multiply(amount_multiply(price_atoms, quantity_atoms), power10(-exp));
}

std::int64_t InstrumentSpec::implied_price_atoms(std::int64_t quote_atoms, std::int64_t quantity_atoms, bool round_up) const
{
    if (quote_atoms < 0 || quantity_atoms <= 0) throw std::invalid_argument("invalid quote or quantity for implied price");
    const int exp = price_decimals + quantity_decimals - quote_decimals;
    if (exp >= 0) {
        const auto factor = power10(exp);
        const auto whole = quote_atoms / quantity_atoms;
        const auto rest = quote_atoms % quantity_atoms;
        return amount_add(amount_multiply(whole, factor), amount_fraction(factor, rest, quantity_atoms, round_up));
    }
    return amount_multiply_divide(quote_atoms, 1, amount_multiply(quantity_atoms, power10(-exp)), round_up);
}

void validate_instrument(const InstrumentSpec& spec)
{
    if (!valid_token(spec.venue, true, 32) || !valid_token(spec.symbol, false, 24) ||
        !valid_token(spec.base_asset, false, 16) || !valid_token(spec.quote_asset, false, 16) ||
        spec.base_asset == spec.quote_asset)
        throw std::invalid_argument("invalid instrument venue, symbol, or asset identifiers");
    if (spec.price_decimals < 0 || spec.price_decimals > 8 ||
        spec.quantity_decimals < 0 || spec.quantity_decimals > 8 ||
        spec.quote_decimals < 0 || spec.quote_decimals > 8)
        throw std::invalid_argument("instrument decimal scales must be in 0..8");
    if (spec.price_tick_atoms <= 0 || spec.quantity_step_atoms <= 0 ||
        spec.min_quantity_atoms < 0 || spec.max_quantity_atoms < 0 ||
        (spec.max_quantity_atoms > 0 && spec.max_quantity_atoms < spec.min_quantity_atoms) ||
        spec.market_step_atoms < 0 || spec.max_market_quantity_atoms < 0 ||
        spec.min_notional_quote_atoms < 0)
        throw std::invalid_argument("invalid instrument tick, step, quantity, or notional filter");
}

InstrumentSpec btcusdt_legacy_spec()
{
    return {};
}

} // namespace tickforge
