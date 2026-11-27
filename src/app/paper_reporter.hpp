#pragma once
#include "paper_scenario.hpp"
#include "paper_diagnostics.hpp"
#include <tickforge/core/events.hpp>
#include <tickforge/execution/order_manager.hpp>
#include <tickforge/engine/session.hpp>

#include <optional>

namespace tickforge::app {
using Mark = engine::Mark;

// Quote atoms formatted to `spec.quote_decimals` places.
std::string money_text(std::int64_t atoms, const InstrumentSpec& spec = btcusdt_legacy_spec());
// Signed quote atoms with an explicit sign.
std::string signed_money_text(std::int64_t atoms, const InstrumentSpec& spec = btcusdt_legacy_spec());
// "k=v; k=v" in command-line order, or "none".
std::string overrides_text(const std::vector<std::string>& overrides);
void paper_header(std::string_view session, std::string_view scenario, const PaperScenario& config);
void paper_market(const MarketEvent& event, bool available);
// first: the order's first report (shows the request and its reservation).
void paper_order(const execution::OrderReport& report, bool first = true,
                 const InstrumentSpec& spec = btcusdt_legacy_spec());
void paper_order_multi(const execution::OrderReport& report, bool first,
                       const InstrumentSpec& pair_spec, const InstrumentSpec& home_spec);
void paper_summary(const accounting::Account& account, std::size_t orders, std::size_t rejected,
                   std::size_t fills, std::int64_t fees, std::optional<Mark> mark,
                   const InstrumentSpec& spec = btcusdt_legacy_spec());
void paper_multi_summary(const engine::Session& session, const PaperScenario& scenario,
                         std::size_t orders, std::size_t rejected, std::size_t fills, std::int64_t fees_home);
// Per-strategy sub-ledger and unallocated reserve breakdown when running [[strategies]].
void paper_strategies_summary(const engine::Session& session,
                              const InstrumentSpec& spec = btcusdt_legacy_spec());
// How far simulated fills can be trusted, and what the market did right after them.
void paper_fill_diagnostics(const FillStats& stats, const Markouts& markouts,
                            const InstrumentSpec& spec = btcusdt_legacy_spec(),
                            bool multi_instrument = false);
}
