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
    else if (trigger == "manual") snap.trigger = execution::RiskTrigger::manual;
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

std::map<std::string, accounting::AssetHolding, std::less<>> parse_assets_array(
    std::string_view path, const toml::node& node, std::string_view label)
{
    if (!node.is_array_of_tables()) fail(path, label, "must be an array of tables");
    std::map<std::string, accounting::AssetHolding, std::less<>> out;
    std::size_t idx = 0;
    for (const auto& elem : *node.as_array()) {
        const auto prefix = std::format("{}[{}].", label, idx++);
        const auto& t = *elem.as_table();
        check_keys(path, t, prefix, {"asset", "total_atoms", "reserved_atoms", "cost_basis_home_atoms", "decimals"});
        const auto name = string_at(path, t, prefix, "asset");
        const auto dec = integer_at(path, t, prefix, "decimals");
        if (dec < 0 || dec > 18) fail(path, prefix + "decimals", "must be in 0..18");
        accounting::AssetHolding h{
            integer_at(path, t, prefix, "total_atoms"),
            integer_at(path, t, prefix, "reserved_atoms"),
            integer_at(path, t, prefix, "cost_basis_home_atoms"),
            static_cast<int>(dec),
        };
        if (!out.emplace(name, h).second) fail(path, prefix + "asset", "duplicate asset entry");
    }
    return out;
}

toml::array make_assets_array(const std::map<std::string, accounting::AssetHolding, std::less<>>& assets)
{
    toml::array arr;
    for (const auto& [name, h] : assets) {
        toml::table t;
        t.insert("asset", name);
        t.insert("total_atoms", h.total);
        t.insert("reserved_atoms", h.reserved);
        t.insert("cost_basis_home_atoms", h.cost_basis_home);
        t.insert("decimals", static_cast<std::int64_t>(h.decimals));
        arr.push_back(std::move(t));
    }
    return arr;
}

std::string joined_symbols(const std::vector<std::string>& syms)
{
    std::string s;
    for (const auto& x : syms) s += (s.empty() ? "" : ",") + x;
    return s;
}

void write_atomic(std::string_view path, const std::string& text)
{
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
} // namespace

std::optional<engine::SessionState> load_session_state_if_exists(std::string_view path,
                                                                 std::string_view expected_symbol)
{
    std::vector<std::string> expected;
    if (!expected_symbol.empty()) expected.emplace_back(expected_symbol);
    return load_session_state_if_exists(path, expected);
}

