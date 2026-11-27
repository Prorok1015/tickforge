#include "paper_scenario.hpp"
#include <tickforge/core/amounts.hpp>
#include <tickforge/core/replay.hpp>
#include <tickforge/core/units.hpp>
#include <toml.hpp>
#include <algorithm>
#include <format>
#include <initializer_list>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace tickforge::app {
namespace {
[[noreturn]] void fail(std::string_view key, std::string_view message)
{
    throw std::runtime_error(std::format("config {}: {}", key, message));
}

// Every value is read as text and converted by the exact unit parsers. TOML floats are
// binary approximations, so decimals must be written as strings ("0.01", "0.1%").
std::string scalar_text(const toml::node& node, std::string_view key)
{
    if (const auto* text = node.as_string()) return text->get();
    if (const auto* number = node.as_integer()) {
        if (number->get() < 0) fail(key, "must not be negative");
        return std::to_string(number->get());
    }
    if (node.is_floating_point())
        fail(key, "write decimal values as strings, for example \"0.01\": TOML floats are inexact");
    fail(key, "expected a string or a nonnegative integer");
}

// A table with a fixed set of keys: unknown keys are errors, so a typo cannot silently
// leave a setting at its default.
class Section {
public:
    Section(const toml::table& table, std::string prefix, std::vector<std::string_view> keys)
        : table_(table), prefix_(std::move(prefix))
    {
        for (const auto& [key, node] : table) {
            static_cast<void>(node);
            if (std::find(keys.begin(), keys.end(), key.str()) == keys.end()) fail(path(key.str()), "unknown key");
        }
    }
    std::string path(std::string_view key) const { return prefix_ + std::string(key); }
    bool has(std::string_view key) const { return table_.contains(key); }
    template<class Parse> std::int64_t get(std::string_view key, Parse parse) const
    {
        const auto* node = table_.get(key);
        if (!node) fail(path(key), "is required");
        return convert(key, *node, parse);
    }
    template<class Parse> std::int64_t get_or(std::string_view key, Parse parse, std::string_view fallback) const
    {
        const auto* node = table_.get(key);
        if (!node) return convert(key, toml::value<std::string>(std::string(fallback)), parse);
        return convert(key, *node, parse);
    }
    std::string text(std::string_view key) const
    {
        const auto* node = table_.get(key);
        if (!node || !node->is_string()) fail(path(key), "is required and must be a string");
        return node->as_string()->get();
    }
    std::string text_or(std::string_view key, std::string_view fallback) const
    {
        return has(key) ? text(key) : std::string(fallback);
    }
    // TOML true/false; overrides arrive as the strings "true"/"false".
    bool flag_or(std::string_view key, bool fallback) const
    {
        const auto* node = table_.get(key);
        if (!node) return fallback;
        if (const auto* value = node->as_boolean()) return value->get();
        if (const auto* text = node->as_string(); text && (text->get() == "true" || text->get() == "false"))
            return text->get() == "true";
        fail(path(key), "must be true or false");
    }
private:
    template<class Parse> std::int64_t convert(std::string_view key, const toml::node& node, Parse parse) const
    {
        const auto text = scalar_text(node, path(key));
        try {
            return parse(text);
        } catch (const std::invalid_argument& error) {
            fail(path(key), error.what());
        }
    }
    const toml::table& table_;
    std::string prefix_;
};

std::int64_t whole(std::string_view text) { return parse_decimal(text, 0); }

const toml::table* subtable(const toml::table& root, std::string_view key)
{
    const auto* node = root.get(key);
    if (!node) return nullptr;
    if (!node->is_table()) fail(key, "must be a table, for example [" + std::string(key) + "]");
    return node->as_table();
}

bool valid_name(std::string_view part)
{
    if (part.empty()) return false;
    const char first = part.front();
    if (!((first >= 'a' && first <= 'z') || first == '_')) return false;
    return part.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string_view::npos;
}

void apply_override(toml::table& root, const std::string& assignment)
{
    const auto equals = assignment.find('=');
    if (equals == std::string::npos || equals == 0) fail(assignment, "override must look like key=value");
    const auto key = assignment.substr(0, equals);
    const auto value = assignment.substr(equals + 1);
    auto* table = &root;
    std::size_t start = 0;
    for (;;) {
        const auto dot = key.find('.', start);
        const auto part = key.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (!valid_name(part)) fail(key, "override keys are lowercase names separated by dots");
        if (dot == std::string::npos) {
            const auto* existing = table->get(part);
            if (existing && !existing->is_value()) fail(key, "only single values can be overridden");
            table->insert_or_assign(part, value);
            return;
        }
        auto* node = table->get(part);
        if (table == &root && part == "strategies" && node && node->is_array()) {
            const auto next_start = dot + 1;
            const auto next_dot = key.find('.', next_start);
            if (next_dot == std::string::npos) fail(key, "only values inside tables can be overridden");
            const auto target_id = key.substr(next_start, next_dot - next_start);
            if (!valid_name(target_id)) fail(key, "override keys are lowercase names separated by dots");
            toml::table* matched = nullptr;
            for (auto& elem : *node->as_array()) {
                auto* entry = elem.as_table();
                if (!entry) continue;
                if (const auto id = (*entry)["id"].value<std::string>(); id && *id == target_id) {
                    matched = entry;
                    break;
                }
            }
            if (!matched) fail(key, std::format("unknown strategy id '{}'", target_id));
            table = matched;
            start = next_dot + 1;
            continue;
        }
        if (!node) node = &table->insert(part, toml::table{}).first->second;
        if (!node->is_table()) fail(key, "only values inside tables can be overridden");
        table = node->as_table();
        start = dot + 1;
    }
}

std::string normalize_config_symbol(std::string_view raw, std::string_view key)
{
    if (raw.size() < 2 || raw.size() > 20)
        fail(key, "must be an ASCII symbol of 2..20 characters, for example \"BTCUSDT\"");
    std::string out;
    out.reserve(raw.size());
    for (const char ch : raw) {
        if (ch >= 'a' && ch <= 'z') out.push_back(static_cast<char>(ch - 'a' + 'A'));
        else if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) out.push_back(ch);
        else fail(key, "must contain ASCII letters and digits only");
    }
    return out;
}

