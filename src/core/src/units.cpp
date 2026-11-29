#include <tickforge/core/units.hpp>
#include <tickforge/core/amounts.hpp>
#include <format>
#include <stdexcept>

namespace tickforge {
namespace {
bool digits(std::string_view text)
{
    return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
}

std::int64_t power_of_ten(int exponent)
{
    std::int64_t value = 1;
    for (int i = 0; i < exponent; ++i) value = amount_multiply(value, 10);
    return value;
}
} // namespace

std::int64_t parse_decimal(std::string_view text, int fraction_digits)
{
    if (fraction_digits < 0 || fraction_digits > 18) throw std::invalid_argument("unsupported decimal scale");
    const auto point = text.find('.');
    const auto whole = text.substr(0, point);
    const auto fraction = point == std::string_view::npos ? std::string_view{} : text.substr(point + 1);
    if (!digits(whole) || (point != std::string_view::npos && !digits(fraction)))
        throw std::invalid_argument(std::format("'{}' is not a plain decimal number", text));
    if (fraction.size() > static_cast<std::size_t>(fraction_digits))
        throw std::invalid_argument(std::format("'{}' has more than {} fraction digits", text, fraction_digits));
    try {
        std::int64_t result = 0;
        for (const char c : whole) result = amount_add(amount_multiply(result, 10), c - '0');
        std::int64_t part = 0;
        for (const char c : fraction) part = amount_add(amount_multiply(part, 10), c - '0');
        const auto padding = fraction_digits - static_cast<int>(fraction.size());
        return amount_add(amount_multiply(result, power_of_ten(fraction_digits)), amount_multiply(part, power_of_ten(padding)));
    } catch (const std::overflow_error&) {
        throw std::invalid_argument(std::format("'{}' is too large", text));
    }
}

std::int64_t parse_price(std::string_view text) { return parse_decimal(text, 2); }
std::int64_t parse_quantity(std::string_view text) { return parse_decimal(text, 8); }
std::int64_t parse_quote(std::string_view text) { return parse_decimal(text, 8); }

std::int64_t parse_instrument_price(std::string_view text, const InstrumentSpec& spec)
{
    return parse_decimal(text, spec.price_decimals);
}
std::int64_t parse_instrument_quantity(std::string_view text, const InstrumentSpec& spec)
{
    return parse_decimal(text, spec.quantity_decimals);
}
std::int64_t parse_instrument_quote(std::string_view text, const InstrumentSpec& spec)
{
    return parse_decimal(text, spec.quote_decimals);
}

std::int64_t parse_percent_ppm(std::string_view text)
{
    if (text.empty() || text.back() != '%') throw std::invalid_argument(std::format("'{}' must end with %", text));
    // 1% = 10000 ppm, so ppm are percent with four fraction digits.
    return parse_decimal(text.substr(0, text.size() - 1), 4);
}

std::int64_t parse_duration_ns(std::string_view text)
{
    struct Unit { std::string_view suffix; int fraction_digits; std::int64_t multiplier; };
    // Longest suffixes first so that "ms" is not read as "s".
    constexpr Unit units[] = {{"min", 9, 60}, {"ns", 0, 1}, {"us", 3, 1}, {"ms", 6, 1}, {"s", 9, 1}};
    for (const auto& unit : units) {
        if (text.size() > unit.suffix.size() && text.ends_with(unit.suffix)) {
            const auto value = parse_decimal(text.substr(0, text.size() - unit.suffix.size()), unit.fraction_digits);
            try {
                return amount_multiply(value, unit.multiplier);
            } catch (const std::overflow_error&) {
                throw std::invalid_argument(std::format("'{}' is too large", text));
            }
        }
    }
    throw std::invalid_argument(std::format("'{}' needs a unit: ns, us, ms, s, or min", text));
}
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

} // namespace tickforge
