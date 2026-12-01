// Live paper trading in the browser: the page's Worker owns the network (WebSocket,
// fetch), the clocks, and the timers, and hands every received text here with the time
// it was received. FeedCore (the same C++ as the native `live` command) turns the texts
// into market events, and the engine session trades on them with virtual funds.
// Every call returns JSON; a failure returns {"error": "..."} and ends the run.
#include "live.hpp"
#include "progress.hpp"
#include <tickforge/adapters/binance/feed_core.hpp>
#include <tickforge/core/amounts.hpp>
#include <tickforge/core/recorder.hpp>
#include <tickforge/core/replay.hpp>
#include <tickforge/core/units.hpp>
#include <tickforge/engine/observer_fanout.hpp>
#include <tickforge/live_view/live_view.hpp>
#include <tickforge/research/experiment.hpp>
#include <tickforge/report/report.hpp>
#include <tickforge/scenario/paper_scenario.hpp>
#include <toml.hpp>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace tickforge::web {
namespace {
using adapters::binance::FeedCore;
using adapters::binance::ReceiveTime;
using adapters::binance::SnapshotRequest;

// One strategy setting in the run. A plain run has one; a comparison has one per
// scenario of its comparison file, all fed the same market events.
struct Variant {
    std::string name;                  // empty in a plain run
    std::vector<std::string> overrides;
    bool baseline = false;
    std::unique_ptr<scenario::PaperScenario> scenario; // with the overrides, for the journal and view
    std::unique_ptr<report::ReplayJournal> journal;
    std::unique_ptr<live_view::LiveView> view;
    std::unique_ptr<engine::ObserverFanout> observers;
    std::unique_ptr<research::StrategyRun> run;        // the session and its research metrics
    // What the page already has: series rows, order reports, fills, comparison curve.
    report::SeriesCursor series_sent;
    std::size_t orders_sent = 0, fills_sent = 0, curve_sent = 0;
    engine::Session& session() { return run->session(); }
    const engine::Session& session() const { return run->session(); }
};

struct Run {
    std::string config_path;
    std::vector<std::string> notes; // drained by state()
    std::vector<Variant> variants;  // set up from the start; sessions once instruments are known
    std::size_t shown = 0;          // whose panels and charts the page shows
    std::vector<InstrumentSpec> specs; // the instruments the sessions were built with
    bool built = false;
    std::unique_ptr<FeedCore> feed;
    bool record = false;
    std::optional<SessionRecorder> recorder;
    // A run continued from its recording: the instruments it was recorded with.
    std::optional<std::vector<InstrumentSpec>> continued;
    bool comparing() const { return variants.size() > 1; }
};

constexpr std::size_t activity_lines = 50;
constexpr std::size_t book_levels = 10;

std::unique_ptr<Run> current;
// Recorded text (session format v5) the worker has not written to storage yet. It lives
// outside the run, so the footer and whatever a failed run recorded can still be taken.
std::string pending_recording;

Run& run()
{
    if (!current) throw std::runtime_error("no live run is open");
    return *current;
}

// Times cross from JavaScript as decimal strings: nanoseconds since 1970 do not fit
// a double exactly.
std::int64_t nanoseconds(const char* text)
{
    const std::string_view view(text);
    std::int64_t value = 0;
    const auto [end, error] = std::from_chars(view.data(), view.data() + view.size(), value);
    if (error != std::errc{} || end != view.data() + view.size() || value < 0)
        throw std::runtime_error("invalid receive time");
    return value;
}

ReceiveTime at(const char* unix_ns, const char* elapsed_ns) { return {nanoseconds(unix_ns), nanoseconds(elapsed_ns)}; }

std::vector<std::string> split(std::string_view text)
{
    std::vector<std::string> out;
    while (!text.empty()) {
        const auto comma = text.find(',');
        out.emplace_back(text.substr(0, comma));
        if (comma == std::string_view::npos) break;
        text.remove_prefix(comma + 1);
    }
    return out;
}

// {"snapshot": {"instrument": i, "target": "/api/v3/depth?..."}} when one should be fetched.
toml::table next_snapshot(toml::table out = {})
{
    if (const auto request = run().feed->next_snapshot())
        out.insert("snapshot", toml::table{{"instrument", static_cast<std::int64_t>(request->instrument)},
                                           {"target", request->target}});
    return out;
}

const char* reply(const auto& execute)
{
    static std::string result;
    toml::table document;
    try {
        document = execute();
    } catch (const std::bad_alloc&) {
        current.reset();
        document = toml::table{{"error", std::string(out_of_memory)}};
    } catch (const std::exception& error) {
        current.reset();
        document = toml::table{{"error", error.what()}};
    }
    result = report::to_json(document);
    return result.c_str();
}

// The scenario needs the venue's scales and filters, so the sessions are built once they
// are known: from exchangeInfo, or from the header of the recording a run continues.
// Every variant uses the same valuation currency, as a comparison in Research does.
void build_sessions(Run& self, const std::vector<InstrumentSpec>& specs)
{
    std::optional<InstrumentSpec> home;
    for (auto& v : self.variants) {
        v.scenario = std::make_unique<scenario::PaperScenario>(
            scenario::load_paper_scenario(self.config_path, v.overrides, specs));
        if (!v.scenario->has_strategy()) throw std::runtime_error("Live trading requires [strategy] or [[strategies]].");
        const auto spec = v.scenario->home_spec();
        if (home && (spec.quote_asset != home->quote_asset || spec.quote_decimals != home->quote_decimals))
            throw std::runtime_error("All variants must use the same valuation currency.");
        home = spec;
        v.journal = std::make_unique<report::ReplayJournal>(v.scenario->config);
        v.view = std::make_unique<live_view::LiveView>(*v.scenario, activity_lines);
        v.observers = std::make_unique<engine::ObserverFanout>(
            std::initializer_list<engine::SessionObserver*>{v.journal.get(), v.view.get()});
        auto* journal = v.journal.get();
        auto* view = v.view.get();
        v.run = std::make_unique<research::StrategyRun>(self.config_path, v.overrides, specs, research::Watch{
            v.observers.get(), [journal, view](const engine::Session& session) {
                journal->attach(session);
                view->attach(session);
            }});
    }
    self.specs = specs;
    self.built = true;
}

// variants_path: a comparison file (Research's format: [[scenario]] with a name and
// overrides), or empty for a plain run.
toml::table open(const char* config_path, const char* symbols, bool record, const char* variants_path)
{
    current.reset();
    pending_recording.clear();
    auto next = std::make_unique<Run>();
    auto* self = next.get();
    self->config_path = config_path;
    self->record = record;
    if (*variants_path == '\0') {
        self->variants.emplace_back();
    } else {
        const auto definition = research::load_assumptions(variants_path);
        for (std::size_t i = 0; i < definition.scenarios.size(); ++i) {
            auto& v = self->variants.emplace_back();
            v.name = definition.scenarios[i].name;
            v.overrides = definition.scenarios[i].overrides;
            v.baseline = i == definition.baseline;
        }
        self->shown = definition.baseline;
    }
    self->feed = std::make_unique<FeedCore>(split(symbols), FeedCore::Output{
        // The scenario needs the venue's scales and filters, so the session is built
        // once exchangeInfo is known, before the first market event.
        [self](const std::vector<InstrumentSpec>& specs) {
            // A continued run keeps its session; the venue's rules must not have changed.
            if (self->continued) {
                if (specs != *self->continued)
                    throw std::runtime_error("The market rules changed since this session started (tick, lot, or "
                                             "notional filters); it cannot be continued. Start a new session.");
                return;
            }
            // The same SessionRecorder as the native `live --record`: the venue's
            // instruments in the header, then every event before it takes effect.
            if (self->record && !self->recorder)
                self->recorder.emplace(specs, [](std::string_view text) { pending_recording.append(text); });
            build_sessions(*self, specs);
        },
        [self](const MarketEvent& event) {
            if (self->recorder) self->recorder->append(event); // record first, as natively
            if (self->built)
                for (auto& v : self->variants) v.run->on_event(event);
        },
        {},
        [self](std::string_view text) {
            self->notes.emplace_back(text);
            for (auto& v : self->variants)
                if (v.view) v.view->note(text);
        }});
    toml::array names;
    for (const auto& symbol : self->feed->symbols()) names.push_back(symbol);
    toml::table out{{"symbols", std::move(names)}, {"metadata_target", self->feed->metadata_target()},
                    {"stream_target", self->feed->stream_target()},
                    {"rest_host", std::string(adapters::binance::rest_host)},
                    {"stream_host", std::string(adapters::binance::stream_host)}};
    current = std::move(next);
    return out;
}

toml::table line(const live_view::Line& value)
{
    return toml::table{{"tone", std::string(live_view::tone_name(value.tone))}, {"text", value.text}};
}

toml::table signed_value(const live_view::Signed& value)
{
    return toml::table{{"text", value.text}, {"sign", value.sign}};
}

toml::array lines(const std::vector<live_view::Line>& values)
{
    toml::array out;
    for (const auto& value : values) out.push_back(line(value));
    return out;
}

toml::array levels(const std::vector<live_view::BookLevel>& side)
{
    toml::array out;
    for (const auto& level : side) {
        toml::table row{{"price", level.price}, {"size", level.size}, {"size_atoms", level.size_atoms}};
        if (level.ours) row.insert("ours", toml::table{{"quantity", level.ours->quantity}, {"tags", level.ours->tags}});
        out.push_back(std::move(row));
    }
    return out;
}

// The panels of the terminal view (docs/web-research.md), from the shared LiveView.
toml::table panels(const live_view::LiveView& view)
{
    const auto r = view.result();
    toml::table result{{"asset", r.asset}, {"total", signed_value(r.total)}, {"percent", r.percent},
                       {"closed", signed_value(r.closed)}, {"open", signed_value(r.open)}, {"equity", r.equity},
                       {"start", r.start}, {"fees", r.fees}, {"fees_percent", r.fees_percent},
                       {"round_trips", r.round_trips}};
    const auto b = view.bot();
    toml::table bot{{"lines", lines(b.lines)}};
    if (b.banner) bot.insert("banner", line(*b.banner));
    toml::array strategies;
    for (const auto& row : b.strategies)
        strategies.push_back(toml::table{{"id", row.id}, {"pnl", signed_value(row.pnl)}, {"cash", row.cash},
                                         {"action", line(row.action)}});
    bot.insert("strategies", std::move(strategies));
    toml::array markets;
    for (const auto& market : view.markets(book_levels)) {
        toml::table entry{{"symbol", market.symbol}, {"base_asset", market.base_asset},
                          {"quote_asset", market.quote_asset}, {"live", market.live}, {"asks", levels(market.asks)},
                          {"bids", levels(market.bids)}, {"outside", lines(market.outside)}};
        if (market.spread) entry.insert("spread", *market.spread);
        markets.push_back(std::move(entry));
    }
    const auto w = view.wallet();
    toml::array rows;
    for (const auto& row : w.rows)
        rows.push_back(toml::table{{"asset", row.asset}, {"total", row.total}, {"free", row.free},
                                   {"locked", row.locked}, {"extra", row.extra}});
    toml::array activity;
    for (const auto& entry : view.activity())
        activity.push_back(toml::table{{"clock", entry.clock},
                                       {"tone", std::string(live_view::tone_name(entry.line.tone))},
                                       {"text", entry.line.text}});
    return toml::table{{"available", view.available()}, {"stopped", view.stopped()}, {"result", std::move(result)},
                       {"bot", std::move(bot)}, {"markets", std::move(markets)},
                       {"wallet", toml::table{{"rows", std::move(rows)}, {"notes", lines(w.notes)}}},
                       {"activity", std::move(activity)}};
}

constexpr std::string_view one_order_in_a_comparison =
    "cancelling one order works in a single run: each variant has its own orders";

// Profit and loss now: with a trusted valuation, or what was realized.
std::int64_t pnl_now(const engine::Session& session)
{
    if (const auto valuation = session.valuation()) return valuation->total_pnl_quote;
    return session.account().position().realized_pnl_quote;
}

// The comparison while it runs: one row per variant, with the new rows of its equity.
toml::array comparison(Run& self, const InstrumentSpec& home)
{
    std::int64_t baseline = 0;
    for (const auto& v : self.variants)
        if (v.baseline) baseline = pnl_now(v.session());
    toml::array rows;
    for (auto& v : self.variants) {
        const auto pnl = pnl_now(v.session());
        const auto result = v.view->result();
        toml::table row{{"name", v.name}, {"baseline", v.baseline},
                        {"pnl", signed_format_atoms(pnl, home.quote_decimals)},
                        {"delta", signed_format_atoms(signed_subtract(pnl, baseline), home.quote_decimals)},
                        {"round_trips", result.round_trips},
                        {"fills", static_cast<std::int64_t>(v.journal->fills().size())},
                        {"curve", v.journal->equity_since(home.quote_decimals, v.curve_sent)}};
        if (const auto banner = v.view->bot().banner) row.insert("state", line(*banner));
        rows.push_back(std::move(row));
    }
    return rows;
}

// Entries of `all` the page has not seen yet; `sent` moves to the end.
toml::array newer(const toml::array& all, std::size_t& sent)
{
    toml::array out;
    for (auto i = sent; i < all.size(); ++i) out.push_back(*all.get(i));
    sent = all.size();
    return out;
}

// What the page shows while the run goes on: counters, the top of each book, the
// panels, and what is new for the charts (series rows, order reports, fills, resting
// limit orders). Notes since the last call are drained.
toml::table state()
{
    auto& self = run();
    toml::array notes;
    for (auto& note : self.notes) notes.push_back(std::move(note));
    self.notes.clear();
    toml::table out{{"events", self.feed->events()}, {"trades", self.feed->trades()},
                    {"reconnects", static_cast<std::int64_t>(self.feed->reconnects())}, {"notes", std::move(notes)}};
    toml::array books;
    for (std::size_t i = 0; i < self.feed->instruments().size(); ++i) {
        const auto& spec = self.feed->instruments()[i];
        const auto& book = self.feed->book(static_cast<InstrumentId>(i));
        toml::table entry{{"symbol", spec.symbol}, {"synchronized", book.synchronized()}};
        if (const auto bid = book.best_bid()) entry.insert("bid", format_atoms(bid->price_atoms, spec.price_decimals));
        if (const auto ask = book.best_ask()) entry.insert("ask", format_atoms(ask->price_atoms, spec.price_decimals));
        books.push_back(std::move(entry));
    }
    out.insert("books", std::move(books));
    if (self.built) {
        auto& v = self.variants.at(self.shown);
        const auto& session = v.session();
        const auto home = v.scenario->home_spec();
        out.insert("home_asset", home.quote_asset);
        out.insert("orders", static_cast<std::int64_t>(v.journal->orders().size()));
        out.insert("fills", static_cast<std::int64_t>(v.journal->fills().size()));
        out.insert("view", panels(*v.view));
        out.insert("series", v.journal->series_since(home.quote_decimals, v.series_sent));
        out.insert("new_orders", newer(v.journal->orders(), v.orders_sent));
        out.insert("new_fills", newer(v.journal->fills(), v.fills_sent));
        toml::array open;
        for (const auto& order : session.open_orders()) {
            if (order.order.type != OrderType::limit) continue;
            const auto& spec = v.scenario->config.instrument_at(order.order.instrument);
            toml::table entry{{"id", std::to_string(order.order.id)}, {"symbol", spec.symbol},
                {"side", order.order.side == Side::buy ? "buy" : "sell"},
                {"price", format_atoms(order.order.limit_price_atoms, spec.price_decimals)},
                {"remaining", format_atoms(order.order.quantity_atoms - order.filled_quantity_atoms,
                                           spec.quantity_decimals)}};
            // Whether the engine would cancel it now, and why not.
            if (self.comparing()) entry.insert("cancel_refused", std::string(one_order_in_a_comparison));
            else if (const auto why = session.control_error({ControlAction::cancel, order.order.id, 0}))
                entry.insert("cancel_refused", *why);
            open.push_back(std::move(entry));
        }
        out.insert("open_orders", std::move(open));
        // Which manual commands the engine would apply now: the page enables what it is
        // told to; a command absent from `refused` would apply. In a comparison a command
        // goes to every variant, so it is refused only when no variant would take it.
        toml::table refused;
        for (const auto action : {ControlAction::pause, ControlAction::resume, ControlAction::close, ControlAction::kill}) {
            bool someone = false;
            for (const auto& other : self.variants) someone = someone || !other.session().control_error({action, 0, 0});
            if (!someone)
                if (const auto why = session.control_error({action, 0, 0}))
                    refused.insert(std::string(control_name(action)), *why);
        }
        out.insert("controls_refused", std::move(refused));
        // Without a trusted bid on every book the position has no value: absent, not zero.
        if (const auto valuation = session.valuation()) {
            out.insert("equity", format_atoms(valuation->equity_quote, home.quote_decimals));
            out.insert("pnl", signed_format_atoms(valuation->total_pnl_quote, home.quote_decimals));
        }
        if (self.comparing()) {
            out.insert("shown", static_cast<std::int64_t>(self.shown));
            out.insert("variants", comparison(self, home));
        }
    }
    return out;
}

// Continues a run whose page went away: its recording (without a footer) goes through
// a new session event by event, exactly as the live run did, so the account, orders,
// strategy state, journal, and panels are what they were. Then the run records on from
// its last whole event. The caller has opened the run with the same config and symbols.
toml::table continue_run(const char* recording)
{
    auto& self = run();
    RecordingFile file(recording);
    if (!file) throw std::runtime_error("Could not open the recording of the session.");
    bool had_market = false;
    const auto rest = replay_unfinished(file.stream(), [&](const MarketEvent& event) {
        for (auto& v : self.variants) v.run->on_event(event);
        const auto& first = self.variants.front().session();
        for (std::size_t i = 0; i < self.specs.size() && !had_market; ++i)
            had_market = first.available(static_cast<InstrumentId>(i));
    }, [&](const SessionMetadata& header) {
        if (header.instruments.size() != self.feed->symbols().size())
            throw std::runtime_error("The recording does not belong to this session's markets.");
        for (std::size_t i = 0; i < header.instruments.size(); ++i)
            if (header.instruments[i].symbol != self.feed->symbols()[i])
                throw std::runtime_error("The recording does not belong to this session's markets.");
        self.continued = header.instruments;
        build_sessions(self, header.instruments);
    }, [&](const ControlEvent& control) {
        for (auto& v : self.variants) v.session().apply_recorded(control);
    });
    self.feed->continue_from(rest.last.ordinal, had_market);
    if (self.record)
        self.recorder.emplace(rest.metadata.instruments, [](std::string_view text) { pending_recording.append(text); },
                              rest.last, rest.metadata.version);
    return toml::table{{"complete_bytes", std::to_string(rest.complete_bytes)},
                       {"last_ordinal", std::to_string(rest.last.ordinal)},
                       {"last_unix_ns", std::to_string(rest.last.receive_unix_ns)},
                       {"last_elapsed_ns", std::to_string(rest.last.receive_elapsed_ns)}};
}

// A person's command: the engine decides whether it applies now. An accepted one is
// recorded first (after the last market event), then applied, exactly as a replay will.
// In a comparison it goes to every variant, each taking what applies to it, and it is
// refused only when none would. A refused one changes nothing: {"refused": "why"}.
toml::table control(std::string_view action, std::int64_t argument, ReceiveTime now)
{
    auto& self = run();
    if (!self.built) return toml::table{{"refused", "the session has no market data yet"}};
    const auto parsed = parse_control_action(action);
    if (!parsed) throw std::runtime_error("unknown control command");
    ControlCommand command{*parsed, 0, 0};
    if (*parsed == ControlAction::cancel) command.order_id = argument;
    if (*parsed == ControlAction::close) command.instrument = static_cast<InstrumentId>(argument);
    if (*parsed == ControlAction::cancel && self.comparing())
        return toml::table{{"refused", std::string(one_order_in_a_comparison)}};
    bool someone = false;
    for (const auto& v : self.variants) someone = someone || !v.session().control_error(command);
    if (!someone)
        return toml::table{{"refused", *self.variants.at(self.shown).session().control_error(command)}};
    const ControlEvent event{self.variants.front().session().last_ordinal(), now.unix_ns, now.elapsed_ns, command};
    if (self.recorder) self.recorder->append(event); // record first, as with market events
    for (auto& v : self.variants) v.session().apply_recorded(event);
    return toml::table{};
}

// Which variant's panels and charts the page shows; it gets that variant's rows again
// from the start.
toml::table show(std::int64_t index)
{
    auto& self = run();
    if (index < 0 || static_cast<std::size_t>(index) >= self.variants.size()) throw std::runtime_error("no such variant");
    self.shown = static_cast<std::size_t>(index);
    auto& v = self.variants[self.shown];
    v.series_sent = {};
    v.orders_sent = v.fills_sent = 0;
    return toml::table{};
}

toml::table finish(ReceiveTime now)
{
    auto& self = run();
    self.feed->finish(now);
    if (self.recorder) self.recorder->finish(); // the footer: the recording is complete
    if (!self.built) throw std::runtime_error("the run ended before any instrument metadata arrived");
    if (!self.comparing()) {
        auto& v = self.variants.front();
        v.run->finish();
        auto body = report::replay_body(*v.scenario, v.session(), *v.journal, self.feed->events());
        // The exact settings of the run, so its recording can be replayed under other
        // execution assumptions (a sensitivity check).
        body.insert("config", scenario::effective_config_text(self.config_path, v.overrides, self.specs));
        report::seal(body, "live");
        current.reset();
        return body;
    }
    // A comparison: Research's compare report, made from the live run. A comparison of
    // the recording in Research equals it when no manual command was given (Research
    // replays the market only).
    std::vector<research::RunMetrics> metrics;
    for (auto& v : self.variants) metrics.push_back(v.run->finish());
    const auto home = self.variants.front().scenario->home_spec();
    std::int64_t baseline = 0;
    for (std::size_t i = 0; i < self.variants.size(); ++i)
        if (self.variants[i].baseline) baseline = metrics[i].pnl_quote_atoms;
    toml::array rows;
    for (std::size_t i = 0; i < self.variants.size(); ++i) {
        const auto& v = self.variants[i];
        const auto& run = metrics[i];
        toml::table row{{"pnl", signed_format_atoms(run.pnl_quote_atoms, home.quote_decimals)},
                        {"fees", format_atoms(run.fees_quote_atoms, home.quote_decimals)},
                        {"drawdown", format_atoms(run.max_drawdown_quote_atoms, home.quote_decimals)},
                        {"round_trips", std::to_string(run.round_trips)}, {"name", v.name}, {"baseline", v.baseline},
                        {"delta", signed_format_atoms(signed_subtract(run.pnl_quote_atoms, baseline), home.quote_decimals)},
                        {"config", scenario::effective_config_text(self.config_path, v.overrides, self.specs)}};
        const auto curve = v.journal->series(home.quote_decimals);
        toml::table series;
        for (const auto* key : {"start_unix_ns", "initial_equity", "equity"})
            if (const auto* node = curve.get(key)) series.insert(key, *node);
        row.insert("series", std::move(series));
        rows.push_back(std::move(row));
    }
    toml::table body{{"home_asset", home.quote_asset}, {"rows", std::move(rows)}, {"live", true},
                     {"events", std::to_string(self.feed->events())}};
    report::seal(body, "compare");
    current.reset();
    return body;
}
} // namespace
} // namespace tickforge::web

