#include "session_state.hpp"
#include <toml.hpp>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <sstream>
#include <stdexcept>
#include <string>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace tickforge::app {
namespace {
[[noreturn]] void fail(std::string_view path, std::string_view key, std::string_view message)
{
    throw std::runtime_error(std::format("state '{}' {}: {}", path, key, message));
}

void check_keys(std::string_view path, const toml::table& table, std::string_view prefix,
                std::initializer_list<std::string_view> allowed)
{
    for (const auto& [key, node] : table) {
        static_cast<void>(node);
        if (std::find(allowed.begin(), allowed.end(), key.str()) == allowed.end())
            fail(path, std::string(prefix) + std::string(key.str()), "unknown key");
    }
}

std::int64_t integer_at(std::string_view path, const toml::table& table, std::string_view prefix, std::string_view key)
{
    const auto* node = table.get(key);
    if (!node || !node->is_integer())
        fail(path, std::string(prefix) + std::string(key), "is required and must be an exact integer");
    return node->as_integer()->get();
}

std::optional<std::int64_t> optional_integer(std::string_view path, const toml::table& table, std::string_view prefix,
                                             std::string_view key)
{
    const auto* node = table.get(key);
    if (!node) return std::nullopt;
    if (!node->is_integer()) fail(path, std::string(prefix) + std::string(key), "must be an exact integer");
    return node->as_integer()->get();
}

std::string string_at(std::string_view path, const toml::table& table, std::string_view prefix, std::string_view key)
{
    const auto* node = table.get(key);
    if (!node || !node->is_string() || node->as_string()->get().empty())
        fail(path, std::string(prefix) + std::string(key), "is required and must be a non-empty string");
    return node->as_string()->get();
}

bool bool_at(std::string_view path, const toml::table& table, std::string_view prefix, std::string_view key)
{
    const auto* node = table.get(key);
    if (!node || !node->is_boolean())
        fail(path, std::string(prefix) + std::string(key), "is required and must be true or false");
    return node->as_boolean()->get();
}

std::string_view state_name(execution::TradingState state)
{
    switch (state) {
    case execution::TradingState::normal: return "normal";
    case execution::TradingState::reduce_only: return "reduce_only";
    case execution::TradingState::halted: return "halted";
    }
    return "unknown";
}
execution::RiskSnapshot parse_risk_snapshot(std::string_view path, const toml::table& risk, std::string_view prefix)
{
    execution::RiskSnapshot snap{};
    snap.day_start_equity_quote = integer_at(path, risk, prefix, "day_start_equity_quote_atoms");
    snap.peak_equity_quote = integer_at(path, risk, prefix, "peak_equity_quote_atoms");
    snap.utc_day = optional_integer(path, risk, prefix, "utc_day");
    snap.trigger_equity_quote = optional_integer(path, risk, prefix, "trigger_equity_quote_atoms");

    const auto risk_state = string_at(path, risk, prefix, "state");
    if (risk_state == "normal") snap.state = execution::TradingState::normal;
    else if (risk_state == "reduce_only") snap.state = execution::TradingState::reduce_only;
    else if (risk_state == "halted") snap.state = execution::TradingState::halted;
    else fail(path, std::string(prefix) + "state", "must be \"normal\", \"reduce_only\", or \"halted\"");

    const auto trigger = string_at(path, risk, prefix, "trigger");
    if (trigger == "none") snap.trigger = execution::RiskTrigger::none;
    else if (trigger == "max_loss") snap.trigger = execution::RiskTrigger::max_loss;
    else if (trigger == "max_drawdown") snap.trigger = execution::RiskTrigger::max_drawdown;
    else if (trigger == "order_rate") snap.trigger = execution::RiskTrigger::order_rate;
    else fail(path, std::string(prefix) + "trigger", "must be \"none\", \"max_loss\", \"max_drawdown\", or \"order_rate\"");
    return snap;
}

void write_risk_snapshot(toml::table& out, const execution::RiskSnapshot& snap)
{
    out.insert("day_start_equity_quote_atoms", snap.day_start_equity_quote);
    out.insert("peak_equity_quote_atoms", snap.peak_equity_quote);
    if (snap.utc_day) out.insert("utc_day", *snap.utc_day);
    out.insert("state", std::string(state_name(snap.state)));
    out.insert("trigger", std::string(execution::trigger_name(snap.trigger)));
    if (snap.trigger_equity_quote) out.insert("trigger_equity_quote_atoms", *snap.trigger_equity_quote);
}
} // namespace