execution::RiskLimits parse_risk_table(const toml::table& table, std::string prefix, const InstrumentSpec& spec)
{
    const auto quote_unit = [&](std::string_view t) { return parse_instrument_quote(t, spec); };
    const Section risk(table, std::move(prefix), {"max_loss", "max_drawdown", "max_orders_per_minute"});
    return {
        risk.get_or("max_loss", quote_unit, "0"),
        risk.get_or("max_drawdown", quote_unit, "0"),
        risk.get_or("max_orders_per_minute", whole, "0"),
    };
}

void parse_strategy_policy(const toml::table& table, std::string section_name, const execution::PaperConfig& exec_cfg,
                           std::initializer_list<std::string_view> extra_keys, std::string& out_type,
                           std::optional<strategy::ThresholdConfig>& out_threshold,
                           std::optional<strategy::MeanReversionConfig>& out_mean_reversion)
{
    const auto& spec = exec_cfg.instrument;
    const auto price_unit = [&](std::string_view t) { return parse_instrument_price(t, spec); };
    const auto qty_unit = [&](std::string_view t) { return parse_instrument_quantity(t, spec); };
    const auto quote_unit = [&](std::string_view t) { return parse_instrument_quote(t, spec); };
    const auto prefix = section_name + ".";
    const auto* type_node = table.get("type");
    const std::string type_name = (type_node && type_node->is_string()) ? type_node->as_string()->get() : "";
    std::vector<std::string_view> allowed(extra_keys);
    if (type_name == "mean_reversion" || type_name == "mean_reversion_maker") {
        const bool maker = type_name == "mean_reversion_maker";
        for (const auto k : {"type", "window", "entry_below", "take_profit", "quantity",
                             "buy_budget", "stop_loss", "cooldown", "max_gap"})
            allowed.push_back(k);
        if (maker) allowed.push_back("reprice");
        const Section section(table, prefix, std::move(allowed));
        out_type = type_name;
        out_mean_reversion = strategy::MeanReversionConfig{section.get("window", parse_duration_ns),
            section.get("entry_below", parse_percent_ppm), section.get("take_profit", parse_percent_ppm),
            section.get("quantity", qty_unit), section.get("buy_budget", quote_unit),
            exec_cfg.quantity_step_atoms, exec_cfg.fee_ppm,
            section.get_or("stop_loss", parse_percent_ppm, "0%"), section.get_or("cooldown", parse_duration_ns, "0s"),
            section.get_or("max_gap", parse_duration_ns, "10s"), exec_cfg.maker_fee_ppm,
            maker ? section.get_or("reprice", parse_percent_ppm, "0.05%") : 0, spec};
        try {
            strategy::validate_config(*out_mean_reversion);
        } catch (const std::runtime_error& error) {
            fail(section_name, error.what());
        }
        return;
    }

    for (const auto k : {"type", "buy_below", "sell_above", "quantity", "buy_budget", "stop_loss", "cooldown"})
        allowed.push_back(k);
    const Section section(table, prefix, std::move(allowed));
    out_type = section.text("type");
    if (out_type != "threshold" && out_type != "threshold_maker")
        fail(prefix + "type", "must be \"threshold\", \"threshold_maker\", \"mean_reversion\", "
                              "or \"mean_reversion_maker\"");
    out_threshold = strategy::ThresholdConfig{section.get("buy_below", price_unit),
        section.get("sell_above", price_unit), section.get("quantity", qty_unit),
        section.get("buy_budget", quote_unit), exec_cfg.quantity_step_atoms, exec_cfg.fee_ppm,
        section.get_or("stop_loss", parse_percent_ppm, "0%"), section.get_or("cooldown", parse_duration_ns, "0s"),
        exec_cfg.maker_fee_ppm, spec};
    try {
        strategy::validate_config(*out_threshold);
    } catch (const std::runtime_error& error) {
        fail(section_name, error.what());
    }
}
toml::table read_config(std::string_view path, const std::vector<std::string>& overrides)
{
    toml::table root;
    try {
        root = toml::parse_file(path);
    } catch (const toml::parse_error& error) {
        const auto& where = error.source().begin;
        throw std::runtime_error(std::format("config '{}' line {}, column {}: {}", path, where.line, where.column,
                                             error.description()));
    }
    for (const auto& assignment : overrides) apply_override(root, assignment);
    return root;
}
} // namespace

