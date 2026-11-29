#include <tickforge/strategy/threshold.hpp>
#include <tickforge/strategy/threshold_maker.hpp>
#include <tickforge/strategy/mean_reversion.hpp>
#include <tickforge/strategy/mean_reversion_maker.hpp>
#include <tickforge/strategy/cross_arb.hpp>
#include <tickforge/strategy/lead_lag.hpp>
#include <source_location>
#include <stdexcept>
#include <string>
#include <cstdio>

using namespace tickforge;
void check(bool ok, std::source_location where = std::source_location::current())
{
    if (!ok) throw std::runtime_error("strategy contract failed at line " + std::to_string(where.line()));
}
// The first order a strategy places on this view, if any.
std::optional<Order> decide(strategy::Strategy& algorithm, const strategy::View& view)
{
    for (const auto& action : algorithm.on_market(view))
        if (const auto* place = std::get_if<strategy::Place>(&action)) return place->order;
    return std::nullopt;
}

void maker()
{
    using strategy::View;
    // Buy at <= 100.00, sell at >= 102.00, lot 0.002 BTC, taker 0.1%, maker 0.05%.
    strategy::ThresholdConfig config{10000, 10200, 200000, 1000000000, 1000, 1000, 0, 0, 500};
    strategy::ThresholdMaker algorithm(config);
    View view{{1, 0, 0, 0}, true, Level{9900, 1000000}, Level{10000, 1000000}, {10000000000, 0, 0, 0}, {}};
    auto actions = algorithm.on_market(view);
    const auto* bid = actions.size() == 1 ? std::get_if<strategy::Place>(&actions[0]) : nullptr;
    // The bid joins the best bid (99.00) because the threshold (100.00) would cross the ask.
    check(bid && bid->signal == strategy::Signal::buy && bid->order.type == OrderType::limit &&
          bid->order.post_only && bid->order.limit_price_atoms == 9900 && bid->order.quantity_atoms == 200000 &&
          bid->order.max_spend_quote_atoms == 0);
    const auto bid_order = bid->order;
    view.time.ordinal = 2;
    view.open_orders = {{bid_order, 0, false}};
    check(algorithm.on_market(view).empty()); // A resting bid is left alone, not chased.
    // Half the bid filled: stop the entry, and wait for the cancel before selling.
    view.time.ordinal = 3;
    view.balances = {9990095050, 9900000, 100000, 0};
    view.position = {9904950, 0};
    view.open_orders = {{bid_order, 100000, false}};
    actions = algorithm.on_market(view);
    check(actions.size() == 1 && std::get_if<strategy::Cancel>(&actions[0]) &&
          std::get<strategy::Cancel>(actions[0]).order_id == bid_order.id);
    view.time.ordinal = 4;
    view.open_orders[0].cancel_requested = true;
    check(algorithm.on_market(view).empty()); // The cancel is not repeated.
    // The bid is gone: ask for the 0.001 BTC held, never below 102.00 or break-even.
    view.time.ordinal = 5;
    view.balances = {9990095050, 0, 100000, 0};
    view.open_orders.clear();
    check(strategy::break_even_price(100000, view.balances, view.position, 500) == 9910);
    auto ask = decide(algorithm, view);
    check(ask && ask->side == Side::sell && ask->type == OrderType::limit && ask->post_only &&
          ask->limit_price_atoms == 10200 && ask->quantity_atoms == 100000);
    // Above the threshold the ask moves up to one tick over the bid, so it never crosses.
    strategy::ThresholdMaker high(config);
    view.bid = Level{10300, 1000000}; view.ask = Level{10400, 1000000};
    ask = decide(high, view);
    check(ask && ask->limit_price_atoms == 10301);
    // In reduce-only a flat maker places no bid.
    strategy::ThresholdMaker restricted(config);
    View flat{{1, 0, 0, 0}, true, Level{9900, 1000000}, Level{10000, 1000000}, {10000000000, 0, 0, 0}, {}, false, true};
    check(restricted.on_market(flat).empty());

    // Stop-loss with a resting ask: cancel the ask first, then sell at market.
    config.stop_loss_ppm = 10000;
    strategy::ThresholdMaker stopping(config);
    View held{{1, 0, 0, 0}, true, Level{9700, 1000000}, Level{9800, 1000000}, {9990095050, 0, 100000, 100000}, {9904950, 0}};
    held.open_orders = {{Order{7, Side::sell, 100000, 0, OrderType::limit, 10200, true}, 0, false}};
    actions = stopping.on_market(held);
    check(actions.size() == 1 && std::get<strategy::Cancel>(actions[0]).order_id == 7);
    held.time.ordinal = 2;
    held.balances.base_reserved = 0;
    held.open_orders.clear();
    actions = stopping.on_market(held);
    const auto* stop = actions.size() == 1 ? std::get_if<strategy::Place>(&actions[0]) : nullptr;
    check(stop && stop->signal == strategy::Signal::stop_loss && stop->order.type == OrderType::market &&
          stop->order.side == Side::sell && stop->order.quantity_atoms == 100000);
}
void mean_reversion()
{
    using strategy::View;
    constexpr std::int64_t second = 1000000000;
    // 3 s window, buy 1% below the average, take profit 1%, 0.001 BTC, 3 s max gap (any
    // stretch without a usable view counts, so the quiet 2.5 s below must stay under it).
    strategy::MeanReversionConfig config{3 * second, 10000, 10000, 100000, 1000000000, 1000, 1000, 0, 0, 3 * second};
    strategy::MeanReversion algorithm(config);
    std::int64_t ordinal = 0;
    const auto view = [&](std::int64_t elapsed, std::int64_t bid, std::int64_t ask, std::int64_t btc = 0,
                          std::int64_t cost = 0) {
        return View{{++ordinal, 0, 0, elapsed}, true, Level{bid, 1000000}, Level{ask, 1000000},
                    {10000000000, 0, btc, 0}, {cost, 0}};
    };
    const auto places = [](const std::vector<strategy::Action>& actions) {
        for (const auto& action : actions)
            if (const auto* place = std::get_if<strategy::Place>(&action)) return std::optional(place->order);
        return std::optional<Order>{};
    };
    // Warm-up: even a deep dip buys nothing before the window is full.
    check(!places(algorithm.on_market(view(0, 9999, 10001))) && !algorithm.warm());
    check(algorithm.status().starts_with("warming up: 0:01 of 0:03"));
    // A quiet second repeats the last mid; at 2.5 s the window (slots 0, 1, 2) is full.
    const auto warmed = algorithm.on_market(view(2500000000, 9999, 10001));
    check(algorithm.warm() && algorithm.average_price() == 10000 && algorithm.entry_price() == 9900 &&
          !places(warmed) && std::get_if<strategy::Notice>(&warmed.back()));
    // The current price joins the average before the decision, so a dip must be deep enough:
    // slots 1, 2, 3 = 100.00, 100.00, 94.99 -> average 98.33, buy line 97.35.
    const auto buy = places(algorithm.on_market(view(3 * second, 9498, 9500)));
    check(buy && buy->side == Side::buy && buy->quantity_atoms == 100000 && buy->max_spend_quote_atoms == 1000000000);
    // Holding at an average cost of 95.10: take profit 1% above it, at 96.06 or more.
    check(!places(algorithm.on_market(view(3 * second + 1, 9600, 9602, 100000, 9510000))));
    const auto sell = places(algorithm.on_market(view(3 * second + 2, 9606, 9608, 100000, 9510000)));
    check(sell && sell->side == Side::sell && sell->quantity_atoms == 100000);
    // More than max_gap without usable quotes: the history is stale, the warm-up restarts.
    View dark = view(4 * second, 9999, 10001);
    dark.available = false;
    check(!places(algorithm.on_market(dark)) && algorithm.warm());
    const auto after = algorithm.on_market(view(7 * second, 9000, 9002));
    check(!algorithm.warm() && !places(after) && std::get_if<strategy::Notice>(&after.front()));
    // Absolute prices are not part of this strategy: a zero entry or a partial-second window is invalid.
    bool refused = false;
    try { strategy::MeanReversion({1500000000, 10000, 10000, 100000, 1000000000, 1000, 1000}); }
    catch (const std::runtime_error&) { refused = true; }
    check(refused);
}