std::optional<engine::SessionState> load_session_state_if_exists(std::string_view path,
                                                                 std::string_view expected_symbol)
{
    if (path.empty() || !std::filesystem::exists(path)) return std::nullopt;
    toml::table root;
    try {
        root = toml::parse_file(path);
    } catch (const toml::parse_error& error) {
        const auto& where = error.source().begin;
        throw std::runtime_error(
            std::format("state '{}' line {}, column {}: {}", path, where.line, where.column, error.description()));
    }

    check_keys(path, root, "", {"format", "version", "instrument", "account", "risk", "open_orders", "sub_ledgers", "strategy_risks"});
    if (string_at(path, root, "", "format") != "tickforge-state")
        fail(path, "format", "must be \"tickforge-state\"");
    const auto version = integer_at(path, root, "", "version");
    if (version != 1 && version != 2) fail(path, "version", "must be 1 or 2");
    const std::string saved_symbol = root.contains("instrument") ? string_at(path, root, "", "instrument")
                                                                 : std::string("BTCUSDT");
    if (!expected_symbol.empty() && saved_symbol != expected_symbol)
        fail(path, "instrument", std::format("'{}' does not match session instrument '{}'", saved_symbol, expected_symbol));

    const auto* acc_node = root.get("account");
    if (!acc_node || !acc_node->is_table()) fail(path, "account", "section is required");
    const auto& acc = *acc_node->as_table();
    check_keys(path, acc, "account.", {"initial_equity_quote_atoms", "quote_total_atoms", "quote_reserved_atoms",
        "base_total_atoms", "base_reserved_atoms", "base_cost_quote_atoms", "realized_pnl_quote_atoms",
        "last_order_id", "last_fill_id"});

    engine::SessionState state{};
    state.initial_equity_quote = integer_at(path, acc, "account.", "initial_equity_quote_atoms");
    state.account.balances.quote_total = integer_at(path, acc, "account.", "quote_total_atoms");
    state.account.balances.quote_reserved = integer_at(path, acc, "account.", "quote_reserved_atoms");
    state.account.balances.base_total = integer_at(path, acc, "account.", "base_total_atoms");
    state.account.balances.base_reserved = integer_at(path, acc, "account.", "base_reserved_atoms");
    state.account.position.base_cost_quote = integer_at(path, acc, "account.", "base_cost_quote_atoms");
    state.account.position.realized_pnl_quote = integer_at(path, acc, "account.", "realized_pnl_quote_atoms");
    state.account.last_order_id = integer_at(path, acc, "account.", "last_order_id");
    state.account.last_fill_id = integer_at(path, acc, "account.", "last_fill_id");

    const auto* risk_node = root.get("risk");
    if (!risk_node || !risk_node->is_table()) fail(path, "risk", "section is required");
    const auto& risk = *risk_node->as_table();
    check_keys(path, risk, "risk.", {"day_start_equity_quote_atoms", "peak_equity_quote_atoms", "utc_day",
        "state", "trigger", "trigger_equity_quote_atoms"});
    state.risk = parse_risk_snapshot(path, risk, "risk.");

    if (const auto* subs_node = root.get("sub_ledgers")) {
        if (!subs_node->is_array_of_tables()) fail(path, "sub_ledgers", "must be [[sub_ledgers]] tables");
        std::size_t index = 0;
        for (const auto& item : *subs_node->as_array()) {
            const auto prefix = std::format("sub_ledgers[{}].", index++);
            const auto& sub = *item.as_table();
            check_keys(path, sub, prefix, {"id", "quote_total_atoms", "quote_reserved_atoms",
                "base_total_atoms", "base_reserved_atoms", "base_cost_quote_atoms", "realized_pnl_quote_atoms"});
            state.account.sub_ledgers.push_back({
                string_at(path, sub, prefix, "id"),
                {
                    integer_at(path, sub, prefix, "quote_total_atoms"),
                    integer_at(path, sub, prefix, "quote_reserved_atoms"),
                    integer_at(path, sub, prefix, "base_total_atoms"),
                    integer_at(path, sub, prefix, "base_reserved_atoms"),
                },
                {
                    integer_at(path, sub, prefix, "base_cost_quote_atoms"),
                    integer_at(path, sub, prefix, "realized_pnl_quote_atoms"),
                },
            });
        }
    }

    if (const auto* srisk_node = root.get("strategy_risks")) {
        if (!srisk_node->is_array_of_tables()) fail(path, "strategy_risks", "must be [[strategy_risks]] tables");
        std::size_t index = 0;
        for (const auto& item : *srisk_node->as_array()) {
            const auto prefix = std::format("strategy_risks[{}].", index++);
            const auto& sr = *item.as_table();
            check_keys(path, sr, prefix, {"id", "initial_equity_quote_atoms", "day_start_equity_quote_atoms",
                "peak_equity_quote_atoms", "utc_day", "state", "trigger", "trigger_equity_quote_atoms"});
            state.strategy_risks.push_back({
                string_at(path, sr, prefix, "id"),
                integer_at(path, sr, prefix, "initial_equity_quote_atoms"),
                parse_risk_snapshot(path, sr, prefix),
            });
        }
    }

    if (const auto* orders_node = root.get("open_orders")) {
        if (!orders_node->is_array_of_tables()) fail(path, "open_orders", "must be [[open_orders]] tables");
        std::size_t index = 0;
        for (const auto& item : *orders_node->as_array()) {
            const auto prefix = std::format("open_orders[{}].", index++);
            const auto& ord = *item.as_table();
            check_keys(path, ord, prefix, {"id", "subledger", "signal", "side", "quantity_atoms",
                "max_spend_quote_atoms", "limit_price_atoms", "post_only", "remaining_quantity_atoms",
                "budget_left_quote_atoms", "filled_quantity_atoms", "fee_quote_atoms"});
            const auto side_str = string_at(path, ord, prefix, "side");
            if (side_str != "buy" && side_str != "sell") fail(path, prefix + "side", "must be \"buy\" or \"sell\"");
            const Side side = side_str == "buy" ? Side::buy : Side::sell;
            std::string subledger;
            if (ord.contains("subledger")) subledger = string_at(path, ord, prefix, "subledger");

            Order order{};
            order.id = integer_at(path, ord, prefix, "id");
            order.side = side;
            order.quantity_atoms = integer_at(path, ord, prefix, "quantity_atoms");
            order.max_spend_quote_atoms = integer_at(path, ord, prefix, "max_spend_quote_atoms");
            order.type = OrderType::limit;
            order.limit_price_atoms = integer_at(path, ord, prefix, "limit_price_atoms");
            order.post_only = bool_at(path, ord, prefix, "post_only");

            execution::RestingOrderState resting{
                order,
                integer_at(path, ord, prefix, "remaining_quantity_atoms"),
                integer_at(path, ord, prefix, "budget_left_quote_atoms"),
                integer_at(path, ord, prefix, "filled_quantity_atoms"),
                integer_at(path, ord, prefix, "fee_quote_atoms"),
                subledger,
            };
            state.open_orders.push_back({resting, string_at(path, ord, prefix, "signal")});
            state.account.open_reservations.push_back(
                {order.id, side, resting.remaining_quantity_atoms, resting.budget_left_quote_atoms, subledger});
        }
    }
    return state;
}