using namespace tickforge::web;

// record: 1 to record the run (taken with tickforge_live_take_recording). variants: a
// comparison file to run its scenarios side by side, or "" for a plain run.
extern "C" const char* tickforge_live_open(const char* config_path, const char* symbols, int record,
                                           const char* variants)
{
    return reply([&] { return open(config_path, symbols, record != 0, variants); });
}

// Which variant of a comparison the page shows in detail.
extern "C" const char* tickforge_live_show(int index)
{
    return reply([&] { return show(index); });
}

// After tickforge_live_open with the same config and symbols: rebuilds the run from its
// unfinished recording. {"complete_bytes": the recording's length up to its last whole
// event (cut the rest off, then append), "last_unix_ns", "last_elapsed_ns", ...}.
extern "C" const char* tickforge_live_continue(const char* recording)
{
    return reply([&] { return continue_run(recording); });
}

// The page is back after going away: resets every book with "page_reload" at `now`
// (whose elapsed time goes on from the recording's last event).
extern "C" const char* tickforge_live_reloaded(const char* unix_ns, const char* elapsed_ns)
{
    return reply([&] {
        run().feed->page_reloaded(at(unix_ns, elapsed_ns));
        return toml::table{};
    });
}

// The recorded text since the previous call, for the worker to append to storage.
extern "C" const char* tickforge_live_take_recording()
{
    static std::string taken;
    taken = std::move(pending_recording);
    pending_recording.clear();
    return taken.c_str();
}

