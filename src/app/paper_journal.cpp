#include "paper_journal.hpp"
#include "paper_tui.hpp"
#include "paper_reporter.hpp"
#include "session_state.hpp"
#include <tickforge/core/amounts.hpp>
#include <tickforge/strategy/cross_arb.hpp>
#include <tickforge/strategy/lead_lag.hpp>
#include <tickforge/strategy/mean_reversion.hpp>
#include <tickforge/strategy/mean_reversion_maker.hpp>
#include <tickforge/strategy/threshold_maker.hpp>
#include <tickforge/wasm/wasm_strategy.hpp>
#include <tickforge/console/console.hpp>
#include <cstdlib>
#include <format>

namespace tickforge::app {
namespace {
std::unique_ptr<strategy::Strategy> build_policy(std::string_view type,
                                                 const std::optional<strategy::ThresholdConfig>& thresh,
                                                 const std::optional<strategy::MeanReversionConfig>& mr,
                                                 const std::optional<strategy::CrossArbConfig>& arb,
                                                 const std::optional<strategy::LeadLagConfig>& ll,
                                                 const std::optional<wasm::WasmStrategyConfig>& wasm_cfg)
{
    if (wasm_cfg) return std::make_unique<wasm::WasmStrategy>(*wasm_cfg);
    if (arb) return std::make_unique<strategy::CrossArb>(*arb);
    if (ll) return std::make_unique<strategy::LeadLag>(*ll);
    if (mr) {
        if (type == "mean_reversion_maker") return std::make_unique<strategy::MeanReversionMaker>(*mr);
        return std::make_unique<strategy::MeanReversion>(*mr);
    }
    if (!thresh) return nullptr;
    if (type == "threshold_maker") return std::make_unique<strategy::ThresholdMaker>(*thresh);
    return std::make_unique<strategy::Threshold>(*thresh);
}

// "0.15%" from parts per million, without trailing zeros past two decimals.
std::string percent_text(std::int64_t ppm)
{
    const auto mag = std::llabs(ppm);
    auto text = std::format("{}{}.{:04}", ppm < 0 ? "-" : "", mag / 10000, mag % 10000);
    while (text.size() > text.find('.') + 3 && text.back() == '0') text.pop_back();
    return text + "%";
}

std::optional<std::pair<InstrumentSpec, std::int64_t>> find_bridge_bid(
    const PaperScenario& scenario, const engine::Session* session, std::string_view quote_asset)
{
    if (!session || scenario.home_asset.empty() || quote_asset == scenario.home_asset) return std::nullopt;
    for (std::size_t i = 0; i < scenario.config.instrument_count(); ++i) {
        const auto id = static_cast<InstrumentId>(i);
        const auto& bspec = scenario.config.instrument_at(id);
        if (bspec.base_asset != quote_asset || bspec.quote_asset != scenario.home_asset) continue;
        if (session->available(id))
            if (const auto b = session->book(id).best_bid()) return std::pair{bspec, b->price_atoms};
        if (const auto m = session->mark(id)) return std::pair{bspec, m->price_atoms};
    }
    return std::nullopt;
}
} // namespace

std::unique_ptr<strategy::Strategy> make_strategy(const PaperScenario& scenario)
{
    return build_policy(scenario.strategy_type, scenario.strategy, scenario.mean_reversion,
                        scenario.cross_arb, scenario.lead_lag, scenario.wasm_strategy);
}

std::vector<engine::StrategySlot> make_strategy_slots(const PaperScenario& scenario)
{
    std::vector<engine::StrategySlot> slots;
    slots.reserve(scenario.strategies.size());
    for (const auto& entry : scenario.strategies) {
        slots.push_back({entry.id, entry.initial_quote_atoms, entry.initial_base_atoms, entry.initial_base_cost_atoms,
                         entry.risk, entry.max_position_quantity_atoms,
                         build_policy(entry.strategy_type, entry.strategy, entry.mean_reversion,
                                      entry.cross_arb, entry.lead_lag, entry.wasm_strategy),
                         entry.initial_assets, entry.target_instrument});
    }
    return slots;
}

std::unique_ptr<engine::Session> make_session(const PaperScenario& scenario, engine::SessionObserver& observer,
                                              const engine::SessionState* restored)
{
    const engine::SessionConfig cfg{scenario.config, scenario.risk, scenario.initial_quote_atoms,
                                    scenario.initial_base_atoms, scenario.initial_base_cost_atoms,
                                    scenario.home_asset, scenario.initial_assets, scenario.strategy_instrument};
    if (!scenario.strategies.empty())
        return std::make_unique<engine::Session>(cfg, make_strategy_slots(scenario), observer, restored);
    return std::make_unique<engine::Session>(cfg, make_strategy(scenario), observer, restored);
}

std::string strategy_header(const PaperScenario& scenario)
{
    const bool multi_inst = scenario.config.instrument_count() > 1;
    const auto hspec = scenario.home_spec();
    const auto& spec = scenario.config.instrument;

    if (!scenario.strategies.empty()) {
        if (multi_inst) {
            std::int64_t alloc_home = 0;
            for (const auto& e : scenario.strategies) alloc_home = amount_add(alloc_home, e.initial_quote_atoms);
            std::string out = std::format(
                "Portfolio | {} strategies | allocated {} {} | unallocated {} {} | STP {}\n",
                scenario.strategies.size(), money_text(alloc_home, hspec), hspec.quote_asset,
                money_text(amount_subtract(scenario.initial_quote_atoms, alloc_home), hspec), hspec.quote_asset,
                execution::stp_name(scenario.config.stp));
            for (const auto& e : scenario.strategies) {
                std::string rule;
                if (e.cross_arb) {
                    rule = std::format("{} / {} / {}, trade {} {}, min edge {}",
                        e.cross_arb->anchor_spec.symbol, e.cross_arb->target_spec.symbol, e.cross_arb->cross_spec.symbol,
                        money_text(e.cross_arb->trade_quote_atoms, e.cross_arb->anchor_spec),
                        e.cross_arb->anchor_spec.quote_asset, percent_text(e.cross_arb->min_edge_ppm));
                } else if (e.lead_lag) {
                    rule = std::format("{} -> {}, window {} s, signal +{}, tp +{}",
                        e.lead_lag->leader_spec.symbol, e.lead_lag->follower_spec.symbol,
                        e.lead_lag->window_ns / 1000000000, percent_text(e.lead_lag->signal_ppm),
                        percent_text(e.lead_lag->take_profit_ppm));
                } else if (e.mean_reversion) {
                    rule = std::format("{} | window {} s, entry -{}, tp +{}",
                        e.mean_reversion->instrument.symbol, e.mean_reversion->window_ns / 1000000000,
                        percent_text(e.mean_reversion->entry_below_ppm), percent_text(e.mean_reversion->take_profit_ppm));
                } else if (e.wasm_strategy) {
                    const auto target = e.target_instrument
                        ? scenario.config.instrument_at(*e.target_instrument).symbol : std::string("all pairs");
                    rule = std::format("{} | {} (max {} KiB)", target, e.wasm_strategy->display_name,
                                       e.wasm_strategy->max_memory_kb);
                } else {
                    const auto& ts = e.strategy->instrument;
                    rule = std::format("{} | buy <= {} {}, sell >= {} {}", ts.symbol,
                        price_text(e.strategy->buy_price_atoms, ts), ts.quote_asset,
                        price_text(e.strategy->sell_price_atoms, ts), ts.quote_asset);
                }
                out += std::format("Strategy  | [{}] {} | {} {} | {}\n",
                    e.id, e.strategy_type, money_text(e.initial_quote_atoms, hspec), hspec.quote_asset, rule);
            }
            out += "Decision  | each event in config order, isolated multi-asset sub-ledger per strategy\n\n";
            return out;
        }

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
            const auto rule = e.wasm_strategy
                ? std::format("{} (max {} KiB)", e.wasm_strategy->display_name, e.wasm_strategy->max_memory_kb)
                : e.mean_reversion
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

    if (const auto& a = scenario.cross_arb) {
        return std::format(
            "Strategy  | cross_arb | {} <-> {} <-> {} | cycle budget {} {} | min net edge {}\n"
            "Cooldown  | {}\n"
            "Decision  | sequential spot legs as confirmed inventory arrives (no naked shorting)\n\n",
            a->anchor_spec.symbol, a->cross_spec.symbol, a->target_spec.symbol,
            money_text(a->trade_quote_atoms, a->anchor_spec), a->anchor_spec.quote_asset,
            percent_text(a->min_edge_ppm),
            a->cooldown_ns == 0 ? std::string("off")
                : std::format("pause {} ns after completing a 3-leg cycle", a->cooldown_ns));
    }

    if (const auto& l = scenario.lead_lag) {
        return std::format(
            "Strategy  | lead_lag | leader {} -> follower {} | window {} s | signal +{} | min lag {}\n"
            "Target    | take profit +{} (never below fee-adjusted cost) | qty {} {} | budget {} {}\n"
            "Stop-loss | {}\n"
            "Cooldown  | {}\n\n",
            l->leader_spec.symbol, l->follower_spec.symbol, l->window_ns / 1000000000,
            percent_text(l->signal_ppm), percent_text(l->lag_ppm),
            percent_text(l->take_profit_ppm),
            quantity_text(l->quantity_atoms, l->follower_spec), l->follower_spec.base_asset,
            money_text(l->buy_budget_quote_atoms, l->follower_spec), l->follower_spec.quote_asset,
            l->stop_loss_ppm == 0 ? std::string("off")
                : std::format("sell at market when follower value is {} ppm below cost", l->stop_loss_ppm),
            l->cooldown_ns == 0 ? std::string("off")
                : std::format("no buys for {} ns after a stop-loss", l->cooldown_ns));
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
    if (const auto& w = scenario.wasm_strategy) {
        return std::format(
            "Strategy  | {} | {} | max {} KiB memory\n"
            "Decision  | once per event inside isolated WebAssembly sandbox\n\n",
            scenario.strategy_type, w->display_name, w->max_memory_kb);
    }

    const auto& s = *scenario.strategy;
    const auto& tspec = s.instrument;
    return std::format(
        "{}"
        "Stop-loss | {}\n"
        "Cooldown  | {}\n"
        "Decision  | once per event, confirmed inventory and open orders\n\n",
        scenario.strategy_type == "threshold_maker"
            ? std::format("Strategy  | threshold_maker | post-only bid at <= {} {} | post-only ask at >= {} {}, "
                          "never below cost after the maker fee\n",
                          price_text(s.buy_price_atoms, tspec), tspec.quote_asset,
                          price_text(s.sell_price_atoms, tspec), tspec.quote_asset)
            : std::format("Strategy  | threshold | buy ask <= {} {} | sell bid >= {} {}, never below fee-adjusted cost\n",
                          price_text(s.buy_price_atoms, tspec), tspec.quote_asset,
                          price_text(s.sell_price_atoms, tspec), tspec.quote_asset),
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
        save_session_state(state_path_, session_->snapshot(), scenario_.symbols());
}

void PaperJournal::on_market(const MarketEvent& event, bool available, std::optional<Level> bid, std::optional<Level> ask)
{
    ++totals.events;
    if (available) {
        if (scenario_.config.instrument_count() > 1) {
            const auto& pspec = scenario_.config.instrument_at(event.instrument);
            const bool needs_bridge = !scenario_.home_asset.empty() && pspec.quote_asset != scenario_.home_asset;
            markouts.observe(event.instrument, event.time.receive_elapsed_ns, bid, ask, pspec,
                             find_bridge_bid(scenario_, session_, pspec.quote_asset), needs_bridge);
        } else {
            markouts.observe(event.time.receive_elapsed_ns, bid, ask, scenario_.config.instrument);
        }
    }
    for (const auto& row : markouts.take_done())
        if (exporter_) exporter_->markout(row);
    if (output_.journal && output_.market_lines) {
        if (scenario_.config.instrument_count() > 1) {
            write_console(std::format("Market #{} | {} | elapsed={} ns | execution {}\n",
                event.time.ordinal, scenario_.config.instrument_at(event.instrument).symbol,
                event.time.receive_elapsed_ns, available ? "AVAILABLE" : "BLOCKED (unavailable/stale book)"));
        } else {
            paper_market(event, available);
        }
    }
}

void PaperJournal::on_report(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal,
                             bool first)
{
    if (tui_) tui_->record(report, submitted, signal);
    const bool multi_inst = scenario_.config.instrument_count() > 1;
    if (output_.journal) {
        if (multi_inst)
            paper_order_multi(report, first, scenario_.config.instrument_at(report.order.instrument),
                              scenario_.home_spec());
        else
            paper_order(report, first, scenario_.config.instrument);
    }
    const std::string_view strat = !report.subledger.empty() ? std::string_view(report.subledger)
        : scenario_.has_strategy() ? std::string_view(scenario_.strategy_type) : std::string_view("script");
    if (exporter_) exporter_->order(submitted, strat, signal, report);
    totals.fills += report.result.fills.size();
    auto* strat_totals = report.subledger.empty() ? nullptr : &totals.by_strategy[report.subledger];
    if (strat_totals) strat_totals->fills += report.result.fills.size();
    for (const auto& fill : report.result.fills) {
        const auto fee_home = (multi_inst && session_) ? session_->fee_in_home_atoms(fill) : fill.fee_quote_atoms;
        totals.fees = amount_add(totals.fees, fee_home);
        if (fill.liquidity == Liquidity::maker) ++totals.maker_fills;
        if (strat_totals) {
            strat_totals->fees = amount_add(strat_totals->fees, fee_home);
            if (fill.liquidity == Liquidity::maker) ++strat_totals->maker_fills;
        }
        markouts.fill(fill, report.executed_ns, strat);
    }
    for (const auto& diagnostic : report.diagnostics) totals.fill_stats.add(diagnostic);
    checkpoint();
    if (!report.final) return;
    if (report.result.status == OrderStatus::filled) ++totals.fully_filled;
    if (report.result.status == OrderStatus::partially_filled) ++totals.partially_filled;
    if (report.result.status == OrderStatus::cancelled) ++totals.cancelled;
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
    const auto spec = scenario_.home_spec();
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
    const auto spec = scenario_.home_spec();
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
    const auto sym = scenario_.config.instrument_count() > 1
        ? std::format("{} ", scenario_.config.instrument_at(place.order.instrument).symbol)
        : std::string();
    write_console(std::format("Signal    | {}event #{} | {}{}\n", tag, time.ordinal, sym,
        place.signal == strategy::Signal::stop_loss ? "STOP-LOSS position value fell below the limit"
        : place.signal == strategy::Signal::arb_leg
            ? (place.order.side == Side::buy ? "ARB-LEG buy cross-pair leg" : "ARB-LEG sell cross-pair leg")
        : place.signal == strategy::Signal::buy ? (resting ? "BUY limit bid placed" : "BUY ask threshold reached")
        : place.signal == strategy::Signal::take_profit ? (resting ? "SELL limit ask placed" : "SELL bid threshold reached")
        : place.order.side == Side::buy ? (resting ? "BUY limit bid placed" : "BUY market order")
        : (resting ? "SELL limit ask placed" : "SELL market order")));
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
    const auto& session = *session_;
    if (scenario_.config.instrument_count() > 1) {
        paper_multi_summary(session, scenario_, totals);
        paper_fill_diagnostics(totals.fill_stats, markouts, scenario_.home_spec(), true, output_.compact_summary);
    } else {
        const auto& spec = scenario_.config.instrument;
        paper_summary(session.account(), totals, session.mark(), spec);
        paper_strategies_summary(session, spec);
        paper_fill_diagnostics(totals.fill_stats, markouts, spec, false, output_.compact_summary);
    }
    for (const auto& row : markouts.take_done(true))
        if (exporter_) exporter_->markout(row);
    if (exporter_) {
        exporter_->complete(command, session_path, scenario_path, scenario_, session, totals, markouts);
        write_console(std::format("Report    | {}\n", exporter_->summary_path()));
    }
}
} // namespace tickforge::app
