#include <tickforge/scenario/paper_scenario.hpp>
#include <tickforge/strategy/cross_arb.hpp>
#include <tickforge/strategy/lead_lag.hpp>
#include <tickforge/strategy/mean_reversion.hpp>
#include <tickforge/strategy/mean_reversion_maker.hpp>
#include <tickforge/strategy/threshold_maker.hpp>

namespace tickforge::scenario {
namespace {
std::unique_ptr<strategy::Strategy> build_policy(std::string_view type,
                                                 const std::optional<strategy::ThresholdConfig>& thresh,
                                                 const std::optional<strategy::MeanReversionConfig>& mr,
                                                 const std::optional<strategy::CrossArbConfig>& arb,
                                                 const std::optional<strategy::LeadLagConfig>& ll,
                                                 const std::optional<wasm::WasmStrategyConfig>& wasm_cfg)
{
#ifdef TICKFORGE_ENABLE_GUEST_STRATEGIES
    if (wasm_cfg) return std::make_unique<wasm::WasmStrategy>(*wasm_cfg);
#else
    static_cast<void>(wasm_cfg);
#endif
    if (arb) return std::make_unique<strategy::CrossArb>(*arb);
    if (ll) return std::make_unique<strategy::LeadLag>(*ll);
    if (mr) {
        if (type == "mean_reversion_maker") return std::make_unique<strategy::MeanReversionMaker>(*mr);
        return std::make_unique<strategy::MeanReversion>(*mr);
    }
    if (!thresh) return nullptr;
    if (type == "threshold_maker") return std::make_unique<strategy::ThresholdMaker>(*thresh);
    return std::make_unique<strategy::Threshold>(*thresh);
}

std::unique_ptr<strategy::Strategy> make_strategy(const PaperScenario& scenario)
{
    return build_policy(scenario.strategy_type, scenario.strategy, scenario.mean_reversion,
                        scenario.cross_arb, scenario.lead_lag, scenario.wasm_strategy);
}

std::vector<engine::StrategySlot> make_strategy_slots(const PaperScenario& scenario)
{
    std::vector<engine::StrategySlot> slots;
    slots.reserve(scenario.strategies.size());
    for (const auto& entry : scenario.strategies) {
        slots.push_back({entry.id, entry.initial_quote_atoms, entry.initial_base_atoms, entry.initial_base_cost_atoms,
                         entry.risk, entry.max_position_quantity_atoms,
                         build_policy(entry.strategy_type, entry.strategy, entry.mean_reversion,
                                      entry.cross_arb, entry.lead_lag, entry.wasm_strategy),
                         entry.initial_assets, entry.target_instrument});
    }
    return slots;
}

} // namespace

std::unique_ptr<engine::Session> make_session(const PaperScenario& scenario, engine::SessionObserver& observer,
                                              const engine::SessionState* restored)
{
    const engine::SessionConfig cfg{scenario.config, scenario.risk, scenario.initial_quote_atoms,
                                    scenario.initial_base_atoms, scenario.initial_base_cost_atoms,
                                    scenario.home_asset, scenario.initial_assets, scenario.strategy_instrument};
    if (!scenario.strategies.empty())
        return std::make_unique<engine::Session>(cfg, make_strategy_slots(scenario), observer, restored);
    return std::make_unique<engine::Session>(cfg, make_strategy(scenario), observer, restored);
}

} // namespace tickforge::scenario