extern "C" const char* tickforge_live_metadata(const char* body)
{
    return reply([&] {
        run().feed->metadata(body);
        return toml::table{};
    });
}

extern "C" const char* tickforge_live_connecting(const char* unix_ns, const char* elapsed_ns)
{
    return reply([&] {
        run().feed->connecting(at(unix_ns, elapsed_ns));
        return toml::table{};
    });
}

extern "C" const char* tickforge_live_message(const char* text, const char* unix_ns, const char* elapsed_ns)
{
    return reply([&] {
        if (run().feed->message(text, at(unix_ns, elapsed_ns)) == FeedCore::Delivery::server_shutdown)
            return toml::table{{"shutdown", true}};
        return next_snapshot();
    });
}

extern "C" const char* tickforge_live_snapshot(int instrument, const char* body, const char* unix_ns,
                                               const char* elapsed_ns)
{
    return reply([&] {
        run().feed->snapshot(static_cast<tickforge::InstrumentId>(instrument), body, at(unix_ns, elapsed_ns));
        return next_snapshot();
    });
}

extern "C" const char* tickforge_live_stale(const char* elapsed_ns)
{
    return reply([&] { return toml::table{{"stale", run().feed->stale(nanoseconds(elapsed_ns))}}; });
}

extern "C" const char* tickforge_live_disconnected(const char* reason, const char* unix_ns, const char* elapsed_ns)
{
    return reply([&] {
        return toml::table{{"delay", static_cast<std::int64_t>(run().feed->disconnected(reason, at(unix_ns, elapsed_ns)))}};
    });
}

