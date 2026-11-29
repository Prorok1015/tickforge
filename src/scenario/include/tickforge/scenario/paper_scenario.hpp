#pragma once
#include <tickforge/accounting/account.hpp>
#include <tickforge/execution/execution.hpp>
#include <tickforge/execution/risk.hpp>
#include <tickforge/engine/session.hpp>
#include <tickforge/strategy/cross_arb.hpp>
#include <tickforge/strategy/lead_lag.hpp>
#include <tickforge/strategy/mean_reversion.hpp>
#include <tickforge/strategy/threshold.hpp>
#include <tickforge/wasm/wasm_strategy.hpp>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::scenario {
struct ScriptOrder { std::int64_t after_ordinal; Order order; };
struct ScriptCancel { std::int64_t after_ordinal; std::int64_t order_id; };

// One named strategy entry from [[strategies]] with its dedicated capital and risk limits.
struct StrategyEntry {
    std::string id;
    std::int64_t initial_quote_atoms = 0;
    std::int64_t initial_base_atoms = 0;
    std::int64_t initial_base_cost_atoms = 0;
    std::optional<std::int64_t> max_position_quantity_atoms = std::nullopt;
    execution::RiskLimits risk;
    std::string strategy_type;
    std::optional<strategy::ThresholdConfig> strategy;
    std::optional<strategy::MeanReversionConfig> mean_reversion;
    std::optional<strategy::CrossArbConfig> cross_arb;
    std::optional<strategy::LeadLagConfig> lead_lag;
    std::optional<wasm::WasmStrategyConfig> wasm_strategy;
    std::optional<InstrumentId> target_instrument = std::nullopt;
    std::map<std::string, accounting::InitialAsset, std::less<>> initial_assets = {};
};

// One paper experiment, read from a TOML config (see docs/paper-trading.md) and
// converted to integer atoms. Either scripted orders, [strategy], or [[strategies]].
struct PaperScenario {
    std::int64_t initial_quote_atoms = 0;
    std::int64_t initial_base_atoms = 0;
    std::int64_t initial_base_cost_atoms = 0;
    execution::PaperConfig config;
    execution::RiskLimits risk;         // [risk]; all limits off when absent
    std::vector<ScriptOrder> orders;
    std::vector<ScriptCancel> cancels;  // sent after the orders of the same event
    std::optional<strategy::ThresholdConfig> strategy;             // threshold and threshold_maker
    std::optional<strategy::MeanReversionConfig> mean_reversion;   // mean_reversion and mean_reversion_maker
    std::optional<strategy::CrossArbConfig> cross_arb;             // cross_arb
    std::optional<strategy::LeadLagConfig> lead_lag;               // lead_lag
    std::optional<wasm::WasmStrategyConfig> wasm_strategy;         // external .wasm or script strategy
    std::optional<InstrumentId> strategy_instrument = std::nullopt;
    std::string strategy_type;          // single-strategy type when [strategy] is used
    std::vector<StrategyEntry> strategies; // [[strategies]] portfolio in declaration order
    std::string home_asset = {};        // non-empty in multi-instrument mode
    std::map<std::string, accounting::InitialAsset, std::less<>> initial_assets = {};
    bool has_strategy() const
    {
        return strategy || mean_reversion || cross_arb || lead_lag || wasm_strategy || !strategies.empty();
    }
    std::vector<std::string> symbols() const;
    InstrumentSpec home_spec() const;
    std::vector<std::string> overrides; // "key=value" as given, applied before validation
};

// Inspects top-level `instrument` / `instruments` (if present) and whether `[strategy]` or
// `[[strategies]]` is configured before connecting to a live feed.
std::optional<std::string> peek_config_instrument(std::string_view path, const std::vector<std::string>& overrides,
                                                  bool* out_has_strategy = nullptr);
std::vector<std::string> peek_config_instruments(std::string_view path, const std::vector<std::string>& overrides,
                                                 bool* out_has_strategy = nullptr);

// Reads a recorded session's instrument specification(s).
InstrumentSpec read_single_session_instrument(std::string_view session_path);
std::vector<InstrumentSpec> read_session_instruments(std::string_view session_path);
// Verifies all recorded sessions share the same instrument list and decimal scales, merging filters.
InstrumentSpec read_common_session_instrument(const std::vector<std::string>& session_paths);
std::vector<InstrumentSpec> read_common_session_instruments(const std::vector<std::string>& session_paths);

// Overrides replace or add scalar values by dotted key, e.g. "strategy.stop_loss=0.3%".
PaperScenario load_paper_scenario(std::string_view path, const std::vector<std::string>& overrides,
                                  const InstrumentSpec& session_instrument = btcusdt_legacy_spec());
PaperScenario load_paper_scenario(std::string_view path, const std::vector<std::string>& overrides,
                                  const std::vector<InstrumentSpec>& session_instruments);
// The config file with the overrides applied, as TOML text (comments are not kept).
// It is validated like a run, so the text always loads.
std::string effective_config_text(std::string_view path, const std::vector<std::string>& overrides,
                                  const InstrumentSpec& session_instrument = btcusdt_legacy_spec());
std::string effective_config_text(std::string_view path, const std::vector<std::string>& overrides,
                                  const std::vector<InstrumentSpec>& session_instruments);
std::unique_ptr<engine::Session> make_session(const PaperScenario& scenario, engine::SessionObserver& observer,
                                              const engine::SessionState* restored = nullptr);

} // namespace tickforge::scenario
