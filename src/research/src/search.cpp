#include <tickforge/research/search.hpp>
#include <tickforge/core/amounts.hpp>
#include <tickforge/core/replay.hpp>
#include <algorithm>
#include <atomic>
#include <exception>
#include <format>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace tickforge::research {

std::vector<Candidate> grid(const std::vector<Parameter>& parameters)
{
    std::size_t count = 1;
    for (const auto& parameter : parameters) {
        if (parameter.values.empty()) throw std::invalid_argument(std::format("parameter '{}' has no values", parameter.key));
        if (count > 100000 / parameter.values.size()) throw std::invalid_argument("search grid exceeds 100000 candidates");
        count *= parameter.values.size();
    }
    std::vector<Candidate> candidates;
    std::vector<std::size_t> position(parameters.size(), 0);
    for (std::size_t n = 0; n < count; ++n) {
        Candidate candidate{position, {}};
        for (std::size_t i = 0; i < parameters.size(); ++i)
            candidate.overrides.push_back(parameters[i].key + "=" + parameters[i].values[position[i]]);
        candidates.push_back(std::move(candidate));
        // Odometer increment: the last parameter turns fastest.
        for (std::size_t i = parameters.size(); i-- > 0;) {
            if (++position[i] < parameters[i].values.size()) break;
            position[i] = 0;
        }
    }
    return candidates;
}

bool neighbours(const Candidate& left, const Candidate& right)
{
    std::size_t differing = 0;
    for (std::size_t i = 0; i < left.position.size(); ++i) {
        const auto a = left.position[i], b = right.position[i];
        if (a == b) continue;
        if (a + 1 != b && b + 1 != a) return false;
        ++differing;
    }
    return differing == 1;
}

void Totals::add(const RunMetrics& run)
{
    pnl_quote_atoms = signed_add(pnl_quote_atoms, run.pnl_quote_atoms);
    round_trips = amount_add(round_trips, run.round_trips);
    max_drawdown_quote_atoms = std::max(max_drawdown_quote_atoms, run.max_drawdown_quote_atoms);
    fees_quote_atoms = amount_add(fees_quote_atoms, run.fees_quote_atoms);
}

void run_parallel(std::size_t jobs, unsigned threads, const std::function<void(std::size_t)>& task)
{
#ifdef __EMSCRIPTEN__
    static_cast<void>(threads);
    for (std::size_t i = 0; i < jobs; ++i) task(i);
#else
    if (jobs == 0) return;
    std::atomic<std::size_t> next{0};
    std::exception_ptr failure;
    std::mutex failure_lock;
    const auto work = [&] {
        for (auto job = next++; job < jobs; job = next++) {
            try {
                task(job);
            } catch (...) {
                const std::lock_guard lock(failure_lock);
                if (!failure) failure = std::current_exception();
                next = jobs; // stop handing out work
            }
        }
    };
    std::vector<std::thread> workers;
    const auto count = std::max(1U, std::min<unsigned>(threads, static_cast<unsigned>(std::min<std::size_t>(jobs, 256))));
    for (unsigned i = 1; i < count; ++i) workers.emplace_back(work);
    work();
    for (auto& worker : workers) worker.join();
    if (failure) std::rethrow_exception(failure);
#endif
}

std::vector<Totals> evaluate(const std::vector<Candidate>& candidates, const std::vector<const Session*>& sessions,
                             const Evaluate& run, unsigned threads)
{
    const auto matrix = evaluate_matrix<Candidate, RunMetrics>(candidates, sessions,
        [&](const Candidate& candidate, const Session& session) { return run(candidate.overrides, session); },
        threads);
    std::vector<Totals> totals(candidates.size());
    for (std::size_t i = 0; i < candidates.size(); ++i)
        for (const auto& metrics : matrix[i]) totals[i].add(metrics);
    return totals;
}

std::vector<Ranked> rank(const std::vector<Candidate>& candidates, const std::vector<Totals>& train,
                         std::int64_t min_round_trips, Selection selection)
{
    std::vector<Ranked> ranked;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        auto score = train[i].pnl_quote_atoms;
        if (selection == Selection::plateau) {
            // A value whose neighbours also work is a property of the market, not of noise.
            std::int64_t sum = score, count = 1;
            for (std::size_t j = 0; j < candidates.size(); ++j)
                if (neighbours(candidates[i], candidates[j])) { sum = signed_add(sum, train[j].pnl_quote_atoms); ++count; }
            score = sum / count;
        }
        ranked.push_back({i, train[i].round_trips >= min_round_trips, score});
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
        if (a.eligible != b.eligible) return a.eligible;
        return a.score > b.score;
    });
    return ranked;
}

Session load_session(const std::string& path)
{
    RecordingFile file(path);
    if (!file) throw std::runtime_error(std::format("cannot open session '{}'", path));
    auto& input = file.stream();
    Session events;
    // The market only: a recorded run's manual commands are not market data.
    replay(input, [&](const MarketEvent& event) { events.push_back(event); }, {}, ignore_controls);
    return events;
}
} // namespace tickforge::research
