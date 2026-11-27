#include "paper_scenario.hpp"
#include <tickforge/core/amounts.hpp>
#include <tickforge/core/units.hpp>
#include <toml.hpp>
#include <algorithm>
#include <format>
#include <initializer_list>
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

execution::RiskLimits parse_risk_table(const toml::table& table, std::string prefix)
{
    const Section risk(table, std::move(prefix), {"max_loss", "max_drawdown", "max_orders_per_minute"});
    return {
        risk.get_or("max_loss", parse_quote, "0"),
        risk.get_or("max_drawdown", parse_quote, "0"),
        risk.get_or("max_orders_per_minute", whole, "0"),
    };
}

void parse_strategy_policy(const toml::table& table, std::string section_name, const execution::PaperConfig& exec_cfg,
                           std::initializer_list<std::string_view> extra_keys, std::string& out_type,
                           std::optional<strategy::ThresholdConfig>& out_threshold,
                           std::optional<strategy::MeanReversionConfig>& out_mean_reversion)
{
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
            section.get("quantity", parse_quantity), section.get("buy_budget", parse_quote),
            exec_cfg.quantity_step_atoms, exec_cfg.fee_ppm,
            section.get_or("stop_loss", parse_percent_ppm, "0%"), section.get_or("cooldown", parse_duration_ns, "0s"),
            section.get_or("max_gap", parse_duration_ns, "10s"), exec_cfg.maker_fee_ppm,
            maker ? section.get_or("reprice", parse_percent_ppm, "0.05%") : 0};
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
    out_threshold = strategy::ThresholdConfig{section.get("buy_below", parse_price),
        section.get("sell_above", parse_price), section.get("quantity", parse_quantity),
        section.get("buy_budget", parse_quote), exec_cfg.quantity_step_atoms, exec_cfg.fee_ppm,
        section.get_or("stop_loss", parse_percent_ppm, "0%"), section.get_or("cooldown", parse_duration_ns, "0s"),
        exec_cfg.maker_fee_ppm};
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

std::string effective_config_text(std::string_view path, const std::vector<std::string>& overrides)
{
    load_paper_scenario(path, overrides); // the same validation as a run
    std::ostringstream text;
    text << read_config(path, overrides) << '\n';
    return text.str();
}