void mean_reversion_maker()
{
    using strategy::View;
    constexpr std::int64_t second = 1000000000;
    // 3 s window, entry 1% below average, take profit 1%, 0.001 BTC, maker fee 0.02% (200 ppm),
    // reprice 0.50% (5000 ppm), stop-loss 2% (20000 ppm), max gap 3 s.
    strategy::MeanReversionConfig config{3 * second, 10000, 10000, 100000, 1000000000, 1000, 1000, 20000, 0,
                                         3 * second, 200, 5000};
    strategy::MeanReversionMaker algorithm(config);
    std::int64_t ordinal = 0;
    const auto make_view = [&](std::int64_t elapsed, std::int64_t bid, std::int64_t ask) {
        return View{{++ordinal, 0, 0, elapsed}, true, Level{bid, 1000000}, Level{ask, 1000000},
                    {10000000000, 0, 0, 0}, {}};
    };
    // Warm-up: slots 0, 1, 2 at mid 100.00 -> warm at t=2s, entry_price = 99.00, rests post-only buy at 99.00.
    check(algorithm.on_market(make_view(0, 9999, 10001)).empty());
    auto actions = algorithm.on_market(make_view(2 * second, 9999, 10001));
    check(algorithm.warm() && actions.size() == 2 && std::get_if<strategy::Notice>(&actions[0]));
    const auto* placed = std::get_if<strategy::Place>(&actions[1]);
    check(placed && placed->signal == strategy::Signal::buy && placed->order.type == OrderType::limit &&
          placed->order.post_only && placed->order.limit_price_atoms == 9900 && placed->order.quantity_atoms == 100000);
    const auto resting_buy = placed->order;

    // Small move (mid 100.30 -> 3-slot avg 100.10, entry 99.09, drift +9 < ceil(9900*0.5%)=50): keep queue!
    auto v = make_view(3 * second, 10029, 10031);
    v.open_orders = {{resting_buy, 0, false}};
    check(algorithm.on_market(v).empty());

    // Larger upward drift (mid 102.10 -> slots 100.00, 100.30, 102.10 -> avg 100.80, entry 99.79, drift 79 >= 50):
    // cancels the stale resting bid so the next event can re-quote higher.
    v = make_view(4 * second, 10209, 10211);
    v.open_orders = {{resting_buy, 0, false}};
    actions = algorithm.on_market(v);
    check(actions.size() == 1 && std::get_if<strategy::Cancel>(&actions[0]) &&
          std::get<strategy::Cancel>(actions[0]).order_id == resting_buy.id);

    // Once cancelled, places the new post-only bid at the updated entry_price.
    actions = algorithm.on_market(make_view(4 * second + 1, 10209, 10211));
    placed = actions.size() == 1 ? std::get_if<strategy::Place>(&actions[0]) : nullptr;
    check(placed && placed->order.side == Side::buy && placed->order.limit_price_atoms == 9979 &&
          placed->order.id == resting_buy.id + 1);

    // Outage > max_gap while a bid rests: warm-up resets AND the stale resting bid is cancelled.
    const auto second_buy = placed->order;
    v = make_view(9 * second, 10209, 10211);
    v.open_orders = {{second_buy, 0, false}};
    actions = algorithm.on_market(v);
    check(!algorithm.warm() && actions.size() == 2 && std::get_if<strategy::Notice>(&actions[0]) &&
          std::get_if<strategy::Cancel>(&actions[1]));

    // Holding BTC (cost 99.02 for 0.001 BTC = 9902000 quote atoms): places post-only ask at
    // ceil(9902 * 1.01) = 10002, even while still warming up; then cancels ask & stops out on crash.
    v = make_view(9 * second + 1, 9950, 9960);
    v.balances = {9990098000, 0, 100000, 0};
    v.position = {9902000, 0};
    actions = algorithm.on_market(v);
    placed = actions.size() == 1 ? std::get_if<strategy::Place>(&actions[0]) : nullptr;
    check(placed && placed->signal == strategy::Signal::take_profit && placed->order.type == OrderType::limit &&
          placed->order.post_only && placed->order.limit_price_atoms == 10002);
    const auto resting_ask = placed->order;

    // Bid crashes > 2% below 99.02 (to 96.50): first cancels the resting ask reserving our BTC, then market sells.
    v = make_view(9 * second + 2, 9650, 9660);
    v.balances = {9990098000, 0, 100000, 100000};
    v.position = {9902000, 0};
    v.open_orders = {{resting_ask, 0, false}};
    actions = algorithm.on_market(v);
    check(actions.size() == 1 && std::get<strategy::Cancel>(actions[0]).order_id == resting_ask.id);
    v = make_view(9 * second + 3, 9650, 9660);
    v.balances = {9990098000, 0, 100000, 0};
    v.position = {9902000, 0};
    actions = algorithm.on_market(v);
    placed = actions.size() == 1 ? std::get_if<strategy::Place>(&actions[0]) : nullptr;
    check(placed && placed->signal == strategy::Signal::stop_loss && placed->order.type == OrderType::market &&
          placed->order.side == Side::sell);
}

