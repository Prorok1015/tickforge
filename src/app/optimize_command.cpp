#include "commands.hpp"
#include "paper_journal.hpp"
#include "paper_reporter.hpp"
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <tickforge/engine/session.hpp>
#include <tickforge/research/experiment.hpp>
#include <tickforge/console/console.hpp>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <stdexcept>
#include <thread>

namespace tickforge::app {
namespace {
std::FILE* create(const std::string& path)
{
    if (std::filesystem::exists(path)) throw std::runtime_error(std::format("report '{}' already exists", path));
    auto* file = std::fopen(path.c_str(), "wx");
    if (!file) throw std::runtime_error(std::format("cannot create new report '{}': {}", path, std::strerror(errno)));
    return file;
}

void write(std::FILE* file, std::string_view text)
{
    if (std::fwrite(text.data(), 1, text.size(), file) != text.size()) throw std::runtime_error("report write failed");
}

std::string joined(const std::vector<std::string>& overrides, std::string_view separator)
{
    std::string text;
    for (const auto& item : overrides) text += (text.empty() ? "" : std::string(separator)) + item;
    return text;
}
} // namespace

void optimize_session(const OptimizeOptions& options)
{
    for (const auto* suffix : {"-candidates.csv", "-best.toml"})
        if (!options.report_prefix.empty() && std::filesystem::exists(options.report_prefix + suffix))
            throw std::runtime_error(std::format("report '{}{}' already exists", options.report_prefix, suffix));
    if (options.train.empty()) throw std::runtime_error("optimize needs at least one --train session");
    const auto search = research::load_search(options.search);
    std::vector<std::string> all_sessions = options.train;
    all_sessions.insert(all_sessions.end(), options.test.begin(), options.test.end());
    const auto specs = tickforge::scenario::read_common_session_instruments(all_sessions);
    auto candidates = research::grid(search.parameters);
    for (auto& candidate : candidates) candidate.overrides.insert(candidate.overrides.begin(), options.overrides.begin(),
                                                                  options.overrides.end());
    InstrumentSpec home_spec = specs.front();
    for (const auto& candidate : candidates) {
        const auto loaded_scen = tickforge::scenario::load_paper_scenario(options.config, candidate.overrides, specs);
        if (!loaded_scen.has_strategy())
            throw std::runtime_error("optimize requires [strategy] or [[strategies]]");
        home_spec = loaded_scen.home_spec();
    }
    const auto threads = options.threads != 0 ? options.threads : std::max(1U, std::thread::hardware_concurrency());
    write_console(std::format(
        "tickforge | Offline parameter search (virtual funds, recorded sessions only)\n"
        "Config    | {}\nSearch    | {} | {} candidates | selection {} | at least {} round trips on train\n"
        "Threads   | {}\n",
        options.config, options.search, candidates.size(),
        search.selection == research::Selection::plateau ? "plateau (with grid neighbours)" : "best",
        search.min_round_trips, threads));
    const auto load = [](const std::vector<std::string>& paths, std::string_view role) {
        std::vector<std::unique_ptr<research::Session>> sessions;
        for (const auto& path : paths) {
            sessions.push_back(std::make_unique<research::Session>(research::load_session(path)));
            write_console(std::format("{:<9} | {} | {} events\n", role, path, sessions.back()->size()));
        }
        return sessions;
    };
    const auto train = load(options.train, "Train");
    const auto test = load(options.test, "Test");
    const auto pointers = [](const std::vector<std::unique_ptr<research::Session>>& sessions) {
        std::vector<const research::Session*> out;
        for (const auto& session : sessions) out.push_back(session.get());
        return out;
    };
    const research::Evaluate evaluate = [&](const std::vector<std::string>& overrides, const research::Session& events) {
        return research::run_strategy(options.config, overrides, events, specs);
    };
    const auto trained = research::evaluate(candidates, pointers(train), evaluate, threads);
    const auto ranked = research::rank(candidates, trained, search.min_round_trips, search.selection);
    std::vector<research::Candidate> shown;
    for (std::size_t i = 0; i < std::min(search.show, ranked.size()); ++i) shown.push_back(candidates[ranked[i].candidate]);
    std::vector<research::Totals> tested;
    if (!test.empty()) tested = research::evaluate(shown, pointers(test), evaluate, threads);

    const std::size_t trim = home_spec.quote_decimals > 4 ? static_cast<std::size_t>(home_spec.quote_decimals - 4) : 0;
    const auto money = [&](std::int64_t atoms) {
        const auto text = money_text(atoms, home_spec);
        return text.substr(0, text.size() - trim);
    };
    const auto signed_money = [&](std::int64_t atoms) {
        const auto text = signed_money_text(atoms, home_spec);
        return text.substr(0, text.size() - trim);
    };
    write_console(std::format("\n{:>4}  {:>9}  {:>10} {:>5} {:>8}  {:>10} {:>5} {:>8}  {}\n", "rank", "score",
        "train PnL", "trips", "max DD", "test PnL", "trips", "max DD", "parameters"));
    for (std::size_t i = 0; i < shown.size(); ++i) {
        const auto& row = ranked[i];
        const auto& t = trained[row.candidate];
        const auto test_text = tested.empty() ? std::format("{:>10} {:>5} {:>8}", "-", "-", "-")
            : std::format("{:>10} {:>5} {:>8}", signed_money(tested[i].pnl_quote_atoms), tested[i].round_trips,
                          money(tested[i].max_drawdown_quote_atoms));
        const auto& overrides = candidates[row.candidate].overrides;
        const std::vector<std::string> searched(overrides.begin() + static_cast<std::ptrdiff_t>(options.overrides.size()),
                                                overrides.end());
        write_console(std::format("{:>4}  {:>9}  {:>10} {:>5} {:>8}  {}  {}{}\n", i + 1, signed_money(row.score),
            signed_money(t.pnl_quote_atoms), t.round_trips, money(t.max_drawdown_quote_atoms), test_text,
            joined(searched, " "), row.eligible ? "" : "  (too few round trips)"));
    }
    write_console("score: train PnL, averaged with grid neighbours in plateau mode; max DD: deepest equity fall in one run\n");
    const bool chosen = !ranked.empty() && ranked.front().eligible;
    if (!chosen)
        write_console(std::format("\nChoice    | none: no candidate reached {} round trips on the training sessions\n",
                                  search.min_round_trips));
    else
        write_console(std::format("\nChoice    | rank 1, chosen on training results only{}\n",
            tested.empty() ? "; no test sessions were given, so it is unchecked" : "; test results above are its honest estimate"));

    if (options.report_prefix.empty()) return;
    auto* table = create(options.report_prefix + "-candidates.csv");
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> guard(table, std::fclose);
    std::string header = "rank,candidate,eligible,score_quote_atoms";
    for (const auto& parameter : search.parameters) header += "," + parameter.key;
    header += ",train_pnl_quote_atoms,train_round_trips,train_max_drawdown_quote_atoms,train_fees_quote_atoms,"
              "test_pnl_quote_atoms,test_round_trips,test_max_drawdown_quote_atoms,test_fees_quote_atoms\n";
    write(table, header);
    for (std::size_t i = 0; i < ranked.size(); ++i) {
        const auto& row = ranked[i];
        const auto& candidate = candidates[row.candidate];
        const auto& t = trained[row.candidate];
        std::string line = std::format("{},{},{},{}", i + 1, row.candidate, row.eligible ? 1 : 0, row.score);
        for (std::size_t p = 0; p < search.parameters.size(); ++p)
            line += "," + search.parameters[p].values[candidate.position[p]];
        line += std::format(",{},{},{},{}", t.pnl_quote_atoms, t.round_trips, t.max_drawdown_quote_atoms, t.fees_quote_atoms);
        line += i < tested.size() ? std::format(",{},{},{},{}\n", tested[i].pnl_quote_atoms, tested[i].round_trips,
                                               tested[i].max_drawdown_quote_atoms, tested[i].fees_quote_atoms)
                                  : std::string(",,,,\n");
        write(table, line);
    }
    if (std::fclose(guard.release()) != 0) throw std::runtime_error("report close failed");
    write_console(std::format("Report    | {}-candidates.csv\n", options.report_prefix));
    if (!chosen) return;
    const auto& best = candidates[ranked.front().candidate];
    const auto& t = trained[ranked.front().candidate];
    std::string text = std::format(
        "# Chosen by `tickforge optimize` from {} with {}.\n"
        "# Values: {}\n"
        "# Train: {} session(s), PnL {} {}, {} round trips, max drawdown {} {}.\n",
        options.config, options.search, joined(best.overrides, ", "), train.size(),
        signed_money_text(t.pnl_quote_atoms, home_spec), home_spec.quote_asset,
        t.round_trips, money_text(t.max_drawdown_quote_atoms, home_spec), home_spec.quote_asset);
    text += tested.empty() ? "# Test: none given; this choice is unchecked.\n"
        : std::format("# Test: {} session(s) it never saw, PnL {} {}, {} round trips, max drawdown {} {}.\n",
              test.size(), signed_money_text(tested.front().pnl_quote_atoms, home_spec), home_spec.quote_asset,
              tested.front().round_trips, money_text(tested.front().max_drawdown_quote_atoms, home_spec), home_spec.quote_asset);
    text += "# Comments of the base file are not kept.\n\n" + tickforge::scenario::effective_config_text(options.config, best.overrides, specs);
    auto* config = create(options.report_prefix + "-best.toml");
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> config_guard(config, std::fclose);
    write(config, text);
    if (std::fclose(config_guard.release()) != 0) throw std::runtime_error("report close failed");
    write_console(std::format("Config    | {}-best.toml\n", options.report_prefix));
}
} // namespace tickforge::app
