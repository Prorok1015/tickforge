#include <tickforge/research/experiment.hpp>
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <tickforge/engine/observer_fanout.hpp>
#include <tickforge/scenario/paper_scenario.hpp>
#include <toml.hpp>
#include <tickforge/core/replay.hpp>
#include <algorithm>
#include <format>
#include <fstream>
#include <memory>
#include <optional>

namespace tickforge::research {
namespace {
[[noreturn]] void fail_search(std::string_view key, std::string_view message)
{
    throw std::runtime_error(std::format("search {}: {}", key, message));
}

[[noreturn]] void fail_assumptions(std::string_view key, std::string_view message)
{
    throw std::runtime_error(std::format("assumptions {}: {}", key, message));
}

void collect_overrides(const toml::table& table, const std::string& prefix, const std::string& label,
                       std::vector<std::string>& out)
{
    for (const auto& [key, node] : table) {
        const std::string name(key.str());
        if (prefix.empty() && name == "name") continue;
        const std::string dotted = prefix + name;
        const std::string where = label + "." + dotted;
        if (const auto* sub = node.as_table()) {
            if (sub->empty()) fail_assumptions(where, "table must not be empty");
            collect_overrides(*sub, dotted + ".", label, out);
            continue;
        }
        if (prefix.empty())
            fail_assumptions(where, "unknown key; write overrides inside tables, for example execution.fee = \"0.1%\"");
        if (const auto* text = node.as_string()) out.push_back(dotted + "=" + text->get());
        else if (const auto* integer = node.as_integer()) out.push_back(dotted + "=" + std::to_string(integer->get()));
        else if (const auto* flag = node.as_boolean()) out.push_back(dotted + "=" + (flag->get() ? "true" : "false"));
        else if (node.is_floating_point())
            fail_assumptions(where, "write values as strings, for example \"0.10%\": TOML floats are inexact");
        else
            fail_assumptions(where, "only single values inside tables can be overridden");
    }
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

} // namespace

SearchDefinition load_search(const std::string& path)
{
    toml::table root;
    try {
        root = toml::parse_file(path);
    } catch (const toml::parse_error& error) {
        throw std::runtime_error(std::format("search '{}' line {}: {}", path, error.source().begin.line, error.description()));
    }
    for (const auto& [key, node] : root) {
        static_cast<void>(node);
        if (key.str() != "version" && key.str() != "search" && key.str() != "parameter") fail_search(key.str(), "unknown key");
    }
    if (root["version"].value<std::int64_t>() != 1) fail_search("version", "must be 1");
    SearchDefinition search;
    if (const auto* table = root["search"].as_table()) {
        for (const auto& [key, node] : *table) {
            static_cast<void>(node);
            if (key.str() != "min_round_trips" && key.str() != "selection" && key.str() != "show")
                fail_search("search." + std::string(key.str()), "unknown key");
        }
        if (const auto* node = table->get("min_round_trips")) {
            const auto value = node->value<std::int64_t>();
            if (!value || *value < 0) fail_search("search.min_round_trips", "must be a nonnegative integer");
            search.min_round_trips = *value;
        }
        if (const auto* node = table->get("selection")) {
            const auto value = node->value<std::string>();
            if (value == "best") search.selection = research::Selection::best;
            else if (value != "plateau") fail_search("search.selection", "must be \"plateau\" or \"best\"");
        }
        if (const auto* node = table->get("show")) {
            const auto value = node->value<std::int64_t>();
            if (!value || *value < 1 || *value > 1000) fail_search("search.show", "must be an integer in 1..1000");
            search.show = static_cast<std::size_t>(*value);
        }
    }
    const auto* parameters = root["parameter"].as_array();
    if (!parameters || parameters->empty()) fail_search("parameter", "at least one [[parameter]] is required");
    for (const auto& node : *parameters) {
        const auto* table = node.as_table();
        const auto index = std::format("parameter[{}]", search.parameters.size());
        if (!table) fail_search(index, "must be a table");
        for (const auto& [key, item] : *table) {
            static_cast<void>(item);
            if (key.str() != "key" && key.str() != "values") fail_search(index + "." + std::string(key.str()), "unknown key");
        }
        const auto key = (*table)["key"].value<std::string>();
        const auto* values = (*table)["values"].as_array();
        if (!key || key->empty()) fail_search(index + ".key", "is required");
        if (!values || values->empty()) fail_search(index + ".values", "needs at least one value");
        research::Parameter parameter{*key, {}};
        for (const auto& value : *values) {
            if (const auto text = value.value<std::string>()) parameter.values.push_back(*text);
            else if (const auto number = value.as_integer()) parameter.values.push_back(std::to_string(number->get()));
            else fail_search(index + ".values", "write values as strings, for example \"0.10%\"");
        }
        for (const auto& other : search.parameters)
            if (other.key == parameter.key) fail_search(index + ".key", "is searched twice");
        search.parameters.push_back(std::move(parameter));
    }
    return search;
}

ComparisonDefinition load_assumptions(const std::string& path)
{
    toml::table root;
    try {
        root = toml::parse_file(path);
    } catch (const toml::parse_error& error) {
        throw std::runtime_error(
            std::format("assumptions '{}' line {}: {}", path, error.source().begin.line, error.description()));
    }
    for (const auto& [key, node] : root) {
        static_cast<void>(node);
        if (key.str() != "version" && key.str() != "compare" && key.str() != "scenario")
            fail_assumptions(key.str(), "unknown key");
    }
    if (root["version"].value<std::int64_t>() != 1) fail_assumptions("version", "must be 1");

    std::optional<std::string> baseline_name;
    if (const auto* compare_node = root.get("compare")) {
        const auto* table = compare_node->as_table();
        if (!table) fail_assumptions("compare", "must be a [compare] table");
        for (const auto& [key, node] : *table) {
            static_cast<void>(node);
            if (key.str() != "baseline") fail_assumptions("compare." + std::string(key.str()), "unknown key");
        }
        if (const auto* node = table->get("baseline")) {
            const auto value = node->value<std::string>();
            if (!value || value->empty()) fail_assumptions("compare.baseline", "must be a non-empty scenario name");
            baseline_name = *value;
        }
    }

    const auto* array = root["scenario"].as_array();
    if (!array || !root["scenario"].is_array_of_tables() || array->empty())
        fail_assumptions("scenario", "at least one [[scenario]] table is required");

    ComparisonDefinition result;
    for (const auto& node : *array) {
        const auto index = std::format("scenario[{}]", result.scenarios.size());
        const auto* table = node.as_table();
        if (!table) fail_assumptions(index, "must be a table");
        const auto name = (*table)["name"].value<std::string>();
        if (!name || name->empty()) fail_assumptions(index + ".name", "is required and must be a non-empty string");
        for (const char c : *name)
            if (c == '\r' || c == '\n') fail_assumptions(index + ".name", "must be a single line");
        for (const auto& existing : result.scenarios)
            if (existing.name == *name) fail_assumptions(index + ".name", std::format("scenario '{}' is defined twice", *name));

        ComparisonScenario spec{*name, {}};
        collect_overrides(*table, "", index, spec.overrides);
        result.scenarios.push_back(std::move(spec));
    }

    if (baseline_name) {
        const auto found = std::find_if(result.scenarios.begin(), result.scenarios.end(),
            [&](const ComparisonScenario& s) { return s.name == *baseline_name; });
        if (found == result.scenarios.end())
            fail_assumptions("compare.baseline", std::format("unknown scenario '{}'", *baseline_name));
        result.baseline = static_cast<std::size_t>(found - result.scenarios.begin());
    }
    return result;
}

struct StrategyRun::State {
    std::vector<InstrumentSpec> specs;
    scenario::PaperScenario scenario;
    Metrics metrics;
    std::optional<engine::ObserverFanout> both;
    std::unique_ptr<engine::Session> session;
    State(const std::string& config, const std::vector<std::string>& overrides, std::vector<InstrumentSpec> instruments)
        : specs(std::move(instruments)), scenario(scenario::load_paper_scenario(config, overrides, specs)), metrics(specs)
    {
    }
};

StrategyRun::StrategyRun(const std::string& config, const std::vector<std::string>& overrides,
                         const std::vector<InstrumentSpec>& specs, const Watch& watch)
    : state_(std::make_unique<State>(config, overrides, specs))
{
    auto& s = *state_;
    if (!s.scenario.has_strategy()) throw std::runtime_error("Research requires [strategy] or [[strategies]].");
    engine::SessionObserver* observer = &s.metrics;
    if (watch.observer) observer = &s.both.emplace(std::initializer_list<engine::SessionObserver*>{&s.metrics, watch.observer});
    s.session = scenario::make_session(s.scenario, *observer);
    s.metrics.attach(*s.session);
    if (watch.started) watch.started(*s.session);
}

StrategyRun::~StrategyRun() = default;
StrategyRun::StrategyRun(StrategyRun&&) noexcept = default;
StrategyRun& StrategyRun::operator=(StrategyRun&&) noexcept = default;

void StrategyRun::on_event(const MarketEvent& event) { state_->session->on_event(event); }
engine::Session& StrategyRun::session() { return *state_->session; }
const engine::Session& StrategyRun::session() const { return *state_->session; }

RunMetrics StrategyRun::finish()
{
    auto& session = *state_->session;
    session.finish();
    auto result = state_->metrics.result;
    result.pnl_quote_atoms = session.account().position().realized_pnl_quote;
    if (const auto value = session.valuation()) result.pnl_quote_atoms = value->total_pnl_quote;
    return result;
}

RunMetrics run_strategy(const std::string& config, const std::vector<std::string>& overrides,
                        const Session& events, const std::vector<InstrumentSpec>& specs)
{
    return run_strategy(config, overrides, events, specs, Watch{});
}

RunMetrics run_strategy(const std::string& config, const std::vector<std::string>& overrides,
                        const Session& events, const std::vector<InstrumentSpec>& specs, const Watch& watch)
{
    StrategyRun run(config, overrides, specs, watch);
    for (const auto& event : events) run.on_event(event);
    return run.finish();
}

std::vector<RunMetrics> run_streamed(const std::string& recording, const std::string& config,
                                     const std::vector<std::vector<std::string>>& overrides,
                                     const std::vector<InstrumentSpec>& specs, const std::vector<Watch>& watches,
                                     const StreamProgress& progress, std::int64_t* skipped_controls)
{
    std::vector<StrategyRun> runs;
    runs.reserve(overrides.size());
    for (std::size_t i = 0; i < overrides.size(); ++i)
        runs.emplace_back(config, overrides[i], specs, i < watches.size() ? watches[i] : Watch{});
    RecordingFile file(recording);
    if (!file) throw std::runtime_error(std::format("cannot open session '{}'", recording));
    auto& input = file.stream();
    // Events go to the runs in batches: each run takes a whole batch while its books and
    // account are warm in the cache, rather than every run touching every event in turn.
    // Memory holds one batch, not the recording.
    constexpr std::size_t batch_size = 16384;
    std::vector<MarketEvent> batch;
    batch.reserve(batch_size);
    const auto flush = [&] {
        for (auto& run : runs)
            for (const auto& event : batch) run.on_event(event);
        batch.clear();
        if (progress)
            if (const auto read = input.tellg(); read >= 0) progress(static_cast<std::uint64_t>(read));
    };
    // A search or comparison replays the market for other settings; one run's manual
    // commands (cancel order #5, say) belong to that run, not to the market.
    replay(input, [&](const MarketEvent& event) {
        batch.push_back(event);
        if (batch.size() == batch_size) flush();
    }, {}, [&](const ControlEvent&) { if (skipped_controls) ++*skipped_controls; });
    flush();
    if (progress) {
        input.clear(); // past the end: the whole recording was read
        if (const auto read = input.tellg(); read >= 0) progress(static_cast<std::uint64_t>(read));
    }
    std::vector<RunMetrics> results;
    results.reserve(runs.size());
    for (auto& run : runs) results.push_back(run.finish());
    return results;
}

} // namespace tickforge::research
