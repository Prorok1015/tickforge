#include <tickforge/adapters/binance/binance_protocol.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <format>
#include <limits>
#include <stdexcept>
#include <string>

namespace tickforge::adapters::binance {
namespace {
using Json = nlohmann::json;
constexpr auto maximum = std::numeric_limits<std::int64_t>::max();

std::string ascii_lower(std::string_view text)
{
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

int significant_fraction_digits(std::string_view text)
{
    const auto dot = text.find('.');
    if (dot == std::string_view::npos) return 0;
    auto frac = text.substr(dot + 1);
    while (!frac.empty() && frac.back() == '0') frac.remove_suffix(1);
    return static_cast<int>(frac.size());
}

std::int64_t id(const Json& value)
{
    if (!value.is_number_integer() || (value.is_number_unsigned() && value.get<std::uint64_t>() > maximum))
        throw std::runtime_error("expected nonnegative int64 JSON ID");
    const auto result = value.get<std::int64_t>();
    if (result < 0) throw std::runtime_error("negative JSON ID");
    return result;
}

std::int64_t optional_cap_atoms(const Json& filter, const char* key, unsigned decimals)
{
    if (!filter.contains(key)) return 0;
    try {
        return decimal_atoms(filter.at(key).get<std::string>(), decimals);
    } catch (const std::runtime_error&) {
        // Huge venue maxQty caps on low-priced tokens can exceed int64 atoms; 0 means uncapped.
        return 0;
    }
}

std::vector<Level> levels(const Json& values, const InstrumentSpec& spec, bool snapshot)
{
    if (!values.is_array() || values.size() > 20000) throw std::runtime_error("invalid depth array size");
    std::vector<Level> result;
    for (const auto& value : values) {
        if (!value.is_array() || value.size() != 2) throw std::runtime_error("invalid price/quantity pair");
        const auto price = decimal_atoms(value[0].get<std::string>(), static_cast<unsigned>(spec.price_decimals));
        const auto quantity = decimal_atoms(value[1].get<std::string>(), static_cast<unsigned>(spec.quantity_decimals));
        if (price <= 0 || (snapshot && quantity == 0) || spec.price_tick_atoms <= 0 ||
            price % spec.price_tick_atoms != 0)
            throw std::runtime_error("price/quantity violates instrument tick or step");
        result.push_back({price, quantity});
    }
    return result;
}
} // namespace

std::string normalize_symbol(std::string_view symbol)
{
    if (symbol.size() < 2 || symbol.size() > 24)
        throw std::runtime_error(std::format("invalid Binance symbol '{}'", symbol));
    std::string out;
    out.reserve(symbol.size());
    for (const char c : symbol) {
        if (c >= 'a' && c <= 'z') out.push_back(static_cast<char>(c - 'a' + 'A'));
        else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out.push_back(c);
        else throw std::runtime_error(std::format("invalid character in Binance symbol '{}'", symbol));
    }
    return out;
}

std::string combined_stream_target(const std::vector<std::string>& symbols)
{
    if (symbols.empty()) throw std::invalid_argument("at least one symbol is required");
    std::string target = "/stream?streams=";
    for (std::size_t i = 0; i < symbols.size(); ++i) {
        const auto lower = ascii_lower(normalize_symbol(symbols[i]));
        if (i != 0) target += '/';
        target += lower + "@depth@100ms/" + lower + "@trade";
    }
    return target;
}

std::string exchange_info_target(const std::vector<std::string>& symbols)
{
    if (symbols.empty()) throw std::invalid_argument("at least one symbol is required");
    std::vector<std::string> normalized;
    normalized.reserve(symbols.size());
    for (const auto& raw : symbols) {
        auto sym = normalize_symbol(raw);
        if (std::find(normalized.begin(), normalized.end(), sym) != normalized.end())
            throw std::runtime_error(std::format("duplicate Binance symbol '{}'", sym));
        normalized.push_back(std::move(sym));
    }
    if (normalized.size() == 1) return std::format("/api/v3/exchangeInfo?symbol={}", normalized.front());
    std::string target = "/api/v3/exchangeInfo?symbols=%5B";
    for (std::size_t i = 0; i < normalized.size(); ++i) {
        if (i != 0) target += ',';
        target += "%22" + normalized[i] + "%22";
    }
    target += "%5D";
    return target;
}

std::int64_t decimal_atoms(std::string_view text, unsigned decimals)
{
    if (text.empty() || decimals > 18) throw std::runtime_error("invalid decimal value/scale");
    std::int64_t result = 0;
    bool fraction = false;
    unsigned fractional_digits = 0;
    bool digit_before = false, digit_after = false;
    for (const char digit : text) {
        if (digit == '.' && !fraction && digit_before) { fraction = true; continue; }
        if (digit < '0' || digit > '9') throw std::runtime_error("expected unsigned decimal string");
        if (fraction) {
            digit_after = true;
            if (fractional_digits >= decimals) {
                if (digit != '0') throw std::runtime_error("decimal precision cannot be represented exactly");
                continue;
            }
            ++fractional_digits;
        } else digit_before = true;
        const auto value = digit - '0';
        if (result > (maximum - value) / 10) throw std::runtime_error("decimal int64 overflow");
        result = result * 10 + value;
    }
    if (!digit_before || (fraction && !digit_after)) throw std::runtime_error("incomplete decimal string");
    for (unsigned i = fractional_digits; i < decimals; ++i) {
        if (result > maximum / 10) throw std::runtime_error("decimal scaling overflow");
        result *= 10;
    }
    return result;
}

namespace {
InstrumentSpec parse_symbol_entry(const Json& symbols, std::string_view expected_symbol)
{
    const auto wanted = normalize_symbol(expected_symbol);
    if (!symbols.is_array() || symbols.empty()) throw std::runtime_error("missing symbols in exchangeInfo");
    const Json* matched = nullptr;
    for (const auto& item : symbols) {
        if (item.value("symbol", std::string{}) == wanted) { matched = &item; break; }
    }
    if (!matched) throw std::runtime_error(std::format("{} is not present in exchangeInfo", wanted));
    const auto& symbol = *matched;
    if (symbol.at("status") != "TRADING" ||
        (symbol.contains("isSpotTradingAllowed") && !symbol.at("isSpotTradingAllowed").get<bool>()))
        throw std::runtime_error(std::format("{} is not open for spot trading", wanted));

    InstrumentSpec spec{};
    spec.venue = "BINANCE_SPOT";
    spec.symbol = wanted;
    spec.base_asset = symbol.at("baseAsset").get<std::string>();
    spec.quote_asset = symbol.at("quoteAsset").get<std::string>();
    spec.quantity_decimals = symbol.value("baseAssetPrecision", 8);
    spec.quote_decimals = symbol.value("quoteAssetPrecision", symbol.value("quotePrecision", 8));
    if (spec.quantity_decimals < 0 || spec.quantity_decimals > 8 ||
        spec.quote_decimals < 0 || spec.quote_decimals > 8)
        throw std::runtime_error("unsupported Binance asset precision (> 8 decimals)");

    spec.price_tick_atoms = 0;
    spec.quantity_step_atoms = 0;
    for (const auto& filter : symbol.at("filters")) {
        const auto kind = filter.at("filterType").get<std::string>();
        if (kind == "PRICE_FILTER") {
            const auto tick_str = filter.at("tickSize").get<std::string>();
            const int sig = significant_fraction_digits(tick_str);
            if (sig > 8) throw std::runtime_error("tickSize requires more than 8 decimal places");
            spec.price_decimals = std::max(2, sig);
            spec.price_tick_atoms = decimal_atoms(tick_str, static_cast<unsigned>(spec.price_decimals));
        } else if (kind == "LOT_SIZE") {
            const auto qd = static_cast<unsigned>(spec.quantity_decimals);
            spec.quantity_step_atoms = decimal_atoms(filter.at("stepSize").get<std::string>(), qd);
            if (filter.contains("minQty")) spec.min_quantity_atoms = decimal_atoms(filter.at("minQty").get<std::string>(), qd);
            spec.max_quantity_atoms = optional_cap_atoms(filter, "maxQty", qd);
        } else if (kind == "MARKET_LOT_SIZE") {
            const auto qd = static_cast<unsigned>(spec.quantity_decimals);
            if (filter.contains("stepSize"))
                spec.market_step_atoms = decimal_atoms(filter.at("stepSize").get<std::string>(), qd);
            spec.max_market_quantity_atoms = optional_cap_atoms(filter, "maxQty", qd);
        } else if (kind == "NOTIONAL" || kind == "MIN_NOTIONAL") {
            const auto qtd = static_cast<unsigned>(spec.quote_decimals);
            if (filter.contains("minNotional"))
                spec.min_notional_quote_atoms = decimal_atoms(filter.at("minNotional").get<std::string>(), qtd);
            if (filter.contains("applyMinToMarket"))
                spec.market_min_notional = filter.at("applyMinToMarket").get<bool>();
            else if (filter.contains("applyToMarket"))
                spec.market_min_notional = filter.at("applyToMarket").get<bool>();
        }
    }
    if (spec.price_tick_atoms <= 0 || spec.quantity_step_atoms <= 0)
        throw std::runtime_error("missing/disabled tick or lot-size filter");
    validate_instrument(spec);
    return spec;
}
} // namespace

InstrumentSpec parse_instrument(std::string_view json, std::string_view expected_symbol)
{
    const auto root = Json::parse(json);
    return parse_symbol_entry(root.at("symbols"), expected_symbol);
}

std::vector<InstrumentSpec> parse_instruments(std::string_view json, const std::vector<std::string>& expected_symbols)
{
    if (expected_symbols.empty()) throw std::invalid_argument("at least one symbol is required");
    const auto root = Json::parse(json);
    const auto& symbols = root.at("symbols");
    std::vector<InstrumentSpec> result;
    result.reserve(expected_symbols.size());
    for (const auto& raw : expected_symbols) {
        auto spec = parse_symbol_entry(symbols, raw);
        for (const auto& existing : result)
            if (existing.symbol == spec.symbol)
                throw std::runtime_error(std::format("duplicate Binance symbol '{}'", spec.symbol));
        result.push_back(std::move(spec));
    }
    return result;
}

BookSnapshot parse_snapshot(std::string_view json, const InstrumentSpec& spec)
{
    const auto root = Json::parse(json);
    return {id(root.at("lastUpdateId")), levels(root.at("bids"), spec, true),
        levels(root.at("asks"), spec, true), true};
}

namespace {
std::int64_t milliseconds_to_ns(const Json& value)
{
    const auto milliseconds = id(value);
    if (milliseconds > maximum / 1000000) throw std::runtime_error("exchange timestamp overflow");
    return milliseconds * 1000000;
}

BookUpdate depth_event(const Json& root, const InstrumentSpec& spec, std::int64_t& exchange_ns)
{
    if (root.at("e") != "depthUpdate" || root.at("s") != spec.symbol)
        throw std::runtime_error("unexpected Binance stream event/symbol");
    exchange_ns = milliseconds_to_ns(root.at("E"));
    BookUpdate update{id(root.at("U")), id(root.at("u")), levels(root.at("b"), spec, false),
        levels(root.at("a"), spec, false)};
    if (update.first_update_id > update.last_update_id) throw std::runtime_error("reversed depth range");
    return update;
}

Trade trade_event(const Json& root, const InstrumentSpec& spec, std::int64_t& exchange_ns)
{
    if (root.at("e") != "trade" || root.at("s") != spec.symbol)
        throw std::runtime_error("unexpected Binance stream event/symbol");
    exchange_ns = milliseconds_to_ns(root.at("T"));
    const auto& maker = root.at("m");
    if (!maker.is_boolean()) throw std::runtime_error("trade maker flag must be boolean");
    const auto price = decimal_atoms(root.at("p").get<std::string>(), static_cast<unsigned>(spec.price_decimals));
    const auto quantity = decimal_atoms(root.at("q").get<std::string>(), static_cast<unsigned>(spec.quantity_decimals));
    if (price <= 0 || quantity <= 0 || spec.price_tick_atoms <= 0 ||
        price % spec.price_tick_atoms != 0)
        throw std::runtime_error("trade price/quantity violates instrument tick or step");
    const auto trade_id = id(root.at("t"));
    if (trade_id == 0) throw std::runtime_error("trade ID must be positive");
    // Buyer is maker: the buyer's order rested, so the seller crossed the spread.
    return {price, quantity, trade_id, maker.get<bool>() ? Aggressor::sell : Aggressor::buy};
}
} // namespace

BookUpdate parse_depth(std::string_view json, const InstrumentSpec& spec, std::int64_t& exchange_ns)
{
    return depth_event(Json::parse(json), spec, exchange_ns);
}

Trade parse_trade(std::string_view json, const InstrumentSpec& spec, std::int64_t& exchange_ns)
{
    return trade_event(Json::parse(json), spec, exchange_ns);
}

StreamMessage parse_stream_message(std::string_view json, const InstrumentSpec& spec)
{
    return parse_stream_message(json, std::vector<InstrumentSpec>{spec});
}

StreamMessage parse_stream_message(std::string_view json, const std::vector<InstrumentSpec>& instruments)
{
    const auto root = Json::parse(json);
    const auto stream = root.at("stream").get<std::string>();
    const auto& data = root.at("data");
    const auto at = stream.find('@');
    if (at == std::string::npos || at == 0) throw std::runtime_error("unexpected Binance combined stream");
    const auto sym_upper = normalize_symbol(stream.substr(0, at));
    const auto suffix = std::string_view(stream).substr(at);

    for (std::size_t i = 0; i < instruments.size(); ++i) {
        if (instruments[i].symbol != sym_upper) continue;
        StreamMessage message{BookUpdate{}, 0, static_cast<InstrumentId>(i)};
        if (suffix == "@depth@100ms") message.data = depth_event(data, instruments[i], message.exchange_ns);
        else if (suffix == "@trade") message.data = trade_event(data, instruments[i], message.exchange_ns);
        else throw std::runtime_error("unexpected Binance combined stream");
        return message;
    }
    throw std::runtime_error("unexpected Binance combined stream symbol");
}

bool is_server_shutdown(std::string_view json)
{
    const auto root = Json::parse(json);
    const auto& event = root.contains("data") && root.at("data").is_object() ? root.at("data") : root;
    return event.value("e", std::string{}) == "serverShutdown";
}
} // namespace tickforge::adapters::binance
