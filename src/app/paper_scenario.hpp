#pragma once
#include <tickforge/execution/execution.hpp>
#include <tickforge/execution/risk.hpp>
#include <tickforge/strategy/threshold.hpp>
#include <tickforge/strategy/mean_reversion.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::app {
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
};

// One paper experiment, read from a TOML config (see docs/paper-trading.md) and
// converted to integer atoms. Either scripted orders, [strategy], or [[strategies]].
struct PaperScenario {
    std::int64_t initial_quote_atoms;
    std::int64_t initial_base_atoms;
    std::int64_t initial_base_cost_atoms;
    execution::PaperConfig config;
    execution::RiskLimits risk;         // [risk]; all limits off when absent
    std::vector<ScriptOrder> orders;
    std::vector<ScriptCancel> cancels;  // sent after the orders of the same event
    std::optional<strategy::ThresholdConfig> strategy;             // threshold and threshold_maker
    std::optional<strategy::MeanReversionConfig> mean_reversion;   // mean_reversion and mean_reversion_maker
    std::string strategy_type;          // single-strategy type when [strategy] is used
    std::vector<StrategyEntry> strategies; // [[strategies]] portfolio in declaration order
    bool has_strategy() const { return strategy || mean_reversion || !strategies.empty(); }
    std::vector<std::string> overrides; // "key=value" as given, applied before validation
};
// Inspects top-level `instrument` (if present) and whether `[strategy]` or `[[strategies]]`
// is configured before connecting to a live feed.
std::optional<std::string> peek_config_instrument(std::string_view path, const std::vector<std::string>& overrides,
                                                  bool* out_has_strategy = nullptr);
// Reads a recorded session's instrument specification and verifies it has a single pair.
InstrumentSpec read_single_session_instrument(std::string_view session_path);
// Verifies all recorded sessions share the same instrument and decimal scales, merging filters.
InstrumentSpec read_common_session_instrument(const std::vector<std::string>& session_paths);

// Overrides replace or add scalar values by dotted key, e.g. "strategy.stop_loss=0.3%".
PaperScenario load_paper_scenario(std::string_view path, const std::vector<std::string>& overrides,
                                  const InstrumentSpec& session_instrument = btcusdt_legacy_spec());
// The config file with the overrides applied, as TOML text (comments are not kept).
// It is validated like a run, so the text always loads.
std::string effective_config_text(std::string_view path, const std::vector<std::string>& overrides,
                                  const InstrumentSpec& session_instrument = btcusdt_legacy_spec());
}
