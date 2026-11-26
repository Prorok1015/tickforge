#include <tickforge/research/search.hpp>
#include <cstdio>
#include <source_location>
#include <stdexcept>
#include <string>

using namespace tickforge;
using namespace tickforge::research;

namespace {
void check(bool ok, std::source_location where = std::source_location::current())
{
    if (!ok) throw std::runtime_error("research contract failed at line " + std::to_string(where.line()));
}

const std::vector<Parameter> axes{{"strategy.a", {"1", "2", "3"}}, {"strategy.b", {"x", "y"}}};

void grid_order()
{
    const auto candidates = grid(axes);
    check(candidates.size() == 6 && candidates[0].overrides == std::vector<std::string>{"strategy.a=1", "strategy.b=x"} &&
          candidates[1].overrides == std::vector<std::string>{"strategy.a=1", "strategy.b=y"} &&
          candidates[5].overrides == std::vector<std::string>{"strategy.a=3", "strategy.b=y"});
    // a=2,b=x neighbours a=1,b=x and a=2,b=y, but not a=1,b=y (two changes) or a=3... is one step: yes.
    check(neighbours(candidates[2], candidates[0]) && neighbours(candidates[2], candidates[3]) &&
          !neighbours(candidates[2], candidates[1]) && neighbours(candidates[2], candidates[4]) &&
          !neighbours(candidates[0], candidates[4]) && !neighbours(candidates[0], candidates[0]));
    bool refused = false;
    try { grid({{"strategy.a", {}}}); } catch (const std::invalid_argument&) { refused = true; }
    check(refused);
}

// A fake market: PnL and trades are a function of the overrides and the session size.
RunMetrics fake(const std::vector<std::string>& overrides, const Session& events)
{
    const auto a = overrides[0].back() - '0';
    const auto b = overrides[1].back() == 'x' ? 1 : 2;
    return {static_cast<std::int64_t>(events.size()) * a * b, a, static_cast<std::int64_t>(events.size()) * b, 1};
}

void threads_do_not_change_results()
{
    const auto candidates = grid(axes);
    const Session one(1), two(2);
    const std::vector<const Session*> sessions{&one, &two};
    const auto serial = evaluate(candidates, sessions, fake, 1);
    const auto parallel = evaluate(candidates, sessions, fake, 7);
    for (std::size_t i = 0; i < candidates.size(); ++i)
        check(serial[i].pnl_quote_atoms == parallel[i].pnl_quote_atoms && serial[i].round_trips == parallel[i].round_trips &&
              serial[i].max_drawdown_quote_atoms == parallel[i].max_drawdown_quote_atoms);
    // a=3,b=y: PnL 1*6 + 2*6 = 18, trades 3 + 3, worst drawdown of the two runs 4, fees 2.
    check(serial[5].pnl_quote_atoms == 18 && serial[5].round_trips == 6 && serial[5].max_drawdown_quote_atoms == 4 &&
          serial[5].fees_quote_atoms == 2);
    bool failed = false;
    try {
        evaluate(candidates, sessions, [](const std::vector<std::string>&, const Session&) -> RunMetrics {
            throw std::runtime_error("broken run"); }, 4);
    } catch (const std::runtime_error&) { failed = true; }
    check(failed);
}

void matrix_keeps_item_and_session_order()
{
    const std::vector<int> items{10, 20, 30};
    const Session s1(1), s2(2), s3(3);
    const std::vector<const Session*> sessions{&s1, &s2, &s3};
    const auto run = [](int item, const Session& session) {
        return item + static_cast<int>(session.size());
    };
    const auto serial = evaluate_matrix<int, int>(items, sessions, run, 1);
    const auto parallel = evaluate_matrix<int, int>(items, sessions, run, 5);
    check(serial == parallel);
    check(serial.size() == 3 && serial[2].size() == 3 && serial[0][0] == 11 && serial[1][2] == 23 && serial[2][1] == 32);
    check(evaluate_matrix<int, int>({}, sessions, run, 4).empty());
    check(evaluate_matrix<int, int>(items, {}, run, 4)[0].empty());
}

void ranking()
{
    const auto candidates = grid(axes);
    // Grid (a, b): 0=(1,x) 1=(1,y) 2=(2,x) 3=(2,y) 4=(3,x) 5=(3,y). A lone spike at 1
    // surrounded by losses; 5 has too few trades to be chosen but still counts as a neighbour.
    std::vector<Totals> train(6);
    const std::int64_t pnl[] = {-30, 60, -30, -30, 20, 20};
    const std::int64_t trips[] = {9, 9, 9, 9, 9, 2};
    for (std::size_t i = 0; i < 6; ++i) train[i] = {pnl[i], trips[i], 0, 0};
    const auto best = rank(candidates, train, 5, Selection::best);
    check(best[0].candidate == 1 && best[0].eligible && best[0].score == 60);
    check(!best.back().eligible && best.back().candidate == 5); // too few trades: ranked last
    // Plateau scores (own + neighbours) / count: 1 -> (60-30-30)/3 = 0, 3 -> (-30+60-30+20)/4 = 5,
    // 4 -> (20-30+20)/3 = 3. The spike falls behind values whose surroundings hold up better.
    const auto plateau = rank(candidates, train, 5, Selection::plateau);
    check(plateau[0].candidate == 3 && plateau[0].score == 5 && plateau[1].candidate == 4 && plateau[1].score == 3 &&
          plateau[2].score == 0);
}
} // namespace

int main()
{
    try {
        grid_order();
        threads_do_not_change_results();
        matrix_keeps_item_and_session_order();
        ranking();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    return 0;
}
