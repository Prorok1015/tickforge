#include "paper_reporter.hpp"
#include "paper_export.hpp"
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/console/console.hpp>
#include <format>

namespace tickforge::app {
namespace {
std::string money(std::int64_t atoms, const InstrumentSpec& spec)
{
    return quote_text(atoms, spec);
}
std::string signed_money(std::int64_t atoms, const InstrumentSpec& spec)
{
    return signed_format_atoms(atoms, spec.quote_decimals);
}
void position(const accounting::Balances& balance, const accounting::Position& held, const InstrumentSpec& spec)
{
    const auto average = accounting::average_cost_price(balance, held, spec);
    write_console(std::format("  PNL     | cost basis={} {} | average cost={} | realized={} {}\n",
        money(held.base_cost_quote, spec), spec.quote_asset,
        average ? price_text(*average, spec) + " " + spec.quote_asset
                : std::format("unavailable (no {})", spec.base_asset),
        signed_money(held.realized_pnl_quote, spec), spec.quote_asset));
}
void position_multi(const accounting::Position& held, const InstrumentSpec& pair_spec, const InstrumentSpec& home_spec)
{
    write_console(std::format("  PNL     | {} cost basis={} {} | realized={} {}\n",
        pair_spec.base_asset, money(held.base_cost_quote, home_spec), home_spec.quote_asset,
        signed_money(held.realized_pnl_quote, home_spec), home_spec.quote_asset));
}
std::string_view status(OrderStatus value)
{
    switch (value) {
    case OrderStatus::filled: return "FILLED";
    case OrderStatus::partially_filled: return "PARTIAL (remainder cancelled)";
    case OrderStatus::cancelled: return "CANCELLED";
    case OrderStatus::open: return "OPEN (resting in the book)";
    case OrderStatus::rejected: return "REJECTED";
    }
    return "UNKNOWN";
}
void balances(const accounting::Balances& balance, const InstrumentSpec& spec)
{
    write_console(std::format(
        "  {:<7} | total={} | reserved={} | available={}\n"
        "  {:<7} | total={} | reserved={} | available={}\n",
        spec.quote_asset, money(balance.quote_total, spec), money(balance.quote_reserved, spec),
        money(balance.available_quote(), spec),
        spec.base_asset, quantity_text(balance.base_total, spec), quantity_text(balance.base_reserved, spec),
        quantity_text(balance.available_base(), spec)));
}
} // namespace

std::string money_text(std::int64_t atoms, const InstrumentSpec& spec) { return money(atoms, spec); }
std::string signed_money_text(std::int64_t atoms, const InstrumentSpec& spec) { return signed_money(atoms, spec); }

namespace {
std::string risk_text(const execution::RiskLimits& limits, const InstrumentSpec& spec)
{
    const auto limit = [](std::int64_t value, std::string_view unit) {
        return value == 0 ? std::string("off") : std::format("{} {}", value, unit);
    };
    return std::format("max loss={} | max drawdown={} | max orders/minute={} (losses: sells only; rate: halt)",
        limits.max_loss_quote == 0 ? std::string("off") : money(limits.max_loss_quote, spec) + " " + spec.quote_asset,
        limits.max_drawdown_quote == 0 ? std::string("off")
                                       : money(limits.max_drawdown_quote, spec) + " " + spec.quote_asset,
        limit(limits.max_orders_per_minute, "requests"));
}
} // namespace

std::string overrides_text(const std::vector<std::string>& overrides)
{
    if (overrides.empty()) return "none";
    std::string text;
    for (const auto& assignment : overrides) text += (text.empty() ? "" : "; ") + assignment;
    return text;
}

void paper_header(std::string_view session, std::string_view scenario, const PaperScenario& settings)
{
    if (settings.config.instrument_count() > 1) {
        const auto hspec = settings.home_spec();
        std::string pairs;
        for (const auto& inst : settings.config.instruments)
            pairs += (pairs.empty() ? "" : ", ") + inst.symbol;
        std::string wallet;
        for (const auto& [asset, init] : settings.initial_assets) {
            int dec = hspec.quote_decimals;
            for (const auto& inst : settings.config.instruments) {
                if (inst.base_asset == asset) { dec = inst.quantity_decimals; break; }
                if (inst.quote_asset == asset) { dec = inst.quote_decimals; break; }
            }
            wallet += (wallet.empty() ? "" : " | ") + std::format("{} {}", format_atoms(init.total, dec), asset);
            if (asset != settings.home_asset && init.cost_basis_home > 0)
                wallet += std::format(" (cost {} {})", money(init.cost_basis_home, hspec), hspec.quote_asset);
        }
        write_console(std::format(
            "tickforge | Paper trading (virtual funds only)\n"
            "Market    | {}\n"
            "Pairs     | {} (home valuation asset: {})\n"
            "Config    | {}\nOverrides | {}\n"
            "Execution | per-pair order books and venue filters; unfilled market remainder cancelled\n"
            "Latency   | order={} ns (decision -> execution) | report={} ns (execution -> confirmed result)\n"
            "Fee       | taker {} ppm | maker {} ppm, charged in each pair's quote asset\n"
            "Stale     | stale after={} ns\n"
            "Liquidity | consumed virtually per book; only explicit level updates or snapshots replenish it\n"
            "Risk      | {}\n"
            "Initial   | {}\n"
            "PnL       | multi-asset cost-basis transfer in {}; marked at last trusted bids\n\n",
            session, pairs, settings.home_asset, scenario, overrides_text(settings.overrides),
            settings.config.order_latency_ns, settings.config.report_latency_ns,
            settings.config.fee_ppm, settings.config.maker_fee_ppm, settings.config.stale_after_ns,
            risk_text(settings.risk, hspec), wallet, settings.home_asset));
        return;
    }

    const auto& spec = settings.config.instrument;
    std::string venue_line;
    if (spec != btcusdt_legacy_spec()) {
        venue_line = std::format(
            "Venue     | {} / {} | tick={} {} | min qty={} {} | min notional={} {}\n",
            spec.venue, spec.symbol, price_text(spec.price_tick_atoms, spec), spec.quote_asset,
            spec.min_quantity_atoms == 0 ? std::string("off") : quantity_text(spec.min_quantity_atoms, spec),
            spec.base_asset,
            spec.min_notional_quote_atoms == 0 ? std::string("off") : money(spec.min_notional_quote_atoms, spec),
            spec.quote_asset);
    }
    write_console(std::format(
        "tickforge | Paper trading (virtual funds only)\n"
        "Market    | {}\n{}Config    | {}\nOverrides | {}\n"
        "Execution | market orders, unfilled remainder cancelled\n"
        "Latency   | order={} ns (decision -> execution) | report={} ns (execution -> confirmed result)\n"
        "Fee       | taker {} ppm | maker {} ppm, in {} (configured assumptions, not a live venue tier)\n"
        "Limits    | order={} {} | position={} {} | quantity step={} {} | stale after={} ns\n"
        "Liquidity | consumed virtually; only explicit level updates or snapshots replenish it\n"
        "Risk      | {}\n"
        "Initial   | {} {} | {} {} | {} cost basis={} {}\n"
        "PnL       | average cost; buy fees in cost, sell fees in proceeds; marked at last trusted bid\n\n",
        session, venue_line, scenario, overrides_text(settings.overrides), settings.config.order_latency_ns,
        settings.config.report_latency_ns, settings.config.fee_ppm, settings.config.maker_fee_ppm, spec.quote_asset,
        quantity_text(settings.config.max_order_quantity_atoms, spec), spec.base_asset,
        quantity_text(settings.config.max_position_quantity_atoms, spec), spec.base_asset,
        quantity_text(settings.config.quantity_step_atoms, spec), spec.base_asset, settings.config.stale_after_ns,
        risk_text(settings.risk, spec),
        money(settings.initial_quote_atoms, spec), spec.quote_asset,
        quantity_text(settings.initial_base_atoms, spec), spec.base_asset, spec.base_asset,
        money(settings.initial_base_cost_atoms, spec), spec.quote_asset));
}

void paper_market(const MarketEvent& event, bool available)
{
    write_console(std::format("Market #{} | elapsed={} ns | execution {}\n",
        event.time.ordinal, event.time.receive_elapsed_ns, available ? "AVAILABLE" : "BLOCKED (unavailable/stale book)"));
}

void paper_order(const execution::OrderReport& report, bool first, const InstrumentSpec& spec)
{
    const auto& order = report.order;
    const auto tag = report.subledger.empty() ? std::string() : std::format("[{}] ", report.subledger);
    const auto limit = order.type == OrderType::limit
        ? std::format(" | LIMIT {} {}{}", price_text(order.limit_price_atoms, spec), spec.quote_asset,
                      order.post_only ? " post-only" : "")
        : std::string();
    write_console(std::format("Order #{} | {}{} {} {}{} | max spend={} {}\n",
        order.id, tag, order.side == Side::buy ? "BUY" : "SELL", quantity_text(order.quantity_atoms, spec),
        spec.base_asset, limit, money(order.max_spend_quote_atoms, spec), spec.quote_asset));
    if (report.accepted && first) {
        write_console("  ACCEPTED | funds reserved before execution\n");
        balances(report.reserved_balances, spec);
    }
    for (const auto& fill : report.result.fills) {
        std::string maker;
        if (fill.liquidity == Liquidity::maker) {
            maker = " | maker";
            for (const auto& note : report.diagnostics)
                if (note.fill_id == fill.id) maker += std::format(" via {}", execution::source_name(note.source));
        }
        write_console(std::format("  FILL #{} | price={} {} | quantity={} {} | notional={} {} | fee={} {}{}\n",
            fill.id, price_text(fill.price_atoms, spec), spec.quote_asset,
            quantity_text(fill.quantity_atoms, spec), spec.base_asset,
            money(fill.quote_atoms, spec), spec.quote_asset,
            money(fill.fee_quote_atoms, spec), spec.quote_asset, maker));
    }
    if (!report.final) {
        write_console(std::format("  RESULT  | {} | remaining={} {} | {}\n", status(report.result.status),
            quantity_text(report.result.remaining_quantity_atoms, spec), spec.base_asset, report.result.reason));
        if (!report.result.fills.empty()) {
            write_console("  ACCOUNT | after confirmed fills; the reservation stays until the order ends\n");
            balances(report.final_balances, spec);
            position(report.final_balances, report.final_position, spec);
        }
        write_console("\n");
        return;
    }
    write_console(std::format("  RESULT  | {} | remaining={} {} | {}\n", status(report.result.status),
        quantity_text(report.result.remaining_quantity_atoms, spec), spec.base_asset, report.result.reason));
    write_console("  ACCOUNT | after confirmed fills and release of unused reserves\n");
    balances(report.final_balances, spec);
    position(report.final_balances, report.final_position, spec);
    write_console("\n");
}

void paper_order_multi(const execution::OrderReport& report, bool first,
                       const InstrumentSpec& pair_spec, const InstrumentSpec& home_spec)
{
    const auto& order = report.order;
    const auto tag = report.subledger.empty() ? std::string() : std::format("[{}] ", report.subledger);
    const auto limit = order.type == OrderType::limit
        ? std::format(" | LIMIT {} {}{}", price_text(order.limit_price_atoms, pair_spec), pair_spec.quote_asset,
                      order.post_only ? " post-only" : "")
        : std::string();
    write_console(std::format("Order #{} | {}{} {} {} {}{} | max spend={} {}\n",
        order.id, tag, pair_spec.symbol, order.side == Side::buy ? "BUY" : "SELL",
        quantity_text(order.quantity_atoms, pair_spec), pair_spec.base_asset, limit,
        money(order.max_spend_quote_atoms, pair_spec), pair_spec.quote_asset));
    if (report.accepted && first) {
        write_console("  ACCEPTED | funds reserved before execution\n");
        balances(report.reserved_balances, pair_spec);
    }
    for (const auto& fill : report.result.fills) {
        std::string maker;
        if (fill.liquidity == Liquidity::maker) {
            maker = " | maker";
            for (const auto& note : report.diagnostics)
                if (note.fill_id == fill.id) maker += std::format(" via {}", execution::source_name(note.source));
        }
        write_console(std::format("  FILL #{} | {} | price={} {} | quantity={} {} | notional={} {} | fee={} {}{}\n",
            fill.id, pair_spec.symbol, price_text(fill.price_atoms, pair_spec), pair_spec.quote_asset,
            quantity_text(fill.quantity_atoms, pair_spec), pair_spec.base_asset,
            money(fill.quote_atoms, pair_spec), pair_spec.quote_asset,
            money(fill.fee_quote_atoms, pair_spec), pair_spec.quote_asset, maker));
    }
    if (!report.final) {
        write_console(std::format("  RESULT  | {} | remaining={} {} | {}\n", status(report.result.status),
            quantity_text(report.result.remaining_quantity_atoms, pair_spec), pair_spec.base_asset, report.result.reason));
        if (!report.result.fills.empty()) {
            write_console("  ACCOUNT | after confirmed fills; the reservation stays until the order ends\n");
            balances(report.final_balances, pair_spec);
            position_multi(report.final_position, pair_spec, home_spec);
        }
        write_console("\n");
        return;
    }
    write_console(std::format("  RESULT  | {} | remaining={} {} | {}\n", status(report.result.status),
        quantity_text(report.result.remaining_quantity_atoms, pair_spec), pair_spec.base_asset, report.result.reason));
    write_console("  ACCOUNT | after confirmed fills and release of unused reserves\n");
    balances(report.final_balances, pair_spec);
    position_multi(report.final_position, pair_spec, home_spec);
    write_console("\n");
}

namespace {
std::string compact_decimal(std::string value)
{
    if (value.find('.') != std::string::npos) {
        value.erase(value.find_last_not_of('0') + 1);
        if (value.back() == '.') value.pop_back();
    }
    return value;
}

void summary_result(std::optional<accounting::Valuation> value, std::int64_t realized,
                    const InstrumentSpec& spec)
{
    const auto quote = [&](std::int64_t atoms, bool show_sign) {
        return compact_decimal(show_sign ? signed_money(atoms, spec) : money(atoms, spec))
            + " " + spec.quote_asset;
    };
    write_console("\nSESSION SUMMARY | simulated trading\n");
    if (value) {
        write_console(std::format("  Net P&L        {}\n  Ending equity  {}\n"
                                  "  Realized       {}\n  Unrealized     {}\n",
            quote(value->total_pnl_quote, true), quote(value->equity_quote, false),
            quote(realized, true), quote(value->unrealized_pnl_quote, true)));
    } else {
        write_console(std::format("  Net P&L        Unavailable (missing trusted bid)\n"
                                  "  Ending equity  Unavailable\n  Realized       {}\n",
            quote(realized, true)));
    }
}

void summary_execution(const PaperTotals& totals, const InstrumentSpec& spec)
{
    write_console(std::format(
        "\nEXECUTION\n"
        "  Paper complete | {} requests | {} rejected | {} fills | fees={} {}\n"
        "  Order outcomes | {} fully filled | {} partially filled (remainder cancelled) | {} cancelled without fills\n",
        totals.requests, totals.rejected, totals.fills, compact_decimal(money(totals.fees, spec)),
        spec.quote_asset, totals.fully_filled, totals.partially_filled, totals.cancelled));
}
} // namespace

void paper_summary(const accounting::Account& account, const PaperTotals& totals,
                   std::optional<Mark> mark, const InstrumentSpec& spec)
{
    const auto realized = account.position().realized_pnl_quote;
    std::optional<accounting::Valuation> value;
    if (mark)
        value = accounting::value_at(account, mark->price_atoms, spec);
    else if (account.balances().base_total == 0)
        value = accounting::Valuation{0, 0, 0, realized, account.balances().quote_total};
    summary_result(value, realized, spec);
    summary_execution(totals, spec);
    write_console(std::format("\nENDING BALANCES\n  Cash           {} {}\n  Position       {} {}\n",
        compact_decimal(money(account.balances().quote_total, spec)), spec.quote_asset,
        compact_decimal(quantity_text(account.balances().base_total, spec)), spec.base_asset));
    if (account.balances().quote_reserved != 0 || account.balances().base_reserved != 0) {
        write_console(std::format("  Reserved       {} {} | {} {}\n",
            compact_decimal(money(account.balances().quote_reserved, spec)), spec.quote_asset,
            compact_decimal(quantity_text(account.balances().base_reserved, spec)), spec.base_asset));
    }
    if (mark && account.balances().base_total != 0) {
        write_console(std::format("  MARK    | bid {} {} at event #{} (before exit fees and depth)\n",
            price_text(mark->price_atoms, spec), spec.quote_asset, mark->ordinal));
    }
}

void paper_multi_summary(const engine::Session& session, const PaperScenario& scenario,
                         const PaperTotals& totals)
{
    const auto hspec = scenario.home_spec();
    const auto& account = session.account();
    summary_result(session.valuation(), account.position().realized_pnl_quote, hspec);
    summary_execution(totals, hspec);
    write_console("\nENDING BALANCES\n");
    for (const auto& [asset, h] : account.assets()) {
        std::string cost_part;
        if (asset != account.home_asset())
            cost_part = std::format(" | cost basis={} {}", money(h.cost_basis_home, hspec), hspec.quote_asset);
        write_console(std::format("  {:<7} | total={} | reserved={} | available={}{}\n",
            asset, compact_decimal(format_atoms(h.total, h.decimals)), compact_decimal(format_atoms(h.reserved, h.decimals)),
            compact_decimal(format_atoms(h.available(), h.decimals)), cost_part));
    }
    const auto& marks = session.marks();
    std::string mark_line;
    for (std::size_t i = 0; i < scenario.config.instrument_count() && i < marks.size(); ++i) {
        if (!marks[i]) continue;
        const auto& ispec = scenario.config.instrument_at(static_cast<InstrumentId>(i));
        mark_line += (mark_line.empty() ? "" : " | ") +
            std::format("{} bid {} {} (#{})", ispec.symbol, price_text(marks[i]->price_atoms, ispec),
                        ispec.quote_asset, marks[i]->ordinal);
    }
    if (!mark_line.empty()) write_console(std::format("  MARKS   | {}\n", mark_line));

    const auto views = session.strategies();
    if (!views.empty()) {
        write_console("  STRATEGIES\n");
        for (const auto& v : views) {
            const auto risk_label = v.risk.state() == execution::TradingState::normal ? "normal"
                : v.risk.state() == execution::TradingState::reduce_only ? "reduce_only" : "halted";
            const auto home_bal = v.ledger.assets.contains(account.home_asset())
                ? v.ledger.assets.find(account.home_asset())->second.total : v.ledger.balances.quote_total;
            std::string pnl_text = std::format("realized={} {}",
                signed_money(v.ledger.position.realized_pnl_quote, hspec), hspec.quote_asset);
            if (const auto sval = session.valuation(v.id)) {
                pnl_text += std::format(" | total={} {} | equity={} {}",
                    signed_money(sval->total_pnl_quote, hspec), hspec.quote_asset,
                    money(sval->equity_quote, hspec), hspec.quote_asset);
            } else {
                pnl_text += " | total=unavailable";
            }
            write_console(std::format("    [{}] {}={} | {} | risk={}\n",
                v.id, hspec.quote_asset, money(home_bal, hspec), pnl_text, risk_label));
        }
    }
}

void paper_strategies_summary(const engine::Session& session, const InstrumentSpec& spec)
{
    const auto views = session.strategies();
    if (views.empty()) return;
    const auto mark = session.mark();
    write_console("  STRATEGIES\n");
    for (const auto& v : views) {
        const auto& b = v.ledger.balances;
        const auto& p = v.ledger.position;
        const auto risk_label = v.risk.state() == execution::TradingState::normal ? "normal"
            : v.risk.state() == execution::TradingState::reduce_only ? "reduce_only" : "halted";
        std::string pnl_text = std::format("realized={} {}", signed_money(p.realized_pnl_quote, spec), spec.quote_asset);
        if (mark) {
            const auto val = accounting::value_at(b, p, mark->price_atoms, spec);
            pnl_text += std::format(" | total={} {} | equity={} {}",
                signed_money(val.total_pnl_quote, spec), spec.quote_asset,
                money(val.equity_quote, spec), spec.quote_asset);
        } else if (b.base_total == 0) {
            pnl_text += std::format(" | total={} {} | equity={} {}",
                signed_money(p.realized_pnl_quote, spec), spec.quote_asset,
                money(b.quote_total, spec), spec.quote_asset);
        } else {
            pnl_text += " | total=unavailable";
        }
        write_console(std::format("    [{}] {}={} | {}={} | {} | risk={}\n",
            v.id, spec.quote_asset, money(b.quote_total, spec),
            spec.base_asset, quantity_text(b.base_total, spec), pnl_text, risk_label));
    }
    const auto& unalloc = session.account().unallocated();
    if (unalloc.balances.quote_total > 0 || unalloc.balances.base_total > 0)
        write_console(std::format("    [unallocated] {}={} | {}={}\n",
            spec.quote_asset, money(unalloc.balances.quote_total, spec),
            spec.base_asset, quantity_text(unalloc.balances.base_total, spec)));
}

void paper_fill_diagnostics(const FillStats& stats, const Markouts& markouts,
                            const InstrumentSpec& spec, bool multi_instrument, bool compact)
{
    const auto count = [&](execution::FillSource source) { return stats.by_source[static_cast<std::size_t>(source)]; };
    const auto takes = count(execution::FillSource::take);
    const auto through = count(execution::FillSource::trade_through);
    const auto crosses = count(execution::FillSource::book_cross);
    const auto queues = count(execution::FillSource::queue);
    if (compact) {
        if (stats.near_gap != 0)
            write_console(std::format("\nData warning | {} of {} fills within 1 s of a market-data gap\n",
                stats.near_gap, takes + through + crosses + queues));
        return;
    }
    write_console(std::format(
        "\nDATA QUALITY\n"
        "  Gap proximity  {} of {} fills within 1 s of a data gap\n"
        "  Fill sources   take {} | trade-through {} | book cross {} | queue {}\n"
        "  Max level share {}.{:04}%\n",
        stats.near_gap, takes + through + crosses + queues, takes, through, crosses, queues,
        stats.max_level_share_ppm / 10000, stats.max_level_share_ppm % 10000));
    const double unit_ratio = static_cast<double>(spec.quantity_scale()) / static_cast<double>(spec.quote_scale());
    for (const auto liquidity : {Liquidity::maker, Liquidity::taker}) {
        std::string line = std::format("  Markout {} |", liquidity == Liquidity::maker ? "maker" : "taker");
        for (std::size_t h = 0; h < markout_horizons_ns.size(); ++h) {
            const auto& total = markouts.total(liquidity, h);
            const auto seconds = markout_horizons_ns[h] / 1000000000;
            if (total.fills == 0) {
                line += std::format(" {}s unavailable (0 observations) |", seconds);
                continue;
            }
            std::string per_unit;
            if (!multi_instrument && total.quantity_atoms != 0) {
                const double avg = (static_cast<double>(total.quote_atoms) / static_cast<double>(total.quantity_atoms))
                    * unit_ratio;
                per_unit = std::format(" ({:+.{}f} {}/{})", avg, spec.price_decimals, spec.quote_asset, spec.base_asset);
            }
            line += std::format(" {}s {} {} over {} {}{} |", seconds,
                compact_decimal(signed_money(total.quote_atoms, spec)), spec.quote_asset,
                total.fills, total.fills == 1 ? "fill" : "fills", per_unit);
        }
        line.resize(line.size() - 2);
        write_console(line + "\n");
    }
}
} // namespace tickforge::app
