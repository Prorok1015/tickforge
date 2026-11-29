#pragma once

#include <tickforge/core/instrument.hpp>
#include <tickforge/strategy/strategy.hpp>
#include <tickforge/wasm/wasm_runtime.hpp>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::wasm {

struct WasmStrategyConfig {
    // Human-readable name for error messages (e.g. script path or wasm path).
    std::string display_name;
    // Path to the .wasm module to execute (either direct strategy or guest language runtime).
    std::filesystem::path wasm_path;
    // Optional script source bytes passed to guest runtime via tf_script_len / tf_read_script.
    std::vector<std::uint8_t> script_bytes;
    // Flat string key/value parameters from [strategy] or [[strategies]].
    std::map<std::string, std::string, std::less<>> params;
    // Session instruments in index order (0..N-1). Must be non-empty.
    std::vector<InstrumentSpec> instruments;
    // Effective configured quantity step per instrument (falls back to InstrumentSpec::quantity_step_atoms).
    std::vector<std::int64_t> quantity_steps_atoms;
    // Optional home asset decimals for cost-basis scaling in multi-asset sessions.
    std::optional<int> home_decimals = std::nullopt;
    // Optional target instrument when pinned in multi-instrument mode.
    std::optional<InstrumentId> target_instrument = std::nullopt;
    // Session fees (parts per million), exposed via tf_fee_ppm / tf_maker_fee_ppm.
    std::int64_t fee_ppm = 0;
    std::int64_t maker_fee_ppm = 0;
    // Upper bound on guest linear memory in KiB (default 4096 KiB = 64 WASM pages).
    std::uint32_t max_memory_kb = 4096;
    // Executed WebAssembly instructions allowed per call into the guest (_initialize,
    // tf_init, each tf_on_market, tf_set_next_order_id). Counted by the interpreter, not a
    // clock, so a build stops a script at the same instruction on every run and machine
    // (GCC/Clang and MSVC builds dispatch differently and may differ by a few instructions
    // per call); an endless loop ends the run with an error instead of hanging it.
    std::int32_t max_instructions_per_call = 1000000000;
};

// Executes a compiled WebAssembly strategy or guest script runtime inside WAMR.
class WasmStrategy final : public strategy::Strategy {
public:
    explicit WasmStrategy(WasmStrategyConfig config);
    // Test constructor accepting an already-loaded module (e.g. from in-memory bytes).
    WasmStrategy(WasmStrategyConfig config, std::shared_ptr<const WasmModule> module);
    ~WasmStrategy() override;

    WasmStrategy(const WasmStrategy&) = delete;
    WasmStrategy& operator=(const WasmStrategy&) = delete;

    std::vector<strategy::Action> on_market(const strategy::View& view) override;
    void set_next_order_id(std::int64_t next_id) override;
    std::string status() const override { return status_; }

    // Parameter keys from config.params that were NOT queried during tf_init().
    std::vector<std::string> unread_params() const;

private:
    // Calls a guest export under the instruction budget; a trap becomes an exception naming `stage`.
    void call_guest(void* function, std::uint32_t argc, std::uint32_t* argv, std::string_view stage);
    struct Impl;
    void init_instance(std::shared_ptr<const WasmModule> module);

    WasmStrategyConfig config_;
    WasmModule::InstanceHandle handle_;
    void* fn_init_ = nullptr;
    void* fn_on_market_ = nullptr;
    void* fn_set_next_order_id_ = nullptr;

    // Runtime state accessed by host ABI callbacks during tf_init / tf_on_market.
    const strategy::View* current_view_ = nullptr;
    std::vector<strategy::Action> pending_actions_;
    std::set<std::string, std::less<>> read_params_;
    std::int64_t next_order_id_ = 1;
    std::uint64_t rng_state_ = 0x9E3779B97F4A7C15ULL;
    std::string status_;
    bool in_on_market_ = false;

    friend struct WasmAbiHost;
};

} // namespace tickforge::wasm