std::optional<std::string> peek_config_instrument(std::string_view path, const std::vector<std::string>& overrides,
                                                  bool* out_has_strategy)
{
    const auto root = read_config(path, overrides);
    if (out_has_strategy) *out_has_strategy = root.contains("strategy") || root.contains("strategies");
    const auto* node = root.get("instrument");
    if (!node) return std::nullopt;
    if (!node->is_string()) fail("instrument", "must be a string");
    return normalize_config_symbol(node->as_string()->get(), "instrument");
}

InstrumentSpec read_single_session_instrument(std::string_view session_path)
{
    const auto meta = read_session_metadata_file(session_path);
    if (meta.instruments.size() != 1)
        throw std::runtime_error(std::format(
            "session '{}' declares {} instruments; multi-instrument execution is not supported yet",
            session_path, meta.instruments.size()));
    return meta.instruments.front();
}

InstrumentSpec read_common_session_instrument(const std::vector<std::string>& session_paths)
{
    if (session_paths.empty()) return btcusdt_legacy_spec();
    InstrumentSpec merged = read_single_session_instrument(session_paths.front());
    for (std::size_t i = 1; i < session_paths.size(); ++i) {
        const auto next = read_single_session_instrument(session_paths[i]);
        if (next.venue != merged.venue || next.symbol != merged.symbol ||
            next.base_asset != merged.base_asset || next.quote_asset != merged.quote_asset ||
            next.price_decimals != merged.price_decimals ||
            next.quantity_decimals != merged.quantity_decimals ||
            next.quote_decimals != merged.quote_decimals) {
            throw std::runtime_error(std::format(
                "session '{}' ({} {}/{}/{}) does not match '{}' ({} {}/{}/{})",
                session_paths[i], next.symbol, next.price_decimals, next.quantity_decimals, next.quote_decimals,
                session_paths.front(), merged.symbol, merged.price_decimals, merged.quantity_decimals, merged.quote_decimals));
        }
        merged.price_tick_atoms = std::lcm(merged.price_tick_atoms, next.price_tick_atoms);
        merged.quantity_step_atoms = std::lcm(merged.quantity_step_atoms, next.quantity_step_atoms);
        merged.min_quantity_atoms = std::max(merged.min_quantity_atoms, next.min_quantity_atoms);
        merged.min_notional_quote_atoms = std::max(merged.min_notional_quote_atoms, next.min_notional_quote_atoms);
        merged.market_min_notional = merged.market_min_notional || next.market_min_notional;
        if (next.max_quantity_atoms > 0)
            merged.max_quantity_atoms = merged.max_quantity_atoms == 0 ? next.max_quantity_atoms
                                                                       : std::min(merged.max_quantity_atoms, next.max_quantity_atoms);
        if (next.market_step_atoms > 0)
            merged.market_step_atoms = merged.market_step_atoms == 0 ? next.market_step_atoms
                                                                     : std::lcm(merged.market_step_atoms, next.market_step_atoms);
        if (next.max_market_quantity_atoms > 0)
            merged.max_market_quantity_atoms = merged.max_market_quantity_atoms == 0 ? next.max_market_quantity_atoms
                : std::min(merged.max_market_quantity_atoms, next.max_market_quantity_atoms);
    }
    return merged;
}

