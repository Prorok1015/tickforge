#include "commands.hpp"
#include "paper_journal.hpp"
#include "paper_reporter.hpp"
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <tickforge/engine/session.hpp>
#include <tickforge/research/search.hpp>
#include <tickforge/console/console.hpp>
#include <toml.hpp>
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
struct Search {
    std::vector<research::Parameter> parameters;
    std::int64_t min_round_trips = 1;
    research::Selection selection = research::Selection::plateau;
    std::size_t show = 10;
};

[[noreturn]] void fail(std::string_view key, std::string_view message)
{
    throw std::runtime_error(std::format("search {}: {}", key, message));
}

Search load_search(const std::string& path)
{
    toml::table root;
    try {
        root = toml::parse_file(path);
    } catch (const toml::parse_error& error) {
        throw std::runtime_error(std::format("search '{}' line {}: {}", path, error.source().begin.line, error.description()));
    }
    for (const auto& [key, node] : root) {
        static_cast<void>(node);
        if (key.str() != "version" && key.str() != "search" && key.str() != "parameter") fail(key.str(), "unknown key");
    }
    if (root["version"].value<std::int64_t>() != 1) fail("version", "must be 1");
    Search search;
    if (const auto* table = root["search"].as_table()) {
        for (const auto& [key, node] : *table) {
            static_cast<void>(node);
            if (key.str() != "min_round_trips" && key.str() != "selection" && key.str() != "show")
                fail("search." + std::string(key.str()), "unknown key");
        }
        if (const auto* node = table->get("min_round_trips")) {
            const auto value = node->value<std::int64_t>();
            if (!value || *value < 0) fail("search.min_round_trips", "must be a nonnegative integer");
            search.min_round_trips = *value;
        }
        if (const auto* node = table->get("selection")) {
            const auto value = node->value<std::string>();
            if (value == "best") search.selection = research::Selection::best;
            else if (value != "plateau") fail("search.selection", "must be \"plateau\" or \"best\"");
        }
        if (const auto* node = table->get("show")) {
            const auto value = node->value<std::int64_t>();
            if (!value || *value < 1 || *value > 1000) fail("search.show", "must be an integer in 1..1000");
            search.show = static_cast<std::size_t>(*value);
        }
    }
    const auto* parameters = root["parameter"].as_array();
    if (!parameters || parameters->empty()) fail("parameter", "at least one [[parameter]] is required");
    for (const auto& node : *parameters) {
        const auto* table = node.as_table();
        const auto index = std::format("parameter[{}]", search.parameters.size());
        if (!table) fail(index, "must be a table");
        for (const auto& [key, item] : *table) {
            static_cast<void>(item);
            if (key.str() != "key" && key.str() != "values") fail(index + "." + std::string(key.str()), "unknown key");
        }
        const auto key = (*table)["key"].value<std::string>();
        const auto* values = (*table)["values"].as_array();
        if (!key || key->empty()) fail(index + ".key", "is required");
        if (!values || values->empty()) fail(index + ".values", "needs at least one value");
        research::Parameter parameter{*key, {}};
        for (const auto& value : *values) {
            if (const auto text = value.value<std::string>()) parameter.values.push_back(*text);
            else if (const auto number = value.as_integer()) parameter.values.push_back(std::to_string(number->get()));
            else fail(index + ".values", "write values as strings, for example \"0.10%\"");
        }
        for (const auto& other : search.parameters)
            if (other.key == parameter.key) fail(index + ".key", "is searched twice");
        search.parameters.push_back(std::move(parameter));
    }
    return search;
}

class Metrics final : public engine::SessionObserver {
public:
    explicit Metrics(const std::vector<InstrumentSpec>& specs) : specs_(specs) {}
    void attach(const engine::Session& session) { session_ = &session; }
    research::RunMetrics result;
    void on_market(const MarketEvent&, bool available, std::optional<Level> bid, std::optional<Level>) override
    {
        if (!available || !bid) return;
        std::optional<std::int64_t> eq;
        if (session_->account().multi_asset()) {
            std::vector<std::optional<std::int64_t>> bids(specs_.size());
            for (std::size_t i = 0; i < specs_.size(); ++i) {
                const auto id = static_cast<InstrumentId>(i);
                if (session_->available(id))
                    if (const auto b = session_->book(id).best_bid()) bids[i] = b->price_atoms;
            }
            if (const auto val = accounting::value_portfolio(session_->account(), bids)) eq = val->equity_quote;
        } else {
            eq = accounting::value_at(session_->account(), bid->price_atoms, specs_.front()).equity_quote;
        }
        if (!eq) return;
        peak_ = std::max(peak_.value_or(*eq), *eq);
        result.max_drawdown_quote_atoms = std::max(result.max_drawdown_quote_atoms, *peak_ - *eq);
    }
    void on_report(const execution::OrderReport& report, const EventTime&, std::string_view, bool) override
    {
        for (const auto& fill : report.result.fills)
            result.fees_quote_atoms = amount_add(result.fees_quote_atoms, session_->fee_in_home_atoms(fill));
        if (!report.final || report.filled_quantity_atoms <= 0) return;
        if (session_->account().multi_asset()) {
            const auto& ispec = specs_.at(report.order.instrument);
            if (report.order.side == Side::sell && ispec.quote_asset == session_->account().home_asset())
                ++result.round_trips;
        } else if (report.order.side == Side::sell) {
            ++result.round_trips;
        }
    }
private:
    const std::vector<InstrumentSpec>& specs_;
    const engine::Session* session_ = nullptr;
    std::optional<std::int64_t> peak_;
};

research::RunMetrics run(const std::string& config, const std::vector<std::string>& overrides,
                         const research::Session& events, const std::vector<InstrumentSpec>& specs)
{
    const auto scenario = load_paper_scenario(config, overrides, specs);
    Metrics metrics(specs);
    auto session_ptr = make_session(scenario, metrics);
    auto& session = *session_ptr;
    metrics.attach(session);
    for (const auto& event : events) session.on_event(event);
    session.finish();
    auto result = metrics.result;
    const auto& account = session.account();
    result.pnl_quote_atoms = account.position().realized_pnl_quote;
    if (const auto val = session.valuation())
        result.pnl_quote_atoms = val->total_pnl_quote;
    return result;
}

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
    const auto search = load_search(options.search);
    std::vector<std::string> all_sessions = options.train;
    all_sessions.insert(all_sessions.end(), options.test.begin(), options.test.end());
    const auto specs = read_common_session_instruments(all_sessions);
    auto candidates = research::grid(search.parameters);
    for (auto& candidate : candidates) candidate.overrides.insert(candidate.overrides.begin(), options.overrides.begin(),
                                                                  options.overrides.end());
    InstrumentSpec home_spec = specs.front();
    for (const auto& candidate : candidates) {
        const auto loaded_scen = load_paper_scenario(options.config, candidate.overrides, specs);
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
        return run(options.config, overrides, events, specs);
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
    text += "# Comments of the base file are not kept.\n\n" + effective_config_text(options.config, best.overrides, specs);
    auto* config = create(options.report_prefix + "-best.toml");
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> config_guard(config, std::fclose);
    write(config, text);
    if (std::fclose(config_guard.release()) != 0) throw std::runtime_error("report close failed");
    write_console(std::format("Config    | {}-best.toml\n", options.report_prefix));
}
} // namespace tickforge::app
