#include "paper_export.hpp"
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tickforge::app {
namespace {
// RFC 4180 quoting only when needed; paths and reasons may contain commas.
std::string csv(std::string_view text)
{
    if (text.find_first_of(",\"\r\n") == std::string_view::npos) return std::string(text);
    std::string quoted = "\"";
    for (const char c : text) {
        if (c == '"') quoted += '"';
        quoted += c;
    }
    return quoted + '"';
}

std::string_view status_name(OrderStatus status)
{
    switch (status) {
    case OrderStatus::rejected: return "rejected";
    case OrderStatus::filled: return "filled";
    case OrderStatus::partially_filled: return "partially_filled";
    case OrderStatus::cancelled: return "cancelled";
    case OrderStatus::open: return "open";
    }
    return "unknown";
}

std::string_view side_name(Side side) { return side == Side::buy ? "buy" : "sell"; }

std::string_view interruption_name(execution::Interruption interruption)
{
    switch (interruption) {
    case execution::Interruption::none: return "none";
    case execution::Interruption::no_trusted_book: return "no_trusted_book";
    case execution::Interruption::session_ended: return "session_ended";
    case execution::Interruption::self_trade: return "self_trade";
    }
    return "unknown";
}

void write(std::FILE* file, std::string_view text)
{
    if (std::fwrite(text.data(), 1, text.size(), file) != text.size())
        throw std::runtime_error("report write failed");
}
} // namespace

PaperExport::PaperExport(std::string_view prefix, bool multi_strategy)
    : multi_strategy_(multi_strategy), orders_path_(std::format("{}-orders.csv", prefix)),
      fills_path_(std::format("{}-fills.csv", prefix)), markouts_path_(std::format("{}-markouts.csv", prefix)),
      strategies_path_(multi_strategy ? std::format("{}-strategies.csv", prefix) : std::string{}),
      summary_path_(std::format("{}-summary.csv", prefix))
{
    for (const auto* path : {&orders_path_, &fills_path_, &markouts_path_, &summary_path_})
        if (std::filesystem::exists(*path)) throw std::runtime_error(std::format("report '{}' already exists", *path));
    if (multi_strategy_ && std::filesystem::exists(strategies_path_))
        throw std::runtime_error(std::format("report '{}' already exists", strategies_path_));
    const auto create = [](const std::string& path) {
        File file(std::fopen(path.c_str(), "wx"));
        if (!file) throw std::runtime_error(std::format("cannot create new report '{}': {}", path, std::strerror(errno)));
        return file;
    };
    orders_ = create(orders_path_);
    fills_ = create(fills_path_);
    markouts_ = create(markouts_path_);
    // Times are recorded session offsets: submission, execution at the venue, report to us.
    write(orders_.get(), "submitted_event_ordinal,submitted_ns,order_id,strategy,signal,side,type,limit_price_atoms,post_only,"
        "quantity_atoms,max_spend_quote_atoms,accepted,status,filled_quantity_atoms,remaining_quantity_atoms,fill_count,"
        "fee_quote_atoms,quote_total_atoms,base_total_atoms,cost_basis_quote_atoms,realized_pnl_quote_atoms,"
        "executed_ns,reported_ns,interruption,reason\n");
    write(fills_.get(), "submitted_event_ordinal,submitted_ns,order_id,fill_id,strategy,side,price_atoms,quantity_atoms,"
        "quote_atoms,fee_quote_atoms,executed_ns,liquidity,source,entry_queue_atoms,level_share_ppm,since_gap_ns\n");
    // Signed quote atoms for the fill quantity; empty when the session ended first.
    write(markouts_.get(), "fill_id,order_id,strategy,side,liquidity,price_atoms,quantity_atoms,executed_ns,"
        "markout_1s_quote_atoms,markout_10s_quote_atoms,markout_60s_quote_atoms\n");
}

void PaperExport::order(const EventTime& submitted, std::string_view strategy, std::string_view signal,
                        const execution::OrderReport& report)
{
    const auto& result = report.result;
    auto& fill_count = fill_counts_[report.order.id];
    for (const auto& fill : result.fills) {
        ++fill_count;
        const auto found = std::find_if(report.diagnostics.begin(), report.diagnostics.end(),
            [&](const execution::FillDiagnostic& note) { return note.fill_id == fill.id; });
        std::string evidence = ",,,";
        if (found != report.diagnostics.end()) {
            const bool resting = found->source != execution::FillSource::take;
            evidence = std::format("{},{},{},{}", execution::source_name(found->source),
                resting ? std::format("{}", found->entry_queue_atoms) : std::string(),
                resting ? std::format("{}", found->level_share_ppm) : std::string(),
                found->since_gap_ns ? std::format("{}", *found->since_gap_ns) : std::string());
        }
        write(fills_.get(), std::format("{},{},{},{},{},{},{},{},{},{},{},{},{}\n", submitted.ordinal,
            submitted.receive_elapsed_ns, fill.order_id, fill.id, csv(strategy), side_name(fill.side), fill.price_atoms,
            fill.quantity_atoms, fill.quote_atoms, fill.fee_quote_atoms, report.executed_ns,
            fill.liquidity == Liquidity::maker ? "maker" : "taker", evidence));
    }
    if (!report.final) return;
    const auto& order = report.order;
    const auto& balances = report.final_balances;
    const auto time = [&](std::int64_t value) { return report.accepted ? std::format("{}", value) : std::string(); };
    write(orders_.get(), std::format("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}\n",
        submitted.ordinal, submitted.receive_elapsed_ns, order.id, csv(strategy), signal, side_name(order.side),
        order.type == OrderType::limit ? "limit" : "market",
        order.type == OrderType::limit ? std::format("{}", order.limit_price_atoms) : std::string(),
        order.post_only ? 1 : 0, order.quantity_atoms, order.max_spend_quote_atoms, report.accepted ? 1 : 0,
        status_name(result.status), report.filled_quantity_atoms, result.remaining_quantity_atoms, fill_count,
        report.fee_quote_atoms, balances.quote_total, balances.base_total,
        report.final_position.base_cost_quote, report.final_position.realized_pnl_quote,
        time(report.executed_ns), time(report.reported_ns), interruption_name(report.interruption), csv(result.reason)));
    fill_counts_.erase(order.id);
}

void PaperExport::markout(const MarkoutRow& row)
{
    const auto value = [](std::optional<std::int64_t> v) { return v ? std::format("{}", *v) : std::string(); };
    const auto& fill = row.fill;
    write(markouts_.get(), std::format("{},{},{},{},{},{},{},{},{},{},{}\n", fill.id, fill.order_id, csv(row.strategy),
        side_name(fill.side), fill.liquidity == Liquidity::maker ? "maker" : "taker", fill.price_atoms,
        fill.quantity_atoms, row.executed_ns, value(row.quote_atoms[0]), value(row.quote_atoms[1]),
        value(row.quote_atoms[2])));
}

void PaperExport::complete(std::string_view command, std::string_view session, std::string_view scenario_path,
                           const PaperScenario& scenario, const engine::Session& engine_session,
                           const PaperTotals& totals, const Markouts& markouts)
{
    const bool multi_inst = scenario.config.instrument_count() > 1;
    const auto& spec = scenario.config.instrument;
    const auto hspec = scenario.home_spec();
    const auto& account = engine_session.account();
    const auto mark = engine_session.mark();
    const auto& risk = engine_session.risk();

    for (auto* file : {&orders_, &fills_, &markouts_})
        if (std::fclose(file->release()) != 0) throw std::runtime_error("report close failed");

    if (multi_strategy_) {
        File strat_file(std::fopen(strategies_path_.c_str(), "wx"));
        if (!strat_file)
            throw std::runtime_error(std::format("cannot create new report '{}': {}", strategies_path_, std::strerror(errno)));
        write(strat_file.get(),
            "strategy,type,initial_quote_atoms,initial_base_atoms,initial_base_cost_quote_atoms,"
            "initial_equity_quote_atoms,max_position_quantity_atoms,max_loss_quote_atoms,max_drawdown_quote_atoms,"
            "max_orders_per_minute,requests,rejected,fills,maker_fills,fees_quote_atoms,quote_total_atoms,"
            "quote_reserved_atoms,base_total_atoms,base_reserved_atoms,cost_basis_quote_atoms,realized_pnl_quote_atoms,"
            "market_value_quote_atoms,unrealized_pnl_quote_atoms,total_pnl_quote_atoms,equity_quote_atoms,"
            "risk_state,risk_trigger,peak_equity_quote_atoms\n");
        const auto views = engine_session.strategies();
        for (std::size_t i = 0; i < views.size(); ++i) {
            const auto& v = views[i];
            const auto& cfg = scenario.strategies[i];
            const auto& b = v.ledger.balances;
            const auto& p = v.ledger.position;
            const auto stat_it = totals.by_strategy.find(v.id);
            const StrategyTotals st = stat_it != totals.by_strategy.end() ? stat_it->second : StrategyTotals{};
            std::optional<accounting::Valuation> sub_val;
            bool sub_flat = false;
            if (account.multi_asset()) {
                sub_val = engine_session.valuation(v.id);
                sub_flat = account.flat_in_home(v.id);
            } else {
                if (mark) sub_val = accounting::value_at(b, p, mark->price_atoms, spec);
                sub_flat = b.base_total == 0;
            }
            const auto sub_field = [&](auto member, std::int64_t flat_val) {
                return sub_val ? std::format("{}", (*sub_val).*member)
                     : sub_flat ? std::format("{}", flat_val) : std::string();
            };
            const auto r_state = v.risk.state() == execution::TradingState::normal ? "normal"
                : v.risk.state() == execution::TradingState::reduce_only ? "reduce_only" : "halted";
            write(strat_file.get(), std::format(
                "{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}\n",
                csv(v.id), csv(cfg.strategy_type), cfg.initial_quote_atoms, cfg.initial_base_atoms,
                cfg.initial_base_cost_atoms, v.initial_equity,
                cfg.max_position_quantity_atoms ? std::format("{}", *cfg.max_position_quantity_atoms) : std::string(),
                cfg.risk.max_loss_quote, cfg.risk.max_drawdown_quote, cfg.risk.max_orders_per_minute,
                st.requests, st.rejected, st.fills, st.maker_fills, st.fees,
                b.quote_total, b.quote_reserved, b.base_total, b.base_reserved, p.base_cost_quote, p.realized_pnl_quote,
                sub_field(&accounting::Valuation::market_value_quote, 0),
                sub_field(&accounting::Valuation::unrealized_pnl_quote, 0),
                sub_field(&accounting::Valuation::total_pnl_quote, p.realized_pnl_quote),
                sub_field(&accounting::Valuation::equity_quote, b.quote_total),
                r_state, execution::trigger_name(v.risk.trigger()), v.risk.peak_equity()));
        }
        if (std::fclose(strat_file.release()) != 0) throw std::runtime_error("report close failed");
    }

    std::vector<std::pair<std::string, std::string>> rows;
    const auto add = [&](std::string key, auto value) { rows.emplace_back(std::move(key), std::format("{}", value)); };
    add("format", "tickforge-paper-summary");
    add("version", 7);
    add("command", command);
    add("session", csv(session));
    add("config", csv(scenario_path));
    add("overrides", csv(overrides_text(scenario.overrides)));
    add("instrument", spec.symbol);
    if (multi_inst) {
        std::string inst_list;
        for (const auto& s : scenario.config.instruments) inst_list += (inst_list.empty() ? "" : ";") + s.symbol;
        add("instruments", csv(inst_list));
        add("home_asset", scenario.home_asset);
    }
    add("base_asset", spec.base_asset);
    add("quote_asset", multi_inst ? hspec.quote_asset : spec.quote_asset);
    add("price_scale", spec.price_scale());
    add("quantity_scale", spec.quantity_scale());
    add("quote_scale", multi_inst ? hspec.quote_scale() : spec.quote_scale());
    add("price_tick_atoms", spec.price_tick_atoms);
    add("min_quantity_atoms", spec.min_quantity_atoms);
    add("min_notional_quote_atoms", spec.min_notional_quote_atoms);
    add("initial_quote_atoms", scenario.initial_quote_atoms);
    add("initial_base_atoms", scenario.initial_base_atoms);
    add("initial_base_cost_quote_atoms", scenario.initial_base_cost_atoms);
    add("fee_ppm", scenario.config.fee_ppm);
    add("maker_fee_ppm", scenario.config.maker_fee_ppm);
    add("queue_model", execution::queue_model_name(scenario.config.queue_model));
    add("stp", execution::stp_name(scenario.config.stp));
    add("quantity_step_atoms", scenario.config.quantity_step_atoms);
    add("max_order_quantity_atoms", scenario.config.max_order_quantity_atoms);
    add("max_position_quantity_atoms", scenario.config.max_position_quantity_atoms);
    add("stale_after_ns", scenario.config.stale_after_ns);
    add("order_latency_ns", scenario.config.order_latency_ns);
    add("report_latency_ns", scenario.config.report_latency_ns);
    add("max_loss_quote_atoms", scenario.risk.max_loss_quote);
    add("max_drawdown_quote_atoms", scenario.risk.max_drawdown_quote);
    add("max_orders_per_minute", scenario.risk.max_orders_per_minute);
    if (!scenario.strategies.empty()) {
        add("strategy", "multi");
        add("strategy_count", scenario.strategies.size());
    } else if (const auto& a = scenario.cross_arb) {
        add("strategy", scenario.strategy_type);
        add("anchor_instrument", a->anchor_spec.symbol);
        add("target_instrument", a->target_spec.symbol);
        add("cross_instrument", a->cross_spec.symbol);
        add("trade_quote_atoms", a->trade_quote_atoms);
        add("min_edge_ppm", a->min_edge_ppm);
        add("cooldown_ns", a->cooldown_ns);
    } else if (const auto& l = scenario.lead_lag) {
        add("strategy", scenario.strategy_type);
        add("leader_instrument", l->leader_spec.symbol);
        add("follower_instrument", l->follower_spec.symbol);
        add("window_ns", l->window_ns);
        add("signal_ppm", l->signal_ppm);
        add("lag_ppm", l->lag_ppm);
        add("take_profit_ppm", l->take_profit_ppm);
        add("strategy_quantity_atoms", l->quantity_atoms);
        add("buy_budget_quote_atoms", l->buy_budget_quote_atoms);
        add("stop_loss_ppm", l->stop_loss_ppm);
        add("cooldown_ns", l->cooldown_ns);
        add("max_hold_ns", l->max_hold_ns);
        add("max_gap_ns", l->max_gap_ns);
    } else if (const auto& m = scenario.mean_reversion) {
        add("strategy", scenario.strategy_type);
        add("window_ns", m->window_ns);
        add("entry_below_ppm", m->entry_below_ppm);
        add("take_profit_ppm", m->take_profit_ppm);
        if (scenario.strategy_type == "mean_reversion_maker") add("reprice_ppm", m->reprice_ppm);
        add("strategy_quantity_atoms", m->quantity_atoms);
        add("buy_budget_quote_atoms", m->buy_budget_quote_atoms);
        add("stop_loss_ppm", m->stop_loss_ppm);
        add("cooldown_ns", m->cooldown_ns);
        add("max_gap_ns", m->max_gap_ns);
    } else if (const auto& w = scenario.wasm_strategy) {
        add("strategy", csv(scenario.strategy_type));
        add("wasm_module", csv(w->wasm_path.filename().string()));
        add("strategy_source", csv(w->display_name));
        add("max_memory_kb", w->max_memory_kb);
    } else if (const auto& s = scenario.strategy) {
        add("strategy", scenario.strategy_type);
        add("buy_price_atoms", s->buy_price_atoms);
        add("sell_price_atoms", s->sell_price_atoms);
        add("strategy_quantity_atoms", s->quantity_atoms);
        add("buy_budget_quote_atoms", s->buy_budget_quote_atoms);
        add("stop_loss_ppm", s->stop_loss_ppm);
        add("cooldown_ns", s->cooldown_ns);
    } else {
        add("strategy", "script");
        add("script_orders", scenario.orders.size());
        add("script_cancels", scenario.cancels.size());
    }
    add("events", totals.events);
    add("requests", totals.requests);
    add("rejected", totals.rejected);
    add("fills", totals.fills);
    add("fees_quote_atoms", totals.fees);
    add("maker_fills", totals.maker_fills);
    add("cancelled_no_trusted_book", totals.cancelled_no_book);
    add("cancelled_session_ended", totals.cancelled_at_end);
    add("cancelled_self_trade", totals.cancelled_self_trade);
    for (const auto source : {execution::FillSource::take, execution::FillSource::trade_through,
                              execution::FillSource::book_cross, execution::FillSource::queue})
        add(std::format("fills_{}", execution::source_name(source)), totals.fill_stats.by_source[static_cast<std::size_t>(source)]);
    add("fills_near_data_gap", totals.fill_stats.near_gap);
    add("max_level_share_ppm", totals.fill_stats.max_level_share_ppm);
    for (const auto liquidity : {Liquidity::taker, Liquidity::maker}) {
        const std::string_view name = liquidity == Liquidity::maker ? "maker" : "taker";
        for (std::size_t h = 0; h < markout_horizons_ns.size(); ++h) {
            const auto& total = markouts.total(liquidity, h);
            const auto label = std::format("{}_markout_{}s", name, markout_horizons_ns[h] / 1000000000);
            add(label + "_fills", total.fills);
            add(label + "_quantity_atoms", total.quantity_atoms);
            add(label + "_quote_atoms", total.quote_atoms);
        }
    }
    const auto& balances = account.balances();
    const auto& position = account.position();
    add("quote_total_atoms", balances.quote_total);
    add("base_total_atoms", balances.base_total);
    add("cost_basis_quote_atoms", position.base_cost_quote);
    add("realized_pnl_quote_atoms", position.realized_pnl_quote);
    if (account.multi_asset()) {
        for (const auto& [asset_name, h] : account.assets()) {
            add(std::format("wallet_{}_total_atoms", asset_name), h.total);
            if (asset_name != account.home_asset())
                add(std::format("wallet_{}_cost_basis_home_atoms", asset_name), h.cost_basis_home);
        }
    }
    std::optional<accounting::Valuation> value;
    bool flat = false;
    if (account.multi_asset()) {
        value = engine_session.valuation();
        flat = account.flat_in_home();
    } else {
        if (mark) value = accounting::value_at(account, mark->price_atoms, spec);
        flat = balances.base_total == 0;
    }
    const auto field = [&](auto member, std::int64_t flat_value) {
        return value ? std::format("{}", (*value).*member) : flat ? std::format("{}", flat_value) : std::string();
    };
    rows.emplace_back("mark_price_atoms", mark ? std::format("{}", mark->price_atoms) : std::string());
    rows.emplace_back("mark_event_ordinal", mark ? std::format("{}", mark->ordinal) : std::string());
    rows.emplace_back("market_value_quote_atoms", field(&accounting::Valuation::market_value_quote, 0));
    rows.emplace_back("unrealized_pnl_quote_atoms", field(&accounting::Valuation::unrealized_pnl_quote, 0));
    rows.emplace_back("total_pnl_quote_atoms", field(&accounting::Valuation::total_pnl_quote, position.realized_pnl_quote));
    rows.emplace_back("equity_quote_atoms", field(&accounting::Valuation::equity_quote, balances.quote_total));
    const auto optional = [](std::optional<std::int64_t> value) { return value ? std::format("{}", *value) : std::string(); };
    add("risk_state", risk.state() == execution::TradingState::normal ? "normal"
        : risk.state() == execution::TradingState::reduce_only ? "reduce_only" : "halted");
    add("risk_trigger", execution::trigger_name(risk.trigger()));
    rows.emplace_back("risk_event_ordinal", optional(totals.risk_event));
    rows.emplace_back("risk_triggered_ns", optional(risk.triggered_ns()));
    rows.emplace_back("risk_trigger_equity_quote_atoms", optional(risk.trigger_equity()));
    add("peak_equity_quote_atoms", risk.peak_equity());
    add("orders_file", csv(std::filesystem::path(orders_path_).filename().string()));
    add("fills_file", csv(std::filesystem::path(fills_path_).filename().string()));
    add("markouts_file", csv(std::filesystem::path(markouts_path_).filename().string()));
    if (multi_strategy_) add("strategies_file", csv(std::filesystem::path(strategies_path_).filename().string()));
    add("status", "complete");

    File summary(std::fopen(summary_path_.c_str(), "wx"));
    if (!summary) throw std::runtime_error(std::format("cannot create new report '{}': {}", summary_path_, std::strerror(errno)));
    write(summary.get(), "key,value\n");
    for (const auto& [key, text] : rows) write(summary.get(), std::format("{},{}\n", key, text));
    if (std::fclose(summary.release()) != 0) throw std::runtime_error("report close failed");
}
} // namespace tickforge::app