extern "C" const char* tickforge_live_state()
{
    return reply([] { return state(); });
}

// action: pause, resume, cancel (argument: order ID), close (argument: instrument), kill.
extern "C" const char* tickforge_live_control(const char* action, const char* argument, const char* unix_ns,
                                              const char* elapsed_ns)
{
    return reply([&] {
        const std::string_view text(argument);
        std::int64_t value = 0;
        if (!text.empty() && std::from_chars(text.data(), text.data() + text.size(), value).ec != std::errc{})
            throw std::runtime_error("invalid control argument");
        return control(action, value, at(unix_ns, elapsed_ns));
    });
}

extern "C" const char* tickforge_live_finish(const char* unix_ns, const char* elapsed_ns)
{
    return reply([&] { return finish(at(unix_ns, elapsed_ns)); });
}

extern "C" void tickforge_live_close()
{
    current.reset();
}

#ifndef __EMSCRIPTEN__
namespace tickforge::web {
std::string run_live_transcript(const std::string& transcript, const std::string& config, const std::string& symbols,
                                bool states, const std::string& recording, const std::string& variants)
{
    std::string taken = "[";
    const auto failed = [](std::string_view json) { return json.find("\"error\"") != std::string_view::npos; };
    std::string last = tickforge_live_open(config.c_str(), symbols.c_str(), recording.empty() ? 0 : 1, variants.c_str());
    if (failed(last)) return last;
    std::ofstream recorded;
    if (!recording.empty()) {
        recorded.open(recording, std::ios::binary | std::ios::trunc);
        if (!recorded) return R"({"error": "cannot create the recording"})";
    }
    // As the browser worker does: write what was recorded after every input.
    const auto store = [&] { if (recorded.is_open()) recorded << tickforge_live_take_recording() << std::flush; };
    std::ifstream input(transcript);
    if (!input) return R"({"error": "cannot open the transcript"})";
    std::optional<int> pending; // the instrument of the requested snapshot
    const auto remember = [&](const std::string& json) {
        const auto at = json.find("\"instrument\"");
        if (at == std::string::npos) return;
        pending = std::stoi(json.substr(json.find(':', at) + 1));
    };
    std::string line;
    while (std::getline(input, line)) {
        if (line.empty() || line.front() == '#') continue;
        std::istringstream fields(line);
        std::string kind, unix_ns, elapsed_ns;
        fields >> kind >> unix_ns >> elapsed_ns;
        std::string payload;
        std::getline(fields >> std::ws, payload);
        if (kind == "metadata") last = tickforge_live_metadata(payload.c_str());
        else if (kind == "connecting") last = tickforge_live_connecting(unix_ns.c_str(), elapsed_ns.c_str());
        else if (kind == "message") last = tickforge_live_message(payload.c_str(), unix_ns.c_str(), elapsed_ns.c_str());
        else if (kind == "snapshot") {
            if (!pending) return R"({"error": "transcript: a snapshot nobody requested"})";
            const auto instrument = *pending;
            pending.reset();
            last = tickforge_live_snapshot(instrument, payload.c_str(), unix_ns.c_str(), elapsed_ns.c_str());
        } else if (kind == "disconnected") {
            pending.reset();
            last = tickforge_live_disconnected(payload.c_str(), unix_ns.c_str(), elapsed_ns.c_str());
        } else if (kind == "show") {
            std::istringstream words(payload);
            int index = 0;
            words >> index;
            last = tickforge_live_show(index);
        } else if (kind == "control") {
            std::istringstream words(payload);
            std::string action, argument;
            words >> action >> argument;
            last = tickforge_live_control(action.c_str(), argument.c_str(), unix_ns.c_str(), elapsed_ns.c_str());
        } else if (kind == "reload") {
            // The page goes away while a row is being written; a new page continues.
            if (!recorded.is_open()) return R"({"error": "transcript: reload needs a recording"})";
            tickforge_live_close();
            recorded << "depth,0,99,1,2" << std::flush; // cut short
            recorded.close();
            last = tickforge_live_open(config.c_str(), symbols.c_str(), 1, variants.c_str());
            if (failed(last)) return last;
            last = tickforge_live_continue(recording.c_str());
            if (failed(last)) return last;
            const auto where = last.find("\"complete_bytes\"");
            const auto quote = last.find('"', last.find(':', where) + 1);
            const auto bytes = std::stoull(last.substr(quote + 1));
            std::filesystem::resize_file(recording, bytes);
            recorded.open(recording, std::ios::binary | std::ios::app);
            pending.reset();
            last = tickforge_live_reloaded(unix_ns.c_str(), elapsed_ns.c_str());
        } else if (kind == "state") {
            last = tickforge_live_state();
            taken += (taken.size() > 1 ? "," : "") + last;
        } else if (kind == "finish") {
            last = tickforge_live_finish(unix_ns.c_str(), elapsed_ns.c_str());
            store();
            return states && !failed(last) ? taken + "]" : last;
        }
        else return R"({"error": "transcript: unknown input"})";
        store();
        if (failed(last)) return last;
        remember(last);
    }
    return R"({"error": "transcript ended without finish"})";
}
} // namespace tickforge::web
#endif
