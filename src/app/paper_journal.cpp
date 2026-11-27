#include "paper_journal.hpp"
#include "paper_reporter.hpp"
#include "session_state.hpp"
#include <tickforge/core/amounts.hpp>
#include <tickforge/strategy/threshold_maker.hpp>
#include <tickforge/strategy/mean_reversion.hpp>
#include <tickforge/strategy/mean_reversion_maker.hpp>
#include <tickforge/console/console.hpp>
#include <format>

namespace tickforge::app {
namespace {
std::unique_ptr<strategy::Strategy> build_policy(std::string_view type,
                                                 const std::optional<strategy::ThresholdConfig>& thresh,
                                                 const std::optional<strategy::MeanReversionConfig>& mr)
{
    if (mr) {
        if (type == "mean_reversion_maker") return std::make_unique<strategy::MeanReversionMaker>(*mr);
        return std::make_unique<strategy::MeanReversion>(*mr);
    }
    if (!thresh) return nullptr;
    if (type == "threshold_maker") return std::make_unique<strategy::ThresholdMaker>(*thresh);
    return std::make_unique<strategy::Threshold>(*thresh);
}
} // namespace

std::unique_ptr<strategy::Strategy> make_strategy(const PaperScenario& scenario)
{
    return build_policy(scenario.strategy_type, scenario.strategy, scenario.mean_reversion);
}

std::vector<engine::StrategySlot> make_strategy_slots(const PaperScenario& scenario)
{
    std::vector<engine::StrategySlot> slots;
    slots.reserve(scenario.strategies.size());
    for (const auto& entry : scenario.strategies) {
        slots.push_back({entry.id, entry.initial_quote_atoms, entry.initial_base_atoms, entry.initial_base_cost_atoms,
                         entry.risk, entry.max_position_quantity_atoms,
                         build_policy(entry.strategy_type, entry.strategy, entry.mean_reversion)});
    }
    return slots;
}

std::unique_ptr<engine::Session> make_session(const PaperScenario& scenario, engine::SessionObserver& observer,
                                              const engine::SessionState* restored)
{
    const engine::SessionConfig cfg{scenario.config, scenario.risk, scenario.initial_quote_atoms,
                                    scenario.initial_base_atoms, scenario.initial_base_cost_atoms};
    if (!scenario.strategies.empty())
        return std::make_unique<engine::Session>(cfg, make_strategy_slots(scenario), observer, restored);
    return std::make_unique<engine::Session>(cfg, make_strategy(scenario), observer, restored);
}

// "0.15%" from parts per million, without trailing zeros past two decimals.
std::string percent_text(std::int64_t ppm)
{
    auto text = std::format("{}.{:04}", ppm / 10000, ppm % 10000);
    while (text.size() > text.find('.') + 3 && text.back() == '0') text.pop_back();
    return text + "%";
}

std::string strategy_header(const PaperScenario& scenario)
{
    const auto& spec = scenario.config.instrument;
    if (!scenario.strategies.empty()) {
        std::int64_t alloc_quote = 0, alloc_base = 0;
        for (const auto& e : scenario.strategies) {
            alloc_quote = amount_add(alloc_quote, e.initial_quote_atoms);
            alloc_base = amount_add(alloc_base, e.initial_base_atoms);
        }
        std::string out = std::format(
            "Portfolio | {} strategies | allocated {} {}, {} {} | unallocated {} {}, {} {} | STP {}\n",
            scenario.strategies.size(), money_text(alloc_quote, spec), spec.quote_asset,
            quantity_text(alloc_base, spec), spec.base_asset,
            money_text(amount_subtract(scenario.initial_quote_atoms, alloc_quote), spec), spec.quote_asset,
            quantity_text(amount_subtract(scenario.initial_base_atoms, alloc_base), spec), spec.base_asset,
            execution::stp_name(scenario.config.stp));
        for (const auto& e : scenario.strategies) {
            const auto rule = e.mean_reversion
                ? std::format("window {} s, entry -{}, tp +{}", e.mean_reversion->window_ns / 1000000000,
                              percent_text(e.mean_reversion->entry_below_ppm),
                              percent_text(e.mean_reversion->take_profit_ppm))
                : std::format("buy <= {} {}, sell >= {} {}", price_text(e.strategy->buy_price_atoms, spec),
                              spec.quote_asset, price_text(e.strategy->sell_price_atoms, spec), spec.quote_asset);
            out += std::format("Strategy  | [{}] {} | {} {}, {} {} | {}\n",
                e.id, e.strategy_type, money_text(e.initial_quote_atoms, spec), spec.quote_asset,
                quantity_text(e.initial_base_atoms, spec), spec.base_asset, rule);
        }
        out += "Decision  | each event in config order, isolated sub-ledger and open orders per strategy\n\n";
        return out;
    }
    if (const auto& m = scenario.mean_reversion) {
        const bool maker = scenario.strategy_type == "mean_reversion_maker";
        const auto head = maker
            ? std::format("Strategy  | mean_reversion_maker | post-only bid {} below the {} s average (reprice {}) | "
                          "post-only ask {} above cost, never below maker-fee cost\n",
                  percent_text(m->entry_below_ppm), m->window_ns / 1000000000,
                  m->reprice_ppm == 0 ? std::string("off") : percent_text(m->reprice_ppm),
                  percent_text(m->take_profit_ppm))
            : std::format("Strategy  | mean_reversion | buy when the ask is {} below the {} s average of the mid price | "
                          "sell {} above cost, never below fee-adjusted cost\n",
                  percent_text(m->entry_below_ppm), m->window_ns / 1000000000, percent_text(m->take_profit_ppm));
        return std::format(
            "{}"
            "Warm-up   | no buys until {} s of prices are collected; again after a gap over {} s\n"
            "Stop-loss | {}\n"
            "Cooldown  | {}\n"
            "Decision  | once per event, confirmed inventory and open orders\n\n",
            head, m->window_ns / 1000000000, m->max_gap_ns / 1000000000,
            m->stop_loss_ppm == 0 ? std::string("off")
                : std::format("sell at market when position value is {} ppm below cost", m->stop_loss_ppm),
            m->cooldown_ns == 0 ? std::string("off")
                : std::format("no buys for {} ns after a stop-loss closes the position", m->cooldown_ns));
    }
    const auto& s = *scenario.strategy;
    return std::format(
        "{}"
        "Stop-loss | {}\n"
        "Cooldown  | {}\n"
        "Decision  | once per event, confirmed inventory and open orders\n\n",
        scenario.strategy_type == "threshold_maker"
            ? std::format("Strategy  | threshold_maker | post-only bid at <= {} {} | post-only ask at >= {} {}, "
                          "never below cost after the maker fee\n",
                          price_text(s.buy_price_atoms, spec), spec.quote_asset,
                          price_text(s.sell_price_atoms, spec), spec.quote_asset)
            : std::format("Strategy  | threshold | buy ask <= {} {} | sell bid >= {} {}, never below fee-adjusted cost\n",
                          price_text(s.buy_price_atoms, spec), spec.quote_asset,
                          price_text(s.sell_price_atoms, spec), spec.quote_asset),
        s.stop_loss_ppm == 0 ? std::string("off")
            : std::format("sell at market when position value is {} ppm below cost", s.stop_loss_ppm),
        s.cooldown_ns == 0 ? std::string("off")
            : std::format("no buys for {} ns after a stop-loss closes the position", s.cooldown_ns));
}

PaperJournal::PaperJournal(const PaperScenario& scenario, std::optional<PaperExport>& exporter, Output output,
                           std::string state_path)
    : scenario_(scenario), exporter_(exporter), output_(output), state_path_(std::move(state_path))
{
}

void PaperJournal::checkpoint() const
{
    if (!state_path_.empty() && session_)
        save_session_state(state_path_, session_->snapshot(), scenario_.config.instrument.symbol);
}

void PaperJournal::on_market(const MarketEvent& event, bool available, std::optional<Level> bid, std::optional<Level> ask)
{
    ++totals.events;
    // Report-only: later prices measure earlier fills and never reach the strategy.
    if (available) markouts.observe(event.time.receive_elapsed_ns, bid, ask, scenario_.config.instrument);
    for (const auto& row : markouts.take_done())
        if (exporter_) exporter_->markout(row);
    if (output_.journal && output_.market_lines) paper_market(event, available);
}

void PaperJournal::on_report(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal,
                             bool first)
{
    if (output_.journal) paper_order(report, first, scenario_.config.instrument);
    const std::string_view strat = !report.subledger.empty() ? std::string_view(report.subledger)
        : scenario_.has_strategy() ? std::string_view(scenario_.strategy_type) : std::string_view("script");
    if (exporter_) exporter_->order(submitted, strat, signal, report);
    totals.fills += report.result.fills.size();
    auto* strat_totals = report.subledger.empty() ? nullptr : &totals.by_strategy[report.subledger];
    if (strat_totals) strat_totals->fills += report.result.fills.size();
    for (const auto& fill : report.result.fills) {
        totals.fees = amount_add(totals.fees, fill.fee_quote_atoms);
        if (fill.liquidity == Liquidity::maker) ++totals.maker_fills;
        if (strat_totals) {
            strat_totals->fees = amount_add(strat_totals->fees, fill.fee_quote_atoms);
            if (fill.liquidity == Liquidity::maker) ++strat_totals->maker_fills;
        }
        markouts.fill(fill, report.executed_ns, strat);
    }
    for (const auto& diagnostic : report.diagnostics) totals.fill_stats.add(diagnostic);
    checkpoint();
    if (!report.final) return;
    if (report.result.status == OrderStatus::rejected) {
        ++totals.rejected;
        if (strat_totals) ++strat_totals->rejected;
    }
    if (report.interruption == execution::Interruption::no_trusted_book) ++totals.cancelled_no_book;
    if (report.interruption == execution::Interruption::session_ended) ++totals.cancelled_at_end;
    if (report.interruption == execution::Interruption::self_trade) ++totals.cancelled_self_trade;
}

void PaperJournal::on_request(const EventTime&, const Order&)
{
    ++totals.requests;
    if (session_ && !session_->active_strategy().empty())
        ++totals.by_strategy[std::string(session_->active_strategy())].requests;
}

void PaperJournal::on_accepted(const EventTime& time, const Order& order)
{
    if (output_.journal && (scenario_.config.order_latency_ns != 0 || scenario_.config.report_latency_ns != 0)) {
        const auto active = session_ ? session_->active_strategy() : std::string_view{};
        const auto tag = active.empty() ? std::string() : std::format("[{}] ", active);
        write_console(std::format("Sent      | {}order #{} | elapsed={} ns | funds reserved; result pending\n",
            tag, order.id, time.receive_elapsed_ns));
    }
}

void PaperJournal::on_risk(const EventTime& time, std::size_t cancelled)
{
    const auto& spec = scenario_.config.instrument;
    const auto& risk = session_->risk();
    totals.risk_state = risk.state();
    totals.risk_event = time.ordinal;
    checkpoint();
    if (!output_.journal) return;
    if (risk.state() == execution::TradingState::normal) {
        write_console(std::format(
            "Risk      | event #{} | NORMAL: new UTC day resets max_loss | start={} {} | peak={} {}\n",
            time.ordinal, money_text(risk.day_start_equity(), spec), spec.quote_asset,
            money_text(risk.peak_equity(), spec), spec.quote_asset));
        return;
    }
    write_console(std::format("Risk      | event #{} | {} after {} | equity={} {} | start={} {} | peak={} {}\n",
        time.ordinal, risk.state() == execution::TradingState::halted ? "HALTED: no orders" : "REDUCE-ONLY: sells only",
        execution::trigger_name(risk.trigger()),
        risk.trigger_equity() ? money_text(*risk.trigger_equity(), spec) : std::string("unknown"), spec.quote_asset,
        money_text(risk.day_start_equity(), spec), spec.quote_asset,
        money_text(risk.peak_equity(), spec), spec.quote_asset));
    if (cancelled != 0) write_console(std::format("Risk      | cancel requested for {} resting order(s)\n", cancelled));
}

void PaperJournal::on_strategy_risk(const EventTime& time, std::string_view strategy_id, std::size_t cancelled)
{
    const auto& spec = scenario_.config.instrument;
    checkpoint();
    if (!output_.journal) return;
    for (const auto& v : session_->strategies()) {
        if (v.id != strategy_id) continue;
        if (v.risk.state() == execution::TradingState::normal) {
            write_console(std::format(
                "Risk      | [{}] event #{} | NORMAL: new UTC day resets max_loss | start={} {} | peak={} {}\n",
                strategy_id, time.ordinal, money_text(v.risk.day_start_equity(), spec), spec.quote_asset,
                money_text(v.risk.peak_equity(), spec), spec.quote_asset));
            return;
        }
        write_console(std::format(
            "Risk      | [{}] event #{} | {} after {} | equity={} {} | start={} {} | peak={} {}\n",
            strategy_id, time.ordinal,
            v.risk.state() == execution::TradingState::halted ? "HALTED: no orders" : "REDUCE-ONLY: sells only",
            execution::trigger_name(v.risk.trigger()),
            v.risk.trigger_equity() ? money_text(*v.risk.trigger_equity(), spec) : std::string("unknown"), spec.quote_asset,
            money_text(v.risk.day_start_equity(), spec), spec.quote_asset,
            money_text(v.risk.peak_equity(), spec), spec.quote_asset));
        if (cancelled != 0)
            write_console(std::format("Risk      | [{}] cancel requested for {} resting order(s)\n", strategy_id, cancelled));
        return;
    }
}

void PaperJournal::on_signal(const EventTime& time, const strategy::Place& place)
{
    if (!output_.journal) return;
    const auto active = session_ ? session_->active_strategy() : std::string_view{};
    const auto tag = active.empty() ? std::string() : std::format("[{}] ", active);
    const bool resting = place.order.type == OrderType::limit;
    write_console(std::format("Signal    | {}event #{} | {}\n", tag, time.ordinal,
        place.signal == strategy::Signal::stop_loss ? "STOP-LOSS position value fell below the limit"
        : place.signal == strategy::Signal::buy ? (resting ? "BUY limit bid placed" : "BUY ask threshold reached")
        : (resting ? "SELL limit ask placed" : "SELL bid threshold reached")));
}

void PaperJournal::on_cancel(const EventTime& time, std::int64_t order_id, bool requested)
{
    if (!output_.journal) return;
    const auto active = session_ ? session_->active_strategy() : std::string_view{};
    const auto tag = active.empty() ? std::string() : std::format("[{}] ", active);
    write_console(std::format("Cancel    | {}event #{} | order #{} | {}\n", tag, time.ordinal, order_id,
        requested ? "requested by the strategy" : "nothing open to cancel"));
}

void PaperJournal::on_notice(const EventTime& time, std::string_view text)
{
    if (!output_.journal) return;
    const auto active = session_ ? session_->active_strategy() : std::string_view{};
    const auto tag = active.empty() ? std::string() : std::format("[{}] ", active);
    write_console(std::format("Notice    | {}event #{} | {}\n", tag, time.ordinal, text));
}

void PaperJournal::complete(std::string_view command, std::string_view session_path, std::string_view scenario_path)
{
    const auto& spec = scenario_.config.instrument;
    const auto& session = *session_;
    paper_summary(session.account(), totals.requests, totals.rejected, totals.fills, totals.fees, session.mark(), spec);
    paper_strategies_summary(session, spec);
    paper_fill_diagnostics(totals.fill_stats, markouts, spec);
    for (const auto& row : markouts.take_done(true))
        if (exporter_) exporter_->markout(row);
    if (exporter_) {
        exporter_->complete(command, session_path, scenario_path, scenario_, session, totals, markouts);
        write_console(std::format("Report    | {}\n", exporter_->summary_path()));
    }
}
} // namespace tickforge::app