PaperScenario load_paper_scenario(std::string_view path, const std::vector<std::string>& overrides)
{
    const auto root = read_config(path, overrides);

    PaperScenario result{};
    result.overrides = overrides;
    const Section top(root, "", {"version", "account", "execution", "risk", "strategy", "strategies", "orders", "cancels"});
    if (top.get("version", whole) != 1) fail("version", "only version 1 is supported");

    const auto* account_table = subtable(root, "account");
    if (!account_table) fail("account", "section is required");
    const Section account(*account_table, "account.", {"usdt", "btc", "btc_cost"});
    result.initial_quote_atoms = account.get("usdt", parse_quote);
    result.initial_base_atoms = account.get_or("btc", parse_quantity, "0");
    // Initial BTC needs an explicit cost so that selling it never shows a fictitious profit.
    if (result.initial_base_atoms > 0 && !account.has("btc_cost")) fail("account.btc_cost", "is required with initial BTC");
    result.initial_base_cost_atoms = account.get_or("btc_cost", parse_quote, "0");
    if (result.initial_base_atoms == 0 && result.initial_base_cost_atoms != 0)
        fail("account.btc_cost", "requires initial BTC");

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
    result.config.quantity_step_atoms = execution.get("quantity_step", parse_quantity);
    result.config.max_order_quantity_atoms = execution.get("max_order", parse_quantity);
    result.config.max_position_quantity_atoms = execution.get("max_position", parse_quantity);
    result.config.stale_after_ns = execution.get("stale_after", parse_duration_ns);
    result.config.order_latency_ns = execution.get_or("order_latency", parse_duration_ns, "0s");
    result.config.report_latency_ns = execution.get_or("report_latency", parse_duration_ns, "0s");
    try {
        execution::validate_config(result.config);
    } catch (const std::invalid_argument&) {
        fail("execution", "fee must be at most 100% and the step and limits must be positive");
    }

    if (const auto* risk_table = subtable(root, "risk")) result.risk = parse_risk_table(*risk_table, "risk.");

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
                                  {"id", "usdt", "btc", "btc_cost", "max_position", "risk"},
                                  entry.strategy_type, entry.strategy, entry.mean_reversion);

            // Re-read the strategy entry's allocation and optional risk fields via a helper view.
            std::vector<std::string_view> all_keys;
            for (const auto& [k, v] : entry_table) { static_cast<void>(v); all_keys.push_back(k.str()); }
            const Section alloc(entry_table, section_name + ".", std::move(all_keys));
            entry.initial_quote_atoms = alloc.get("usdt", parse_quote);
            entry.initial_base_atoms = alloc.get_or("btc", parse_quantity, "0");
            if (entry.initial_base_atoms > 0 && !alloc.has("btc_cost"))
                fail(section_name + ".btc_cost", "is required with initial BTC");
            entry.initial_base_cost_atoms = alloc.get_or("btc_cost", parse_quote, "0");
            if (entry.initial_base_atoms == 0 && entry.initial_base_cost_atoms != 0)
                fail(section_name + ".btc_cost", "requires initial BTC");
            if (alloc.has("max_position")) {
                const auto max_pos = alloc.get("max_position", parse_quantity);
                if (max_pos <= 0) fail(section_name + ".max_position", "must be positive");
                entry.max_position_quantity_atoms = max_pos;
            }
            if (const auto* r_node = entry_table.get("risk")) {
                if (!r_node->is_table()) fail(section_name + ".risk", "must be a table");
                entry.risk = parse_risk_table(*r_node->as_table(), section_name + ".risk.");
            }
            sum_quote = amount_add(sum_quote, entry.initial_quote_atoms);
            sum_base = amount_add(sum_base, entry.initial_base_atoms);
            sum_cost = amount_add(sum_cost, entry.initial_base_cost_atoms);
            result.strategies.push_back(std::move(entry));
        }
        if (sum_quote > result.initial_quote_atoms)
            fail("strategies", "allocated usdt across [[strategies]] exceeds account.usdt");
        if (sum_base > result.initial_base_atoms)
            fail("strategies", "allocated btc across [[strategies]] exceeds account.btc");
        if (sum_cost > result.initial_base_cost_atoms)
            fail("strategies", "allocated btc_cost across [[strategies]] exceeds account.btc_cost");
        if (sum_base == result.initial_base_atoms && sum_cost != result.initial_base_cost_atoms)
            fail("strategies", "allocating all account.btc requires allocating all account.btc_cost");
        if (sum_base < result.initial_base_atoms && result.initial_base_cost_atoms > 0 &&
            sum_cost == result.initial_base_cost_atoms)
            fail("strategies", "leaving unallocated account.btc requires leaving positive btc_cost");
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
                side == "buy" ? Side::buy : Side::sell, order.get("quantity", parse_quantity), 0}};
            if (type == "limit") {
                // A limit order's budget follows from its price, so it takes no max_spend.
                request.order.type = OrderType::limit;
                request.order.limit_price_atoms = order.get("price", parse_price);
                request.order.post_only = order.flag_or("post_only", false);
                if (request.order.limit_price_atoms <= 0) fail(order.path("price"), "must be positive");
                if (order.has("max_spend")) fail(order.path("max_spend"), "applies to market buys only");
            } else {
                if (order.has("price") || order.has("post_only"))
                    fail(order.path(order.has("price") ? "price" : "post_only"), "applies to limit orders only");
                // A market buy needs a budget including fees; a sell spends BTC, not USDT.
                if (side == "buy") request.order.max_spend_quote_atoms = order.get("max_spend", parse_quote);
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