std::string effective_config_text(std::string_view path, const std::vector<std::string>& overrides,
                                  const InstrumentSpec& session_instrument)
{
    load_paper_scenario(path, overrides, session_instrument); // the same validation as a run
    std::ostringstream text;
    text << read_config(path, overrides) << '\n';
    return text.str();
}

PaperScenario load_paper_scenario(std::string_view path, const std::vector<std::string>& overrides,
                                  const InstrumentSpec& session_instrument)
{
    validate_instrument(session_instrument);
    const auto root = read_config(path, overrides);
    const auto price_unit = [&](std::string_view t) { return parse_instrument_price(t, session_instrument); };
    const auto qty_unit = [&](std::string_view t) { return parse_instrument_quantity(t, session_instrument); };
    const auto quote_unit = [&](std::string_view t) { return parse_instrument_quote(t, session_instrument); };

    PaperScenario result{};
    result.overrides = overrides;
    result.config.instrument = session_instrument;
    const Section top(root, "", {"version", "instrument", "account", "execution", "risk", "strategy", "strategies", "orders", "cancels"});
    if (top.get("version", whole) != 1) fail("version", "only version 1 is supported");
    if (top.has("instrument")) {
        const auto inst = normalize_config_symbol(top.text("instrument"), "instrument");
        if (inst != session_instrument.symbol)
            fail("instrument", std::format("'{}' does not match session instrument '{}'", inst, session_instrument.symbol));
    }

    const auto* account_table = subtable(root, "account");
    if (!account_table) fail("account", "section is required");
    const Section account(*account_table, "account.", {"usdt", "btc", "btc_cost", "quote", "base", "base_cost"});
    if (account.has("quote") && account.has("usdt")) fail("account.quote", "use either quote or usdt, not both");
    if (account.has("base") && account.has("btc")) fail("account.base", "use either base or btc, not both");
    if (account.has("base_cost") && account.has("btc_cost")) fail("account.base_cost", "use either base_cost or btc_cost, not both");

    const bool generic_quote = account.has("quote");
    const bool generic_base = account.has("base") || account.has("base_cost");
    result.initial_quote_atoms = account.get(generic_quote ? "quote" : "usdt", quote_unit);
    result.initial_base_atoms = account.get_or(account.has("base") ? "base" : "btc", qty_unit, "0");
    // Initial inventory needs an explicit cost so that selling it never shows a fictitious profit.
    const std::string_view cost_key = generic_base ? "base_cost" : "btc_cost";
    const std::string base_label = generic_base ? session_instrument.base_asset : std::string("BTC");
    if (result.initial_base_atoms > 0 && !account.has(cost_key))
        fail(std::format("account.{}", cost_key), std::format("is required with initial {}", base_label));
    result.initial_base_cost_atoms = account.get_or(cost_key, quote_unit, "0");
    if (result.initial_base_atoms == 0 && result.initial_base_cost_atoms != 0)
        fail(std::format("account.{}", cost_key), std::format("requires initial {}", base_label));

    const auto* execution_table = subtable(root, "execution");
    if (!execution_table) fail("execution", "section is required");
    const Section execution(*execution_table, "execution.", {"fee", "quantity_step", "max_order", "max_position",
        "stale_after", "order_latency", "report_latency", "maker_fee", "queue_model", "stp"});
    result.config.fee_ppm = execution.get("fee", parse_percent_ppm);
    // Without an explicit maker fee, resting fills pay the taker rate: no hidden discount.
    result.config.maker_fee_ppm = execution.has("maker_fee") ? execution.get("maker_fee", parse_percent_ppm)
                                                              : result.config.fee_ppm;
    const auto queue_model = execution.text_or("queue_model", "conservative");
    if (queue_model == "conservative") result.config.queue_model = execution::QueueModel::conservative;
    else if (queue_model == "proportional") result.config.queue_model = execution::QueueModel::proportional;
    else if (queue_model == "trade_through") result.config.queue_model = execution::QueueModel::trade_through;
    else fail("execution.queue_model", "must be \"conservative\", \"proportional\", or \"trade_through\"");
    const auto stp = execution.text_or("stp", "cancel_taker");
    if (stp == "cancel_taker") result.config.stp = execution::SelfTradePrevention::cancel_taker;
    else if (stp == "cancel_maker") result.config.stp = execution::SelfTradePrevention::cancel_maker;
    else if (stp == "cancel_both") result.config.stp = execution::SelfTradePrevention::cancel_both;
    else fail("execution.stp", "must be \"cancel_taker\", \"cancel_maker\", or \"cancel_both\"");
    result.config.quantity_step_atoms = execution.has("quantity_step")
        ? execution.get("quantity_step", qty_unit)
        : session_instrument.quantity_step_atoms;
    result.config.max_order_quantity_atoms = execution.get("max_order", qty_unit);
    result.config.max_position_quantity_atoms = execution.get("max_position", qty_unit);
    result.config.stale_after_ns = execution.get("stale_after", parse_duration_ns);
    result.config.order_latency_ns = execution.get_or("order_latency", parse_duration_ns, "0s");
    result.config.report_latency_ns = execution.get_or("report_latency", parse_duration_ns, "0s");
    if (result.config.quantity_step_atoms > 0 &&
        result.config.quantity_step_atoms % session_instrument.quantity_step_atoms != 0) {
        fail("execution.quantity_step", "must be a multiple of the venue quantity step");
    }
    try {
        execution::validate_config(result.config);
    } catch (const std::invalid_argument&) {
        fail("execution", "fee must be at most 100% and the step and limits must be positive");
    }

    if (const auto* risk_table = subtable(root, "risk"))
        result.risk = parse_risk_table(*risk_table, "risk.", session_instrument);

    const auto* strategy_table = subtable(root, "strategy");
    const auto* strategies_node = root.get("strategies");
    const auto* orders = root.get("orders");
    const auto* cancels = root.get("cancels");
    if (strategy_table && strategies_node) fail("strategies", "use either [strategy] or [[strategies]], not both");
    if (strategy_table && (orders || cancels)) fail("strategy", "use either [strategy] or [[orders]], not both");
    if (strategies_node && (orders || cancels)) fail("strategies", "use either [[strategies]] or [[orders]], not both");

    if (strategy_table) {
        parse_strategy_policy(*strategy_table, "strategy", result.config, {}, result.strategy_type,
                              result.strategy, result.mean_reversion);
    } else if (strategies_node) {
        if (!strategies_node->is_array_of_tables() || strategies_node->as_array()->empty())
            fail("strategies", "must be one or more [[strategies]] tables");
        std::set<std::string> seen_ids;
        std::int64_t sum_quote = 0, sum_base = 0, sum_cost = 0;
        std::size_t index = 0;
        for (const auto& item : *strategies_node->as_array()) {
            const auto& entry_table = *item.as_table();
            const auto raw_label = std::format("strategies[{}]", index++);
            const auto* id_node = entry_table.get("id");
            if (!id_node || !id_node->is_string() || id_node->as_string()->get().empty())
                fail(raw_label + ".id", "is required and must be a non-empty string");
            StrategyEntry entry{};
            entry.id = id_node->as_string()->get();
            const auto section_name = "strategies." + entry.id;
            if (!valid_name(entry.id) || entry.id == "script")
                fail(section_name + ".id", "must be a lowercase identifier (letters, digits, '_') and not 'script'");
            if (!seen_ids.insert(entry.id).second)
                fail(section_name + ".id", std::format("strategy id '{}' is defined twice", entry.id));

            parse_strategy_policy(entry_table, section_name, result.config,
                                  {"id", "usdt", "btc", "btc_cost", "quote", "base", "base_cost", "max_position", "risk"},
                                  entry.strategy_type, entry.strategy, entry.mean_reversion);

            // Re-read the strategy entry's allocation and optional risk fields via a helper view.
            std::vector<std::string_view> all_keys;
            for (const auto& [k, v] : entry_table) { static_cast<void>(v); all_keys.push_back(k.str()); }
            const Section alloc(entry_table, section_name + ".", std::move(all_keys));
            if (alloc.has("quote") && alloc.has("usdt")) fail(section_name + ".quote", "use either quote or usdt, not both");
            if (alloc.has("base") && alloc.has("btc")) fail(section_name + ".base", "use either base or btc, not both");
            if (alloc.has("base_cost") && alloc.has("btc_cost"))
                fail(section_name + ".base_cost", "use either base_cost or btc_cost, not both");
            const bool entry_generic_base = alloc.has("base") || alloc.has("base_cost");
            const std::string_view entry_cost_key = entry_generic_base ? "base_cost" : "btc_cost";
            const std::string entry_base_label = entry_generic_base ? session_instrument.base_asset : std::string("BTC");
            entry.initial_quote_atoms = alloc.get(alloc.has("quote") ? "quote" : "usdt", quote_unit);
            entry.initial_base_atoms = alloc.get_or(alloc.has("base") ? "base" : "btc", qty_unit, "0");
            if (entry.initial_base_atoms > 0 && !alloc.has(entry_cost_key))
                fail(std::format("{}.{}", section_name, entry_cost_key), std::format("is required with initial {}", entry_base_label));
            entry.initial_base_cost_atoms = alloc.get_or(entry_cost_key, quote_unit, "0");
            if (entry.initial_base_atoms == 0 && entry.initial_base_cost_atoms != 0)
                fail(std::format("{}.{}", section_name, entry_cost_key), std::format("requires initial {}", entry_base_label));
            if (alloc.has("max_position")) {
                const auto max_pos = alloc.get("max_position", qty_unit);
                if (max_pos <= 0) fail(section_name + ".max_position", "must be positive");
                entry.max_position_quantity_atoms = max_pos;
            }
            if (const auto* r_node = entry_table.get("risk")) {
                if (!r_node->is_table()) fail(section_name + ".risk", "must be a table");
                entry.risk = parse_risk_table(*r_node->as_table(), section_name + ".risk.", session_instrument);
            }
            sum_quote = amount_add(sum_quote, entry.initial_quote_atoms);
            sum_base = amount_add(sum_base, entry.initial_base_atoms);
            sum_cost = amount_add(sum_cost, entry.initial_base_cost_atoms);
            result.strategies.push_back(std::move(entry));
        }
        const std::string_view q_name = generic_quote ? "quote" : "usdt";
        const std::string_view b_name = generic_base ? "base" : "btc";
        const std::string_view c_name = generic_base ? "base_cost" : "btc_cost";
        if (sum_quote > result.initial_quote_atoms)
            fail("strategies", std::format("allocated {} across [[strategies]] exceeds account.{}", q_name, q_name));
        if (sum_base > result.initial_base_atoms)
            fail("strategies", std::format("allocated {} across [[strategies]] exceeds account.{}", b_name, b_name));
        if (sum_cost > result.initial_base_cost_atoms)
            fail("strategies", std::format("allocated {} across [[strategies]] exceeds account.{}", c_name, c_name));
        if (sum_base == result.initial_base_atoms && sum_cost != result.initial_base_cost_atoms)
            fail("strategies", std::format("allocating all account.{} requires allocating all account.{}", b_name, c_name));
        if (sum_base < result.initial_base_atoms && result.initial_base_cost_atoms > 0 &&
            sum_cost == result.initial_base_cost_atoms)
            fail("strategies", std::format("leaving unallocated account.{} requires leaving positive {}", b_name, c_name));
    }
    if (orders) {
        if (!orders->is_array_of_tables()) fail("orders", "must be [[orders]] tables");
        std::int64_t previous = 0;
        std::set<std::int64_t> ids;
        std::size_t index = 0;
        for (const auto& node : *orders->as_array()) {
            const Section order(*node.as_table(), std::format("orders[{}].", index++),
                {"after_event", "id", "side", "quantity", "max_spend", "type", "price", "post_only"});
            const auto side = order.text("side");
            if (side != "buy" && side != "sell") fail(order.path("side"), "must be \"buy\" or \"sell\"");
            const auto type = order.text_or("type", "market");
            if (type != "market" && type != "limit") fail(order.path("type"), "must be \"market\" or \"limit\"");
            ScriptOrder request{order.get("after_event", whole), {order.get("id", whole),
                side == "buy" ? Side::buy : Side::sell, order.get("quantity", qty_unit), 0}};
            if (type == "limit") {
                // A limit order's budget follows from its price, so it takes no max_spend.
                request.order.type = OrderType::limit;
                request.order.limit_price_atoms = order.get("price", price_unit);
                request.order.post_only = order.flag_or("post_only", false);
                if (request.order.limit_price_atoms <= 0) fail(order.path("price"), "must be positive");
                if (order.has("max_spend")) fail(order.path("max_spend"), "applies to market buys only");
            } else {
                if (order.has("price") || order.has("post_only"))
                    fail(order.path(order.has("price") ? "price" : "post_only"), "applies to limit orders only");
                // A market buy needs a budget including fees; a sell spends base asset, not quote.
                if (side == "buy") request.order.max_spend_quote_atoms = order.get("max_spend", quote_unit);
                else if (order.has("max_spend")) fail(order.path("max_spend"), "applies to market buys only");
            }
            if (request.after_ordinal < 1 || request.after_ordinal < previous)
                fail(order.path("after_event"), "must be positive and nondecreasing");
            if (request.order.id < 1 || !ids.insert(request.order.id).second)
                fail(order.path("id"), "must be positive and unique");
            previous = request.after_ordinal;
            result.orders.push_back(request);
        }
    }
    if (cancels) {
        if (!cancels->is_array_of_tables()) fail("cancels", "must be [[cancels]] tables");
        std::int64_t previous = 0;
        std::size_t index = 0;
        for (const auto& node : *cancels->as_array()) {
            const Section cancel(*node.as_table(), std::format("cancels[{}].", index++), {"after_event", "id"});
            ScriptCancel request{cancel.get("after_event", whole), cancel.get("id", whole)};
            if (request.after_ordinal < 1 || request.after_ordinal < previous)
                fail(cancel.path("after_event"), "must be positive and nondecreasing");
            if (std::none_of(result.orders.begin(), result.orders.end(),
                    [&](const ScriptOrder& order) { return order.order.id == request.order_id; }))
                fail(cancel.path("id"), "must name an order of this config");
            previous = request.after_ordinal;
            result.cancels.push_back(request);
        }
    }
    return result;
}
} // namespace tickforge::app