void save_session_state(std::string_view path, const engine::SessionState& state, std::string_view symbol)
{
    if (path.empty()) return;
    toml::table root;
    root.insert("format", "tickforge-state");
    root.insert("version", std::int64_t{2});
    root.insert("instrument", std::string(symbol));

    toml::table acc;
    acc.insert("initial_equity_quote_atoms", state.initial_equity_quote);
    acc.insert("quote_total_atoms", state.account.balances.quote_total);
    acc.insert("quote_reserved_atoms", state.account.balances.quote_reserved);
    acc.insert("base_total_atoms", state.account.balances.base_total);
    acc.insert("base_reserved_atoms", state.account.balances.base_reserved);
    acc.insert("base_cost_quote_atoms", state.account.position.base_cost_quote);
    acc.insert("realized_pnl_quote_atoms", state.account.position.realized_pnl_quote);
    acc.insert("last_order_id", state.account.last_order_id);
    acc.insert("last_fill_id", state.account.last_fill_id);
    root.insert("account", std::move(acc));

    toml::table risk;
    write_risk_snapshot(risk, state.risk);
    root.insert("risk", std::move(risk));

    if (!state.account.sub_ledgers.empty()) {
        toml::array subs;
        for (const auto& sub : state.account.sub_ledgers) {
            toml::table t;
            t.insert("id", sub.id);
            t.insert("quote_total_atoms", sub.balances.quote_total);
            t.insert("quote_reserved_atoms", sub.balances.quote_reserved);
            t.insert("base_total_atoms", sub.balances.base_total);
            t.insert("base_reserved_atoms", sub.balances.base_reserved);
            t.insert("base_cost_quote_atoms", sub.position.base_cost_quote);
            t.insert("realized_pnl_quote_atoms", sub.position.realized_pnl_quote);
            subs.push_back(std::move(t));
        }
        root.insert("sub_ledgers", std::move(subs));
    }

    if (!state.strategy_risks.empty()) {
        toml::array srisks;
        for (const auto& sr : state.strategy_risks) {
            toml::table t;
            t.insert("id", sr.id);
            t.insert("initial_equity_quote_atoms", sr.initial_equity_quote);
            write_risk_snapshot(t, sr.risk);
            srisks.push_back(std::move(t));
        }
        root.insert("strategy_risks", std::move(srisks));
    }

    if (!state.open_orders.empty()) {
        toml::array orders;
        for (const auto& item : state.open_orders) {
            const auto& r = item.order;
            toml::table ord;
            ord.insert("id", r.order.id);
            if (!r.subledger.empty()) ord.insert("subledger", r.subledger);
            ord.insert("signal", item.signal);
            ord.insert("side", r.order.side == Side::buy ? "buy" : "sell");
            ord.insert("quantity_atoms", r.order.quantity_atoms);
            ord.insert("max_spend_quote_atoms", r.order.max_spend_quote_atoms);
            ord.insert("limit_price_atoms", r.order.limit_price_atoms);
            ord.insert("post_only", r.order.post_only);
            ord.insert("remaining_quantity_atoms", r.remaining_quantity_atoms);
            ord.insert("budget_left_quote_atoms", r.budget_left_quote_atoms);
            ord.insert("filled_quantity_atoms", r.filled_quantity_atoms);
            ord.insert("fee_quote_atoms", r.fee_quote_atoms);
            orders.push_back(std::move(ord));
        }
        root.insert("open_orders", std::move(orders));
    }

    std::ostringstream out;
    out << "# Persisted ledger, risk, and resting-order state for `tickforge --state`.\n" << root << '\n';
    const auto text = out.str();

    const std::string target(path);
    const std::string tmp = target + ".tmp";
    std::FILE* file = std::fopen(tmp.c_str(), "wb");
    if (!file) throw std::runtime_error(std::format("cannot write state '{}': {}", tmp, std::strerror(errno)));
    const bool wrote = std::fwrite(text.data(), 1, text.size(), file) == text.size() && std::fflush(file) == 0;
#ifdef _WIN32
    const bool synced = wrote && _commit(_fileno(file)) == 0;
#else
    const bool synced = wrote && fsync(fileno(file)) == 0;
#endif
    const bool closed = std::fclose(file) == 0;
    if (!wrote || !synced || !closed) {
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        throw std::runtime_error(std::format("failed to flush state '{}'", tmp));
    }
    std::filesystem::rename(tmp, target);
}

} // namespace tickforge::app
