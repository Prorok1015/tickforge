#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

struct WASMModuleCommon;
struct WASMModuleInstanceCommon;
struct WASMExecEnv;

namespace tickforge::wasm {

// Returns true when `bytes` begins with the 4-byte WebAssembly magic (`\0asm`).
bool is_wasm_binary(std::span<const std::uint8_t> bytes);
// Reads the first 4 bytes of `path` and returns true if it starts with `\0asm`.
bool is_wasm_file(const std::filesystem::path& path);

// Thread-safe compiled/loaded WAMR module backed by its own mutable bytecode buffer.
class WasmModule : public std::enable_shared_from_this<WasmModule> {
public:
    WasmModule(const WasmModule&) = delete;
    WasmModule& operator=(const WasmModule&) = delete;

    const std::string& label() const noexcept { return label_; }
    std::size_t bytecode_size() const noexcept { return bytecode_.size(); }
    bool has_export(std::string_view name) const;

    // Instantiates an isolated module instance + exec_env with bounded linear memory.
    struct InstanceHandle {
        WASMModuleInstanceCommon* inst = nullptr;
        WASMExecEnv* exec_env = nullptr;
        std::shared_ptr<const WasmModule> owner;

        InstanceHandle() = default;
        ~InstanceHandle();
        InstanceHandle(const InstanceHandle&) = delete;
        InstanceHandle& operator=(const InstanceHandle&) = delete;
        InstanceHandle(InstanceHandle&& other) noexcept;
        InstanceHandle& operator=(InstanceHandle&& other) noexcept;
    };

    InstanceHandle instantiate(std::uint32_t max_memory_kb, std::uint32_t stack_size_bytes = 65536) const;

private:
    friend class WasmEngine;

    WasmModule(std::string source_label, std::vector<std::uint8_t> bytecode);

    std::string label_;
    std::vector<std::uint8_t> bytecode_;
    WASMModuleCommon* module_ = nullptr;
    mutable std::mutex inst_mutex_;
};

// Process-wide WAMR engine and thread-safe module cache.
// Initializes WAMR once. Outstanding modules keep the runtime alive.
class WasmEngine {
public:
    static WasmEngine& instance();

    // Loads and caches a .wasm file by canonical/lexically-normal path.
    std::shared_ptr<const WasmModule> load_file(const std::filesystem::path& path);

    // Loads an uncached module directly from raw bytecode (useful in unit tests).
    std::shared_ptr<const WasmModule> load_bytes(std::string label, std::vector<std::uint8_t> bytecode);

    // Ensures the calling OS thread has WAMR thread-local state initialized.
    static void ensure_thread_env();

private:
    class Runtime;

    WasmEngine();
    ~WasmEngine();

    WasmEngine(const WasmEngine&) = delete;
    WasmEngine& operator=(const WasmEngine&) = delete;

    std::shared_ptr<Runtime> runtime_;
    std::mutex cache_mutex_;
    std::unordered_map<std::string, std::shared_ptr<const WasmModule>> cache_;
};

} // namespace tickforge::wasm