int main()
{
    try {
        mean_reversion();
        mean_reversion_maker();
        strategy::Threshold algorithm({10000, 10200, 200000, 1000000000, 1000, 0});
        strategy::Strategy& interface = algorithm;
        strategy::View view{{1, 0, 0, 0}, false, Level{9900, 1000000}, Level{10000, 100000},
            {10000000000, 0, 0, 0}, {}};
        check(!decide(interface, view)); // Recovery/stale data must not trigger.
        ++view.time.ordinal; view.available = true;
        auto order = decide(interface, view);
        check(order && order->id == 1 && order->side == Side::buy && order->quantity_atoms == 200000);
        // Rejection leaves the account flat: no fictitious inventory transition.
        ++view.time.ordinal;
        order = decide(interface, view);
        check(order && order->side == Side::buy);
        // A partial fill is the only inventory we may sell, rounded down to step.
        ++view.time.ordinal; view.balances.base_total = 100500;
        check(!decide(interface, view));
        ++view.time.ordinal; view.bid = Level{10200, 1000000}; view.ask = Level{10300, 1000000};
        order = decide(interface, view);
        check(order && order->side == Side::sell && order->quantity_atoms == 100000 && order->id == 3);
        ++view.time.ordinal; view.balances.base_reserved = 1000;
        check(!decide(interface, view));
        ++view.time.ordinal; view.balances = {0, 0, 0, 0}; view.bid = Level{9900, 1000}; view.ask = Level{10000, 1000};
        check(!decide(interface, view)); // No spendable funds.
        ++view.time.ordinal; view.balances.quote_total = 10000000000; view.ask.reset();
        check(!decide(interface, view));
        ++view.time.ordinal; view.ask = Level{9800, 1000};
        check(!decide(interface, view)); // Crossed quotes are unusable.
        bool threw = false;
        try { decide(interface, view); } catch (const std::runtime_error&) { threw = true; }
        check(threw);
        threw = false;
        try { strategy::Threshold bad({10200, 10000, 1, 1, 1000, 0}); } catch (const std::runtime_error&) { threw = true; }
        check(threw);
        threw = false;
        try { strategy::Threshold bad({10000, 10200, 1000, 1, 1000, 1000001}); } catch (const std::runtime_error&) { threw = true; }
        check(threw);

        // Break-even selling: 0.002 BTC held at an average cost of 102.00 USDT, fee 0.1%.
        // The sale must return the cost after the fee: bid >= 102.00 / 0.999 = 102.102...
        strategy::Threshold careful({10000, 10200, 200000, 1000000000, 1000, 1000});
        strategy::View held{{1, 0, 0, 0}, true, Level{10200, 1000000}, Level{10300, 1000000},
            {0, 0, 200000, 0}, {20400000, 0}};
        check(!decide(careful, held)); // At the threshold, but the fee would realize a loss.
        ++held.time.ordinal; held.bid = Level{10210, 1000000};
        check(!decide(careful, held)); // 20420000 - 20420 fee < 20400000 cost.
        ++held.time.ordinal; held.bid = Level{10211, 1000000};
        order = decide(careful, held);
        check(order && order->side == Side::sell && order->quantity_atoms == 200000);
        // A thin best bid caps the sale (rounded to step) so it cannot slip to worse levels.
        ++held.time.ordinal; held.bid = Level{10211, 50500};
        order = decide(careful, held);
        check(order && order->side == Side::sell && order->quantity_atoms == 50000);
        ++held.time.ordinal; held.bid = Level{10211, 999};
        check(!decide(careful, held)); // Less than one quantity step is available.
        check(careful.last_signal() == strategy::Signal::none);

        // Stop-loss at 1% (10000 ppm) below the same 102.00 average cost:
        // limit = ceil(20400000 * 0.99) = 20196000 atoms, i.e. a bid of 100.98.
        strategy::ThresholdConfig stop_config{10000, 10200, 200000, 1000000000, 1000, 1000, 10000};
        strategy::Threshold stopping(stop_config);
        held.time.ordinal = 1; held.bid = Level{10099, 1000};
        check(!decide(stopping, held)); // 20198000 > limit: keep waiting.
        ++held.time.ordinal; held.bid = Level{10098, 1000};
        order = decide(stopping, held);
        check(order && order->side == Side::sell && order->quantity_atoms == 200000 &&
              stopping.last_signal() == strategy::Signal::stop_loss); // Whole position, not capped by the thin bid.
        ++held.time.ordinal; held.bid = Level{10300, 1000000}; held.ask = Level{10400, 1000000};
        order = decide(stopping, held);
        check(order && order->quantity_atoms == 200000 && stopping.last_signal() == strategy::Signal::take_profit);
        stop_config.stop_loss_ppm = 0;
        strategy::Threshold unprotected(stop_config);
        held.time.ordinal = 1; held.bid = Level{5000, 1000000}; held.ask = Level{5100, 1000000};
        check(!decide(unprotected, held)); // Without a stop the policy holds at any loss.
        threw = false;
        stop_config.stop_loss_ppm = 1000000;
        try { strategy::Threshold bad(stop_config); } catch (const std::runtime_error&) { threw = true; }
        check(threw);

        // Cooldown: 1 s of recorded time, started only once the view confirms the exit.
        strategy::ThresholdConfig cool_config{10000, 10200, 200000, 1000000000, 1000, 1000, 10000, 1000000000};
        strategy::Threshold cooling(cool_config);
        strategy::View view_c{{1, 0, 0, 0}, true, Level{10098, 1000000}, Level{10099, 1000000},
            {0, 0, 200000, 0}, {20400000, 0}};
        check(decide(cooling, view_c) && cooling.last_signal() == strategy::Signal::stop_loss);
        check(!cooling.started_cooldown_until()); // A proposal alone proves nothing.
        view_c.time = {2, 0, 0, 100}; // Stop rejected: BTC is still held, so the stop retries.
        check(decide(cooling, view_c) && cooling.last_signal() == strategy::Signal::stop_loss &&
              !cooling.started_cooldown_until());
        view_c.time = {3, 0, 0, 200}; view_c.balances = {10000000000, 0, 0, 0}; view_c.position = {0, -300000};
        view_c.available = false; // Confirmed balances start the pause even without quotes.
        check(!decide(cooling, view_c) && cooling.started_cooldown_until() == 1000000200);
        view_c.time = {4, 0, 0, 1000000199}; view_c.available = true; // Buy condition holds below.
        view_c.ask = Level{9900, 1000000}; view_c.bid = Level{9800, 1000000};
        check(!decide(cooling, view_c) && !cooling.started_cooldown_until()); // Still cooling.
        view_c.time = {5, 0, 0, 1000000200};
        check(decide(cooling, view_c) && cooling.last_signal() == strategy::Signal::buy);
        // A take-profit proposal clears a pending stop, so it never starts a cooldown.
        strategy::Threshold profit(cool_config);
        view_c = {{1, 0, 0, 0}, true, Level{10098, 1000000}, Level{10099, 1000000}, {0, 0, 200000, 0}, {20400000, 0}};
        check(decide(profit, view_c) && profit.last_signal() == strategy::Signal::stop_loss);
        view_c.time = {2, 0, 0, 100}; view_c.bid = Level{10300, 1000000}; view_c.ask = Level{10400, 1000000};
        check(decide(profit, view_c) && profit.last_signal() == strategy::Signal::take_profit);
        view_c.time = {3, 0, 0, 200}; view_c.balances = {10000000000, 0, 0, 0}; view_c.position = {0, 100000};
        view_c.bid = Level{9800, 1000000}; view_c.ask = Level{9900, 1000000};
        check(decide(profit, view_c) && !profit.started_cooldown_until() && profit.last_signal() == strategy::Signal::buy);
        threw = false;
        try { strategy::Threshold bad({10000, 10200, 1000, 1, 1000, 1000, 0, 1}); } catch (const std::runtime_error&) { threw = true; }
        check(threw); // A cooldown without a stop-loss would silently do nothing.

        // Account risk state: reduce-only blocks buys but keeps exits; a halt blocks both.
        strategy::Threshold restricted(cool_config);
        strategy::View risky{{1, 0, 0, 0}, true, Level{9800, 1000000}, Level{9900, 1000000},
            {10000000000, 0, 0, 0}, {}, false, true};
        check(!decide(restricted, risky)); // Buy condition holds, but buys are not allowed.
        risky.time.ordinal = 2; risky.balances = {0, 0, 200000, 0}; risky.position = {20400000, 0};
        risky.bid = Level{10098, 1000000}; risky.ask = Level{10099, 1000000};
        check(decide(restricted, risky) && restricted.last_signal() == strategy::Signal::stop_loss);
        risky.time.ordinal = 3; risky.sells_allowed = false;
        check(!decide(restricted, risky)); // Halted: not even a stop-loss is proposed.
        maker();

        // Custom instrument (XRPUSDT, 4 price decimals, tick=2, min_notional=5 USDT):
        // sub-$5 dust after a partial fill stays quiet instead of proposing rejected exits.
        InstrumentSpec xrp{"BINANCE_SPOT", "XRPUSDT", "XRP", "USDT", 4, 8, 8,
                           2, 10000000, 100000000, 0, 0, 0, 500000000, true};
        strategy::ThresholdConfig xrp_cfg{5000, 5200, 2000000000, 2000000000, 10000000, 1000, 0, 0, 200, xrp};
        strategy::ThresholdMaker xrp_maker(xrp_cfg);
        // Dust position of 2 XRP (~1.05 USDT < 5 USDT min_notional): maker proposes nothing!
        strategy::View dust_view{{1, 0, 0, 0}, true, Level{5250, 5000000000}, Level{5254, 5000000000},
                                 {5000000000, 0, 200000000, 0}, {100000000, 0}};
        check(xrp_maker.on_market(dust_view).empty());
        // Full 20 XRP (~10.50 USDT >= 5 USDT): ask aligns to tick=2 at 5250 + 2 = 5252!
        strategy::View full_view{{2, 0, 0, 1}, true, Level{5250, 5000000000}, Level{5254, 5000000000},
                                 {5000000000, 0, 2000000000, 0}, {1000000000, 0}};
        const auto xrp_ask = decide(xrp_maker, full_view);
        check(xrp_ask && xrp_ask->limit_price_atoms == 5252 && xrp_ask->quantity_atoms == 2000000000);

        // CrossArb: 3-leg cross-currency arbitrage cycle (USDT -> BTC -> ETH -> USDT).
        InstrumentSpec btcusdt = btcusdt_legacy_spec();
        btcusdt.quantity_step_atoms = 1000;
        InstrumentSpec ethusdt{"BINANCE_SPOT", "ETHUSDT", "ETH", "USDT", 2, 8, 8, 1, 10000};
        InstrumentSpec ethbtc{"BINANCE_SPOT", "ETHBTC", "ETH", "BTC", 5, 8, 8, 1, 100000};
        strategy::CrossArb arb({0, 1, 2, btcusdt, ethusdt, ethbtc, 10000000000, 1000, 500, 0});
        // BTC ask = 80000.00, ETHBTC ask = 0.02800 (implied ETH = 2240.00), ETHUSDT bid = 2260.00 (+0.74% net edge).
        strategy::View tri_v{{1, 0, 0, 0}, true, Level{7999000, 5000000}, Level{8000000, 5000000},
                             {10000000000, 0, 0, 0}, {}};
        tri_v.markets = {
            {0, btcusdt, true, Level{7999000, 5000000}, Level{8000000, 5000000}},
            {1, ethusdt, true, Level{226000, 50000000}, Level{226100, 50000000}},
            {2, ethbtc, true, Level{2799, 50000000}, Level{2800, 50000000}},
        };
        tri_v.assets = {{"USDT", {10000000000, 0, 0, 8}}, {"BTC", {0, 0, 0, 8}}, {"ETH", {0, 0, 0, 8}}};
        const auto leg1 = decide(arb, tri_v);
        check(leg1 && leg1->instrument == 0 && leg1->side == Side::buy);
        // Confirmed BTC arrives -> Leg 2 buys ETH on ETHBTC.
        tri_v.time.ordinal = 2;
        tri_v.assets["USDT"].total = 4000000;
        tri_v.assets["BTC"] = {124000, 0, 9996000000, 8};
        const auto leg2 = decide(arb, tri_v);
        check(leg2 && leg2->instrument == 2 && leg2->side == Side::buy && leg2->max_spend_quote_atoms == 124000);
        // Confirmed ETH arrives -> Leg 3 sells ETH on ETHUSDT and completes cycle #1.
        tri_v.time.ordinal = 3;
        tri_v.assets["BTC"] = {0, 0, 0, 8};
        tri_v.assets["ETH"] = {4400000, 0, 9996000000, 8};
        const auto leg3 = decide(arb, tri_v);
        check(leg3 && leg3->instrument == 1 && leg3->side == Side::sell && arb.completed_cycles() == 1);

        // Holdings outside the cycle (0.5 BTC, 1 ETH) are never traded: each leg spends only
        // what the previous leg produced.
        strategy::CrossArb held_arb({0, 1, 2, btcusdt, ethusdt, ethbtc, 10000000000, 1000, 500, 0});
        auto held_v = tri_v;
        held_v.time.ordinal = 1;
        held_v.assets = {{"USDT", {10000000000, 0, 0, 8}}, {"BTC", {50000000, 0, 4000000000, 8}},
                         {"ETH", {100000000, 0, 226000000, 8}}};
        check(decide(held_arb, held_v).has_value());
        held_v.time.ordinal = 2;
        held_v.assets["USDT"].total = 4000000;
        held_v.assets["BTC"].total = 50000000 + 124000;
        const auto held_leg2 = decide(held_arb, held_v);
        check(held_leg2 && held_leg2->instrument == 2 && held_leg2->max_spend_quote_atoms == 124000);
        held_v.time.ordinal = 3;
        held_v.assets["BTC"].total = 50000000;
        held_v.assets["ETH"].total = 100000000 + 4400000;
        const auto held_leg3 = decide(held_arb, held_v);
        check(held_leg3 && held_leg3->instrument == 1 && held_leg3->quantity_atoms == 4400000);

        // A leg 1 that never filled (rejected by risk) ends the cycle; old BTC is not converted.
        strategy::CrossArb rejected_arb({0, 1, 2, btcusdt, ethusdt, ethbtc, 10000000000, 1000, 500, 0});
        auto rejected_v = tri_v;
        rejected_v.time.ordinal = 1;
        rejected_v.assets = {{"USDT", {10000000000, 0, 0, 8}}, {"BTC", {50000000, 0, 4000000000, 8}},
                             {"ETH", {0, 0, 0, 8}}};
        check(decide(rejected_arb, rejected_v).has_value());
        rejected_v.time.ordinal = 2;
        const auto after_reject = rejected_arb.on_market(rejected_v);
        check(after_reject.size() == 1 && std::get_if<strategy::Notice>(&after_reject[0]));

        // LeadLag: BTCUSDT rallies +1% over 2 s while ETHUSDT stays flat -> buys ETHUSDT, then takes profit.
        constexpr std::int64_t sec = 1000000000;
        strategy::LeadLag ll({0, 1, btcusdt, ethusdt, 2 * sec, 5000, 3000, 5000, 1000000, 3000000000, 500});
        strategy::View ll_v{{1, 0, 0, 0}, true, Level{199900, 50000000}, Level{200100, 50000000},
                            {5000000000, 0, 0, 0}, {}};
        ll_v.assets = {{"USDT", {5000000000, 0, 0, 8}}, {"ETH", {0, 0, 0, 8}}};
        ll_v.markets = {{0, btcusdt, true, Level{7999000, 5000000}, Level{8001000, 5000000}},
                        {1, ethusdt, true, Level{199900, 50000000}, Level{200100, 50000000}}};
        check(!decide(ll, ll_v) && !ll.warm());
        ll_v.time = {2, 0, 0, 2 * sec};
        ll_v.markets[0] = {0, btcusdt, true, Level{8079000, 5000000}, Level{8081000, 5000000}}; // +1.00%
        const auto ll_buy = decide(ll, ll_v);
        check(ll.warm() && ll_buy && ll_buy->instrument == 1 && ll_buy->side == Side::buy && ll_buy->quantity_atoms == 1000000);
        // ETHUSDT catches up +1.00% (2020.00) -> sells 0.01 ETH at take-profit.
        ll_v.time = {3, 0, 0, 2 * sec + 100};
        ll_v.assets["ETH"] = {1000000, 0, 200100000, 8};
        ll_v.markets[1] = {1, ethusdt, true, Level{202000, 50000000}, Level{202100, 50000000}};
        const auto ll_sell = decide(ll, ll_v);
        check(ll_sell && ll_sell->instrument == 1 && ll_sell->side == Side::sell && ll_sell->quantity_atoms == 1000000);

        return 0;
    } catch (const std::exception& error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
