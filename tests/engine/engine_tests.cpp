#include <tickforge/engine/session.hpp>
#include <tickforge/strategy/cross_arb.hpp>
#include <tickforge/strategy/threshold.hpp>
#include <tickforge/strategy/threshold_maker.hpp>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tickforge;

namespace {
void check(bool ok, const char* what)
{
    if (!ok) throw std::runtime_error(std::string("engine contract failed: ") + what);
}

// Records the callbacks a session makes, as text, to compare runs exactly.
class Trace final : public engine::SessionObserver {
public:
    std::vector<std::string> lines;
    void on_market(const MarketEvent& event, bool available, std::optional<Level> bid, std::optional<Level>) override
    {
        lines.push_back("market " + std::to_string(event.time.ordinal) + (available ? " available" : " blocked") +
                        (bid ? " bid " + std::to_string(bid->price_atoms) : ""));
    }
    void on_report(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal,
                   bool first) override
    {
        lines.push_back("report " + std::to_string(report.order.id) + " " + std::string(signal) + " at " +
                        std::to_string(submitted.ordinal) + (first ? " first" : "") + (report.final ? " final" : "") +
                        " fills " + std::to_string(report.result.fills.size()));
    }
    void on_signal(const EventTime& time, const strategy::Place& place) override
    {
        lines.push_back("signal " + std::to_string(time.ordinal) + " order " + std::to_string(place.order.id));
    }
};

template<class Data> MarketEvent event(std::int64_t ordinal, Data data)
{
    return {{ordinal, 0, 0, ordinal * 1000000}, std::move(data)};
}

engine::SessionConfig config()
{
    engine::SessionConfig settings;
    settings.execution.quantity_step_atoms = 1000;
    settings.initial_quote_atoms = 100000000000; // 1000 USDT
    return settings;
}

std::vector<MarketEvent> market()
{
    return {event(1, BookSnapshot{1, {{9900, 1000000}}, {{10000, 1000000}}}),
            event(2, BookUpdate{2, 2, {{9900, 0}, {10300, 1000000}}, {{10000, 0}, {10400, 1000000}}}),
            event(3, BookUpdate{3, 3, {{10300, 500000}}, {}})};
}

std::vector<std::string> run_strategy()
{
    Trace trace;
    // Buy at <= 100.00, sell at >= 102.00, 0.002 BTC, budget 10 USDT, taker 0.1%.
    engine::Session session(config(),
        std::make_unique<strategy::Threshold>(strategy::ThresholdConfig{10000, 10200, 200000, 1000000000, 1000, 1000}),
        trace);
    for (const auto& item : market()) session.on_event(item);
    session.finish();
    check(session.account().balances().base_total == 0 && session.account().position().realized_pnl_quote > 0,
          "the strategy buys at 100.00 and sells at 103.00 for a profit");
    return trace.lines;
}

void strategy_loop()
{
    const auto lines = run_strategy();
    const std::vector<std::string> expected{
        "market 1 available bid 9900", "signal 1 order 1", "report 1 buy at 1 first final fills 1",
        "market 2 available bid 10300", "signal 2 order 2", "report 2 take_profit at 2 first final fills 1",
        "market 3 available bid 10300"};
    check(lines == expected, "events, decisions, and reports follow the shared loop order");
    check(run_strategy() == lines, "the same events reproduce the same run");
}

void scripted_orders()
{
    Trace trace;
    engine::Session session(config(), nullptr, trace);
    bool refused = false;
    try { session.submit({1, Side::buy, 100000, 1000000000}, "script"); } catch (const std::runtime_error&) { refused = true; }
    check(refused, "an order needs a market event first");
    session.on_event(market()[0]);
    session.submit({1, Side::buy, 100000, 1000000000}, "script");
    check(session.account().balances().base_total == 100000 && trace.lines.back() == "report 1 script at 1 first final fills 1",
          "a scripted order executes at the last event");
    check(!session.cancel(1), "a filled order has nothing to cancel");
    session.finish();
    check(session.mark() && session.mark()->price_atoms == 9900 && session.initial_equity() == 100000000000,
          "the mark is the last trusted bid; equity starts at the initial quote");
}

void persist_and_restore_across_restart()
{
    auto settings = config();
    settings.execution.maker_fee_ppm = 500;

    // Case 1: a partially filled scripted resting limit buy survives finish(true),
    // reconciles its remaining budget, and fills its remainder after a restart.
    Trace script_trace;
    engine::Session p1(settings, nullptr, script_trace);
    p1.on_event({{1, 0, 0, 0}, BookSnapshot{1, {{9900, 100000}}, {{10100, 500000}}}});
    p1.submit({1, Side::buy, 200000, 0, OrderType::limit, 9900, true}, "script");
    p1.on_event({{2, 0, 0, 1000}, Trade{9900, 200000, 1, Aggressor::sell}}); // 100000 queue + 100000 partial fill
    p1.finish(true);
    const auto partial_state = p1.snapshot();
    check(partial_state.open_orders.size() == 1 && partial_state.open_orders[0].order.order.id == 1 &&
          partial_state.open_orders[0].order.filled_quantity_atoms == 100000 &&
          partial_state.open_orders[0].order.remaining_quantity_atoms == 100000 &&
          partial_state.account.balances.base_total == 100000 && partial_state.account.balances.quote_reserved > 0,
          "partially filled resting buy survives finish(true) in the snapshot");

    auto broken = partial_state;
    ++broken.initial_equity_quote;
    bool rejected = false;
    try {
        engine::Session bad(settings, nullptr, script_trace, &broken);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    check(rejected, "tampered initial equity violates conservation and is refused");

    engine::Session p2(settings, nullptr, script_trace, &partial_state);
    p2.on_event({{1, 0, 0, 0}, BookSnapshot{10, {{9800, 500000}}, {{9850, 500000}}}}); // crossed while offline
    p2.finish(false);
    check(p2.account().balances().base_total == 200000 && p2.account().balances().quote_reserved == 0,
          "restored partially filled buy fills its remainder on a crossed snapshot and releases slack");

    // Case 2: ThresholdMaker places resting buy #1 before restart, fills it after restart,
    // and numbers its subsequent take-profit ask as order #2 (avoiding ID collision).
    const strategy::ThresholdConfig maker_cfg{10000, 10200, 200000, 1000000000, 1000, 1000, 0, 0, 500};
    Trace first_trace;
    engine::Session first(settings, std::make_unique<strategy::ThresholdMaker>(maker_cfg), first_trace);
    first.on_event({{1, 0, 0, 0}, BookSnapshot{1, {{9900, 100000}}, {{10100, 500000}}}});
    first.finish(true);
    const auto saved = first.snapshot();
    check(saved.open_orders.size() == 1 && saved.open_orders[0].order.order.id == 1,
          "strategy resting buy survives finish(true)");

    Trace second_trace;
    engine::Session second(settings, std::make_unique<strategy::ThresholdMaker>(maker_cfg), second_trace, &saved);
    second.on_event({{1, 0, 0, 0}, BookSnapshot{10, {{9800, 500000}}, {{9850, 500000}}}});
    second.on_event({{2, 0, 0, 1000}, BookSnapshot{11, {{10150, 500000}}, {{10200, 100000}}}});
    second.on_event({{3, 0, 0, 2000}, Trade{10300, 50000, 2, Aggressor::buy}}); // trades through resting ask #2 at 102.00
    second.finish(false);
    check(second.account().balances().base_total == 0 && second.account().balances().quote_reserved == 0 &&
          second.account().position().realized_pnl_quote > 0,
          "resumed strategy numbers new sell as order #2 and closes position cleanly");
}

void multi_strategy_portfolio_and_stp()
{
    auto settings = config(); // 1000 USDT total
    settings.execution.maker_fee_ppm = 200;

    // Two strategies on one account:
    // 1) "maker" (400 USDT + 0.002 BTC @ 101.00 cost = 0.202 USDT): ThresholdMaker selling >= 102.00;
    // 2) "taker" (400 USDT, max_loss = 0.003 USDT): Threshold buying <= 103.00, selling >= 105.00.
    // 199.798 USDT remains unallocated in the account; account max_loss = 0.005 USDT.
    settings.initial_quote_atoms = 99979800000;
    settings.initial_base_atoms = 200000;
    settings.initial_base_cost_atoms = 20200000;
    settings.risk.max_loss_quote = 500000;

    const strategy::ThresholdConfig maker_cfg{9500, 10200, 200000, 1000000000, 1000, 1000, 0, 0, 200};
    const strategy::ThresholdConfig taker_cfg{10300, 10500, 200000, 5000000000, 1000, 1000, 0, 0, 200};

    auto make_slots = [&] {
        std::vector<engine::StrategySlot> slots;
        slots.push_back({"maker", 40000000000, 200000, 20200000, {}, std::nullopt,
                         std::make_unique<strategy::ThresholdMaker>(maker_cfg)});
        slots.push_back({"taker", 40000000000, 0, 0, {300000, 0, 0}, std::nullopt,
                         std::make_unique<strategy::Threshold>(taker_cfg)});
        return slots;
    };

    Trace trace;
    engine::Session session(settings, make_slots(), trace);
    // Event #1: bid 101.50, ask 102.50 (only 0.001 BTC at 102.50, and 0.005 BTC at 103.00).
    // - "maker" runs first: places post-only ask #1 for 0.002 BTC @ 102.00 (inside the spread!).
    // - "taker" runs second: ask <= 103.00 triggers market buy #2 for 0.002 BTC, which IMMEDIATELY
    //   meets "maker"'s virtual resting ask #1 at 102.00 -> cancel_taker STP blocks #2 before
    //   any self-trade occurs, keeping #1 resting!
    session.on_event({{1, 0, 0, 0}, BookSnapshot{1, {{10150, 500000}}, {{10250, 100000}, {10300, 500000}}}});
    check(session.open_orders("maker").size() == 1 && session.open_orders("maker")[0].order.id == 1 &&
          session.account().subledger("taker").balances.base_total == 0,
          "STP prevents taker strategy from self-trading against sibling maker's resting ask");

    // Persist and restore the multi-strategy session (and verify mismatched strategy IDs fail).
    session.finish(true);
    const auto saved = session.snapshot();
    check(saved.strategy_risks.size() == 2 && saved.open_orders.size() == 1 &&
          saved.open_orders[0].order.subledger == "maker",
          "snapshot preserves strategy risk guards and resting order ownership");

    bool mismatch_rejected = false;
    try {
        std::vector<engine::StrategySlot> wrong;
        wrong.push_back({"other", 40000000000, 200000, 20200000, {}, std::nullopt,
                         std::make_unique<strategy::ThresholdMaker>(maker_cfg)});
        wrong.push_back({"taker", 40000000000, 0, 0, {}, std::nullopt,
                         std::make_unique<strategy::Threshold>(taker_cfg)});
        engine::Session bad(settings, std::move(wrong), trace, &saved);
    } catch (const std::invalid_argument&) {
        mismatch_rejected = true;
    }
    check(mismatch_rejected, "changing strategy IDs across a restart is refused");

    engine::Session resumed(settings, make_slots(), trace, &saved);
    // Buyer lifts maker's resting ask #1 (trade-through at 102.50), realizing profit for "maker" only;
    // then "taker" buys 0.002 BTC at 102.50 (order #3!), price drops to 101.00 -> "taker" hits its
    // 0.01 USDT max_loss and enters reduce-only, while "maker" stays normal!
    resumed.on_event({{1, 0, 0, 0}, BookSnapshot{2, {{10150, 500000}}, {{10250, 500000}}}});
    resumed.on_event({{2, 0, 0, 1000}, Trade{10250, 200000, 1, Aggressor::buy}}); // fills maker #1, then taker buys #3!
    check(resumed.account().subledger("maker").position.realized_pnl_quote > 0 &&
          resumed.account().subledger("taker").balances.base_total == 200000,
          "maker realizes profit in its sub-ledger while taker opens its own position");

    resumed.on_event({{3, 0, 0, 2000}, BookSnapshot{3, {{10100, 500000}}, {{10200, 500000}}}});
    const auto views = resumed.strategies();
    check(views[0].risk.state() == execution::TradingState::normal &&
          views[1].risk.state() == execution::TradingState::reduce_only &&
          resumed.risk().state() == execution::TradingState::normal,
          "taker loss quarantines only taker into reduce-only; maker and account stay normal");
    resumed.finish(false);
}

void multi_instrument_cross_arb_loop()
{
    InstrumentSpec btcusdt = btcusdt_legacy_spec();
    btcusdt.quantity_step_atoms = 1000;
    InstrumentSpec ethusdt{"BINANCE_SPOT", "ETHUSDT", "ETH", "USDT", 2, 8, 8, 1, 10000};
    InstrumentSpec ethbtc{"BINANCE_SPOT", "ETHBTC", "ETH", "BTC", 5, 8, 8, 1, 100000};

    engine::SessionConfig cfg;
    cfg.execution.fee_ppm = 500;
    cfg.execution.maker_fee_ppm = 200;
    cfg.execution.quantity_step_atoms = 1000;
    cfg.execution.instruments = {btcusdt, ethusdt, ethbtc};
    cfg.home_asset = "USDT";
    cfg.initial_assets = {{"USDT", {20000000000, 0}}}; // 200 USDT

    auto arb = std::make_unique<strategy::CrossArb>(
        strategy::CrossArbConfig{0, 1, 2, btcusdt, ethusdt, ethbtc, 10000000000, 1000, 500, 0});
    auto* arb_ptr = arb.get();

    Trace trace;
    engine::Session session(cfg, std::move(arb), trace);
    session.on_event({{1, 0, 0, 0}, BookSnapshot{1, {{7999000, 5000000}}, {{8000000, 5000000}}}, 0});
    session.on_event({{2, 0, 0, 10}, BookSnapshot{1, {{226000, 50000000}}, {{226100, 50000000}}}, 1});
    // Event #3 synchronizes ETHBTC with a +0.74% forward dislocation: with 0 latency all 3 legs
    // (BUY BTCUSDT -> BUY ETHBTC -> SELL ETHUSDT) execute immediately on event #3!
    session.on_event({{3, 0, 0, 20}, BookSnapshot{1, {{2799, 50000000}}, {{2800, 50000000}}}, 2});
    session.finish();

    check(arb_ptr->completed_cycles() == 1 && session.account().asset("ETH").total == 0 &&
          session.account().position().realized_pnl_quote > 0 &&
          session.valuation() && session.valuation()->equity_quote > 20000000000,
          "CrossArb completes all 3 legs across BTCUSDT, ETHBTC, and ETHUSDT for a net USDT profit");
}
} // namespace

int main()
{
    try {
        strategy_loop();
        scripted_orders();
        persist_and_restore_across_restart();
        multi_strategy_portfolio_and_stp();
        multi_instrument_cross_arb_loop();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
