#include <tickforge/accounting/account.hpp>
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <cstdio>
#include <format>
#include <limits>
#include <stdexcept>

namespace {
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class Function> void rejects(Function function)
{
    bool rejected = false;
    try { function(); } catch (const std::exception&) { rejected = true; }
    check(rejected, "expected rejection");
}
}

int main()
{
    using namespace tickforge;
    using namespace tickforge::accounting;
    try {
        constexpr auto maximum = std::numeric_limits<std::int64_t>::max();
        check(amount_multiply_divide(maximum, 100, 100, false) == maximum, "intermediate product must not overflow");
        check(amount_multiply_divide(maximum, 1000000000, 1000000000, true) == maximum, "large divisor boundary");
        check(amount_multiply_divide(maximum, 2, 100, false) == maximum / 50, "large floor division");
        check(amount_multiply_divide(maximum, 2, 100, true) == maximum / 50 + 1, "large ceiling division");
        for (std::int64_t left = 0; left < 200; left += 13)
            for (std::int64_t right = 0; right < 180; right += 11)
                for (const std::int64_t divisor : {1, 3, 100, 1000000}) {
                    const auto product = left * right;
                    check(amount_multiply_divide(left, right, divisor, false) == product / divisor, "floor arithmetic");
                    check(amount_multiply_divide(left, right, divisor, true) == product / divisor + (product % divisor != 0), "ceiling arithmetic");
                }
        rejects([&] { amount_add(maximum, 1); });
        rejects([&] { amount_multiply(maximum, 2); });
        rejects([&] { amount_multiply_divide(maximum, 101, 100, false); });
        rejects([&] { amount_multiply_divide(1, 1, 1000000001, false); });
        rejects([&] { amount_subtract(1, 2); });

        for (std::int64_t value = 0; value < 120; value += 7)
            for (std::int64_t denominator = 1; denominator < 60; denominator += 4)
                for (std::int64_t numerator = 0; numerator <= denominator; numerator += 3) {
                    const auto product = value * numerator;
                    check(amount_fraction(value, numerator, denominator, false) == product / denominator, "floor fraction");
                    check(amount_fraction(value, numerator, denominator, true) ==
                          product / denominator + (product % denominator != 0), "ceiling fraction");
                }
        check(amount_fraction(maximum, maximum - 1, maximum, false) == maximum - 1, "fraction with a huge denominator");
        check(amount_fraction(maximum, 1, 3, true) == maximum / 3 + 1, "huge value fraction rounds up");
        check(amount_fraction(maximum, maximum, maximum, true) == maximum, "whole fraction is exact");
        rejects([&] { amount_fraction(1, 2, 1, false); });
        rejects([&] { amount_fraction(1, 0, 0, false); });
        rejects([&] { amount_fraction(-1, 0, 1, false); });
        constexpr auto minimum = std::numeric_limits<std::int64_t>::min();
        check(signed_add(-5, 3) == -2 && signed_subtract(3, 5) == -2, "signed arithmetic");
        check(signed_add(maximum, minimum) == -1 && signed_subtract(-1, maximum) == minimum, "signed boundaries");
        rejects([&] { signed_add(maximum, 1); });
        rejects([&] { signed_add(minimum, -1); });
        rejects([&] { signed_subtract(minimum, 1); });
        rejects([&] { signed_subtract(0, minimum); });

        rejects([&] { Account invalid(-1, 0, 0); });
        rejects([&] { Account invalid(0, 0, 1); });
        rejects([&] { Account invalid(0, 1, -1); });

        Account account(100000000000, 0, 0); // 1000 USDT
        account.reserve({1, Side::buy, 300000, 30000000000});
        check(account.balances().quote_reserved == 30000000000 && account.balances().available_quote() == 70000000000,
              "buy reservation must reduce available funds, not total cash");
        check(account.pending_buy_quantity() == 300000, "pending buy quantity must be tracked");
        const Fill purchase{1, 1, Side::buy, 6500100, 100000, 6500100000, 6500100};
        check(account.apply_fill(purchase), "first fill must apply");
        check(account.balances().quote_total == 93493399900 && account.balances().base_total == 100000 &&
              account.balances().quote_reserved == 23493399900 && account.pending_buy_quantity() == 200000,
              "buy must debit notional plus fee and reduce its reserve");
        check(account.position() == Position{6506600100, 0}, "buy cost basis includes the commission");
        auto before = account.balances();
        check(!account.apply_fill(purchase) && account.balances() == before &&
              account.position() == Position{6506600100, 0}, "duplicate fill must be idempotent");
        auto conflicting = purchase; ++conflicting.fee_quote_atoms;
        rejects([&] { account.apply_fill(conflicting); });
        check(account.balances() == before, "conflicting receipt must not change money");
        check(account.release(1) && !account.release(1), "reserve release must be idempotent");
        check(account.balances().quote_reserved == 0 && account.pending_buy_quantity() == 0,
              "terminal order must release all unused funds");
        check(!account.apply_fill(purchase), "duplicate must remain harmless after closing order");
        auto late = purchase; late.id = 2;
        rejects([&] { account.apply_fill(late); });
        rejects([&] { account.reserve({1, Side::buy, 1000, 1}); });

        account.reserve({2, Side::sell, 100000, 0});
        check(account.balances().available_base() == 0 && account.balances().base_total == 100000,
              "sell reservation must not spend BTC before a fill");
        const Fill sale{2, 2, Side::sell, 6500000, 100000, 6500000000, 6500000};
        check(account.apply_fill(sale), "sell fill must apply");
        check(account.balances().quote_total == 99986899900 && account.balances().base_total == 0 &&
              account.balances().base_reserved == 0, "sell credits proceeds net of commission");
        check(account.position() == Position{0, -13100100}, "round trip realizes spread and both commissions");
        check(account.balances().quote_total + account.position().base_cost_quote -
              account.position().realized_pnl_quote == 100000000000, "cash plus cost minus realized PnL is conserved");
        account.release(2);
        before = account.balances();
        rejects([&] { account.reserve({3, Side::sell, 1, 0}); });
        rejects([&] { account.reserve({3, Side::buy, 1, 100000000000}); });
        check(account.balances() == before, "failed reservations must not alter balances");

        Account overflow(100, maximum, 0);
        overflow.reserve({1, Side::buy, 1, 10});
        before = overflow.balances();
        rejects([&] { overflow.apply_fill({1, 1, Side::buy, 100, 1, 1, 0}); });
        check(overflow.balances() == before, "overflowing fill must be atomic");
        Account bounded(100, 0, 0);
        bounded.reserve({1, Side::buy, 1, 10});
        before = bounded.balances();
        rejects([&] { bounded.apply_fill({1, 1, Side::buy, 100, 1, 10, 1}); });
        rejects([&] { bounded.apply_fill({1, 1, Side::buy, 100, 2, 1, 0}); });
        rejects([&] { bounded.apply_fill({1, 1, Side::buy, 100, 1, 0, 0}); });
        check(bounded.balances() == before, "invalid fills must leave all reserves intact");

        // Average cost across two buy prices, then partial and full sales.
        Account average(100000, 0, 0);
        average.reserve({10, Side::buy, 300, 10000});
        average.apply_fill({10, 10, Side::buy, 1000, 100, 1000, 0});
        average.apply_fill({11, 10, Side::buy, 1000, 200, 2001, 0});
        average.release(10);
        check(average.position() == Position{3001, 0}, "cost basis accumulates every purchase");
        average.reserve({11, Side::sell, 300, 0});
        average.apply_fill({12, 11, Side::sell, 1100, 100, 1100, 0});
        check(average.position() == Position{2000, 99}, "a third of the cost is removed, rounded against profit");
        average.apply_fill({13, 11, Side::sell, 950, 200, 1900, 0});
        check(average.position() == Position{0, -1}, "closing removes the exact remaining cost");
        check(average.balances().quote_total == 100000 - 3001 + 1100 + 1900, "cash matches realized result");
        Account inherited(0, 100000000, 6500000000000); // 1 BTC with a 65000 USDT cost
        inherited.reserve({1, Side::sell, 100000000, 0});
        inherited.apply_fill({1, 1, Side::sell, 6600000, 100000000, 6600000000000, 0});
        check(inherited.position() == Position{0, 100000000000}, "initial inventory uses its declared cost");

        // Valuation: equity - initial equity == realized + unrealized after any fills.
        Account marked(100000000000, 0, 0); // 1000 USDT
        check(!average_cost_price(marked.balances(), marked.position()), "flat account has no average cost");
        marked.reserve({1, Side::buy, 300000, 30000000000});
        marked.apply_fill({1, 1, Side::buy, 6500100, 100000, 6500100000, 6500100});
        marked.apply_fill({2, 1, Side::buy, 6500200, 200000, 13000400000, 13000400});
        marked.release(1);
        check(average_cost_price(marked.balances(), marked.position()) == 6506667, "average cost includes fees, rounded up");
        marked.reserve({2, Side::sell, 100000, 0});
        marked.apply_fill({3, 2, Side::sell, 6600000, 100000, 6600000000, 6600000});
        marked.release(2);
        for (const std::int64_t mark : {6000000, 6500000, 7000000}) {
            const auto value = value_at(marked, mark);
            check(value.market_value_quote == mark * 200000 / 100, "BTC is valued at the mark");
            check(value.unrealized_pnl_quote == value.market_value_quote - marked.position().base_cost_quote,
                  "unrealized PnL is value minus remaining cost");
            check(value.equity_quote - 100000000000 == value.total_pnl_quote &&
                  value.total_pnl_quote == marked.position().realized_pnl_quote + value.unrealized_pnl_quote,
                  "equity change equals realized plus unrealized PnL");
        }
        check(value_at(marked, 6000000).unrealized_pnl_quote < 0, "a price drop is an unrealized loss");
        rejects([&] { value_at(marked, 0); });

        // Snapshot and restore with partially filled open buy and sell reservations.
        marked.reserve({5, Side::buy, 200000, 20000000000});
        marked.apply_fill({7, 5, Side::buy, 6500000, 50000, 3250000000, 3250000});
        marked.reserve({6, Side::sell, 100000, 0});
        const auto snap = marked.snapshot();
        check(snap.last_order_id == 6 && snap.last_fill_id == 7 && snap.open_reservations.size() == 2,
              "snapshot records counters and only open reservations");
        auto restored = Account::restore(snap);
        check(restored.balances() == marked.balances() && restored.position() == marked.position() &&
              restored.pending_buy_quantity() == 150000, "restored account matches original ledger");
        rejects([&] { restored.reserve({6, Side::buy, 1000, 1000}); });
        rejects([&] { restored.apply_fill({7, 5, Side::buy, 6500000, 1000, 65000000, 0}); });
        check(restored.apply_fill({8, 5, Side::buy, 6500000, 150000, 9750000000, 9750000}) && restored.release(5),
              "restored open buy accepts new fills and releases remaining slack");
        check(restored.release(6) && restored.balances().quote_reserved == 0 && restored.balances().base_reserved == 0,
              "releasing restored open orders clears all reserves");
        auto tampered = snap;
        ++tampered.balances.quote_reserved;
        rejects([&] { Account::restore(tampered); });

        // Multi-strategy isolated sub-ledgers: separate budgets, separate cost basis & PnL,
        // unallocated remainder, per-subledger pending buys, and snapshot/restore invariants.
        Account multi(100000000000, 0, 0); // 1000 USDT total
        multi.allocate("fast", 40000000000);  // 400 USDT
        multi.allocate("maker", 50000000000); // 500 USDT; 100 USDT stays unallocated
        rejects([&] { multi.allocate("fast", 1); });         // duplicate ID
        rejects([&] { multi.allocate("extra", 20000000000); }); // exceeds 100 USDT unallocated
        check(multi.unallocated().balances.quote_total == 10000000000 &&
              multi.balances().quote_total == 100000000000, "allocations preserve account total");

        // `fast` cannot spend `maker`'s or unallocated cash.
        rejects([&] { multi.reserve({1, Side::buy, 100000, 45000000000}, "fast"); });
        multi.reserve({1, Side::buy, 100000, 10000000000}, "fast");  // 100 USDT reserved in fast
        multi.reserve({2, Side::buy, 200000, 20000000000}, "maker"); // 200 USDT reserved in maker
        check(multi.pending_buy_quantity() == 300000 && multi.pending_buy_quantity("fast") == 100000 &&
              multi.pending_buy_quantity("maker") == 200000, "pending buys tracked per sub-ledger and overall");

        // `fast` buys 0.001 BTC @ 80000 (cost 80.08 USDT); `maker` buys 0.001 BTC @ 78000 (cost 78.00 USDT, 0 fee).
        multi.apply_fill({1, 1, Side::buy, 8000000, 100000, 8000000000, 8000000});
        multi.release(1);
        multi.apply_fill({2, 2, Side::buy, 7800000, 100000, 7800000000, 0});
        // `maker` still has 0.001 BTC remaining open on order #2!
        // Now `maker` sells its 0.001 BTC @ 79000 (proceeds 79.00 USDT): realizes +1.00 USDT against 78.00 (NOT 79.04!).
        multi.reserve({3, Side::sell, 100000, 0}, "maker");
        multi.apply_fill({3, 3, Side::sell, 7900000, 100000, 7900000000, 0});
        multi.release(3);
        check(multi.subledger("maker").position == Position{0, 100000000} &&
              multi.subledger("fast").position == Position{8008000000, 0} &&
              multi.position() == Position{8008000000, 100000000},
              "each sub-ledger keeps an isolated cost basis and realized PnL; account sums them");

        const auto multi_snap = multi.snapshot();
        const auto multi_restored = Account::restore(multi_snap);
        check(multi_restored.balances() == multi.balances() && multi_restored.position() == multi.position() &&
              multi_restored.subledger("fast") == multi.subledger("fast") &&
              multi_restored.subledger("maker") == multi.subledger("maker") &&
              multi_restored.unallocated() == multi.unallocated(),
              "restored multi-subledger account matches every sub-ledger and unallocated reserve");
        auto bad_sub = multi_snap;
        ++bad_sub.sub_ledgers[0].balances.quote_reserved;
        rejects([&] { Account::restore(bad_sub); });

        // Multi-asset spot wallet & cross-currency triangular cost-basis conservation:
        // BTCUSDT (id=0), ETHUSDT (id=1), ETHBTC (id=2), home = USDT.
        InstrumentSpec btcusdt = btcusdt_legacy_spec();
        InstrumentSpec ethusdt{"BINANCE_SPOT", "ETHUSDT", "ETH", "USDT", 2, 8, 8, 1, 10000};
        InstrumentSpec ethbtc{"BINANCE_SPOT", "ETHBTC", "ETH", "BTC", 5, 8, 8, 1, 100000};
        const std::vector<InstrumentSpec> tri_specs{btcusdt, ethusdt, ethbtc};
        Account wallet(tri_specs, "USDT", {{"USDT", {100000000000, 0}}}); // 1000 USDT

        // Leg 1 (BUY BTCUSDT): buy 0.01 BTC @ 80000.00 -> 800.00 USDT + 0.80 USDT fee = 800.80 USDT cost.
        wallet.reserve({1, Side::buy, 1000000, 81000000000, OrderType::market, 0, false, 0});
        wallet.apply_fill({1, 1, Side::buy, 8000000, 1000000, 80000000000, 80000000, Liquidity::taker, 0});
        wallet.release(1);
        check(wallet.asset("USDT").total == 19920000000 && wallet.asset("BTC").total == 1000000 &&
              wallet.asset("BTC").cost_basis_home == 80080000000 && wallet.position().realized_pnl_quote == 0,
              "Leg 1 credits BTC with USDT cost basis");

        // Leg 2 (BUY ETHBTC): spend all 0.01 BTC to buy 0.35 ETH @ 0.02850 BTC (0.009975 BTC + 0.000025 BTC fee = 0.01 BTC).
        wallet.reserve({2, Side::buy, 35000000, 1000000, OrderType::market, 0, false, 2});
        wallet.apply_fill({2, 2, Side::buy, 2850, 35000000, 997500, 2500, Liquidity::taker, 2});
        wallet.release(2);
        check(wallet.asset("BTC").total == 0 && wallet.asset("BTC").cost_basis_home == 0 &&
              wallet.asset("ETH").total == 35000000 && wallet.asset("ETH").cost_basis_home == 80080000000 &&
              wallet.position().realized_pnl_quote == 0,
              "Leg 2 transfers exact USDT cost basis from BTC to ETH with zero artificial PnL");

        // Mid-cycle mark-to-market valuation at ETHUSDT bid 2300.00 (0.35 ETH = 805.00 USDT -> +4.20 USDT unrealized).
        const auto mid_val = value_portfolio(wallet, {8000000, 230000, 2850});
        check(mid_val && mid_val->market_value_quote == 80500000000 &&
              mid_val->unrealized_pnl_quote == 420000000 && mid_val->equity_quote == 100420000000,
              "multi-asset valuation marks held ETH in USDT accurately");

        // Leg 3 (SELL ETHUSDT): sell 0.35 ETH @ 2300.00 -> 805.00 USDT - 0.805 USDT fee = 804.195 USDT proceeds.
        wallet.reserve({3, Side::sell, 35000000, 0, OrderType::market, 0, false, 1});
        wallet.apply_fill({3, 3, Side::sell, 230000, 35000000, 80500000000, 80500000, Liquidity::taker, 1});
        wallet.release(3);
        check(wallet.flat_in_home() && wallet.asset("USDT").total == 100339500000 &&
              wallet.position().base_cost_quote == 0 && wallet.position().realized_pnl_quote == 339500000,
              "Leg 3 closes the cross-currency triangle with exact realized USDT profit (+3.395 USDT)");
        check(wallet.balances().quote_total + wallet.position().base_cost_quote -
              wallet.position().realized_pnl_quote == 100000000000,
              "multi-asset cross-currency cycle conserves initial equity to the single atom");

        const auto w_snap = wallet.snapshot();
        const auto w_restored = Account::restore(w_snap, tri_specs);
        check(w_restored.assets() == wallet.assets() && w_restored.position() == wallet.position(),
              "multi-asset wallet snapshot and restore round-trips cleanly");

        std::fputs("Accounting and checked amount checks passed\n", stdout);
        return 0;
    } catch (const std::exception& error) {
        std::fputs(std::format("Accounting check failed: {}\n", error.what()).c_str(), stderr);
        return 1;
    }
}