std::optional<engine::SessionState> load_session_state_if_exists(std::string_view path,
                                                                 const std::vector<std::string>& expected_symbols)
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

    check_keys(path, root, "", {"format", "version", "instrument", "instruments", "home_asset", "home_decimals",
        "account", "assets", "risk", "open_orders", "sub_ledgers", "strategy_risks"});
    if (string_at(path, root, "", "format") != "tickforge-state")
        fail(path, "format", "must be \"tickforge-state\"");
    const auto version = integer_at(path, root, "", "version");
    if (version != 1 && version != 2 && version != 3) fail(path, "version", "must be 1, 2, or 3");

    std::vector<std::string> saved_symbols;
    if (const auto* insts_node = root.get("instruments")) {
        if (root.contains("instrument")) fail(path, "instruments", "cannot appear alongside 'instrument'");
        if (!insts_node->is_array() || insts_node->as_array()->empty())
            fail(path, "instruments", "must be a non-empty array of symbols");
        for (const auto& elem : *insts_node->as_array()) {
            if (!elem.is_string() || elem.as_string()->get().empty())
                fail(path, "instruments", "must contain non-empty symbol strings");
            saved_symbols.push_back(elem.as_string()->get());
        }
    } else {
        saved_symbols.push_back(root.contains("instrument") ? string_at(path, root, "", "instrument")
                                                            : std::string("BTCUSDT"));
    }

    if (!expected_symbols.empty() && saved_symbols != expected_symbols) {
        if (expected_symbols.size() == 1 && saved_symbols.size() == 1) {
            fail(path, "instrument", std::format("'{}' does not match session instrument '{}'",
                saved_symbols.front(), expected_symbols.front()));
        }
        fail(path, "instruments", std::format("'{}' does not match session instruments '{}'",
            joined_symbols(saved_symbols), joined_symbols(expected_symbols)));
    }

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

    if (root.contains("home_asset")) state.account.home_asset = string_at(path, root, "", "home_asset");
    if (root.contains("home_decimals")) {
        const auto hd = integer_at(path, root, "", "home_decimals");
        if (hd < 0 || hd > 18) fail(path, "home_decimals", "must be in 0..18");
        state.account.home_decimals = static_cast<int>(hd);
    }
    if (const auto* assets_node = root.get("assets"))
        state.account.assets = parse_assets_array(path, *assets_node, "assets");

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
                "base_total_atoms", "base_reserved_atoms", "base_cost_quote_atoms", "realized_pnl_quote_atoms", "assets"});
            accounting::SubLedgerSnapshot snap{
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
            };
            if (const auto* sa = sub.get("assets"))
                snap.assets = parse_assets_array(path, *sa, prefix + "assets");
            state.account.sub_ledgers.push_back(std::move(snap));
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
            check_keys(path, ord, prefix, {"id", "instrument", "subledger", "signal", "side", "quantity_atoms",
                "max_spend_quote_atoms", "limit_price_atoms", "post_only", "remaining_quantity_atoms",
                "budget_left_quote_atoms", "filled_quantity_atoms", "fee_quote_atoms"});
            const auto side_str = string_at(path, ord, prefix, "side");
            if (side_str != "buy" && side_str != "sell") fail(path, prefix + "side", "must be \"buy\" or \"sell\"");
            const Side side = side_str == "buy" ? Side::buy : Side::sell;
            std::string subledger;
            if (ord.contains("subledger")) subledger = string_at(path, ord, prefix, "subledger");
            InstrumentId inst = 0;
            if (const auto inst_val = optional_integer(path, ord, prefix, "instrument")) {
                if (*inst_val < 0 || static_cast<std::size_t>(*inst_val) >= saved_symbols.size())
                    fail(path, prefix + "instrument", "out of range for saved instruments");
                inst = static_cast<InstrumentId>(*inst_val);
            }

            Order order{};
            order.id = integer_at(path, ord, prefix, "id");
            order.side = side;
            order.quantity_atoms = integer_at(path, ord, prefix, "quantity_atoms");
            order.max_spend_quote_atoms = integer_at(path, ord, prefix, "max_spend_quote_atoms");
            order.type = OrderType::limit;
            order.limit_price_atoms = integer_at(path, ord, prefix, "limit_price_atoms");
            order.post_only = bool_at(path, ord, prefix, "post_only");
            order.instrument = inst;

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
                {order.id, side, resting.remaining_quantity_atoms, resting.budget_left_quote_atoms, subledger, inst});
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
    write_atomic(path, out.str());
}

void save_session_state(std::string_view path, const engine::SessionState& state,
                        const std::vector<std::string>& symbols)
{
    if (path.empty()) return;
    if (symbols.size() <= 1 && state.account.assets.empty()) {
        save_session_state(path, state, symbols.empty() ? std::string_view("BTCUSDT") : std::string_view(symbols.front()));
        return;
    }

    toml::table root;
    root.insert("format", "tickforge-state");
    root.insert("version", std::int64_t{3});
    toml::array insts;
    for (const auto& sym : symbols) insts.push_back(sym);
    root.insert("instruments", std::move(insts));
    if (!state.account.home_asset.empty()) {
        root.insert("home_asset", state.account.home_asset);
        root.insert("home_decimals", static_cast<std::int64_t>(state.account.home_decimals));
    }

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

    if (!state.account.assets.empty())
        root.insert("assets", make_assets_array(state.account.assets));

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
            if (!sub.assets.empty()) t.insert("assets", make_assets_array(sub.assets));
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
            ord.insert("instrument", static_cast<std::int64_t>(r.order.instrument));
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
    write_atomic(path, out.str());
}

} // namespace tickforge::app
