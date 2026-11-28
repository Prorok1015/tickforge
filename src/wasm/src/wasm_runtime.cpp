#include <tickforge/wasm/wasm_runtime.hpp>
#include "wasm_abi_internal.hpp"
#include <wasm_export.h>
#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <limits>
#include <mutex>
#include <stdexcept>

namespace tickforge::wasm {
namespace {

std::string cache_key_for(const std::filesystem::path& path)
{
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(path, ec);
    return ec ? path.lexically_normal().string() : canon.string();
}

std::vector<std::uint8_t> read_binary_file(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error(std::format("cannot open wasm module '{}'", path.string()));
    const auto end_pos = file.tellg();
    if (end_pos < 0)
        throw std::runtime_error(std::format("cannot determine size of wasm module '{}'", path.string()));
    const auto size = static_cast<std::size_t>(end_pos);
    std::vector<std::uint8_t> bytes(size);
    file.seekg(0, std::ios::beg);
    if (size > 0 && !file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))
        throw std::runtime_error(std::format("failed reading wasm module '{}'", path.string()));
    return bytes;
}

} // namespace

bool is_wasm_binary(std::span<const std::uint8_t> bytes)
{
    return bytes.size() >= 4 && bytes[0] == 0x00 && bytes[1] == 'a' && bytes[2] == 's' && bytes[3] == 'm';
}

bool is_wasm_file(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::uint8_t magic[4]{};
    if (!file.read(reinterpret_cast<char*>(magic), sizeof(magic))) return false;
    return is_wasm_binary(magic);
}

WasmModule::InstanceHandle::~InstanceHandle()
{
    if (exec_env) wasm_runtime_destroy_exec_env(exec_env);
    if (inst) {
        if (owner) {
            std::lock_guard lock(owner->inst_mutex_);
            wasm_runtime_deinstantiate(inst);
        } else {
            wasm_runtime_deinstantiate(inst);
        }
    }
}

WasmModule::InstanceHandle::InstanceHandle(InstanceHandle&& other) noexcept
    : inst(other.inst), exec_env(other.exec_env), owner(std::move(other.owner))
{
    other.inst = nullptr;
    other.exec_env = nullptr;
}

WasmModule::InstanceHandle& WasmModule::InstanceHandle::operator=(InstanceHandle&& other) noexcept
{
    if (this == &other) return *this;
    if (exec_env) wasm_runtime_destroy_exec_env(exec_env);
    if (inst) {
        if (owner) {
            std::lock_guard lock(owner->inst_mutex_);
            wasm_runtime_deinstantiate(inst);
        } else {
            wasm_runtime_deinstantiate(inst);
        }
    }
    inst = other.inst;
    exec_env = other.exec_env;
    owner = std::move(other.owner);
    other.inst = nullptr;
    other.exec_env = nullptr;
    return *this;
}

WasmModule::WasmModule(std::string source_label, std::vector<std::uint8_t> bytecode)
    : label_(std::move(source_label)), bytecode_(std::move(bytecode))
{
}

bool WasmModule::has_export(std::string_view name) const
{
    if (!module_) return false;
    const std::int32_t count = wasm_runtime_get_export_count(module_);
    for (std::int32_t i = 0; i < count; ++i) {
        wasm_export_t exp{};
        wasm_runtime_get_export_type(module_, i, &exp);
        if (exp.name && std::string_view(exp.name) == name) return true;
    }
    return false;
}

WasmModule::InstanceHandle WasmModule::instantiate(std::uint32_t max_memory_kb, std::uint32_t stack_size_bytes) const
{
    WasmEngine::ensure_thread_env();

    const std::uint32_t max_pages = max_memory_kb == 0 ? 0u : std::max<std::uint32_t>(1u, (max_memory_kb + 63u) / 64u);
    InstantiationArgs args{};
    args.default_stack_size = stack_size_bytes;
    args.host_managed_heap_size = 0;
    args.max_memory_pages = max_pages;

    char error_buf[256]{};
    WASMModuleInstanceCommon* inst = nullptr;
    {
        std::lock_guard lock(inst_mutex_);
        inst = wasm_runtime_instantiate_ex(module_, &args, error_buf, sizeof(error_buf));
    }
    if (!inst) {
        throw std::runtime_error(std::format("failed to instantiate wasm module '{}': {}",
                                             label_, error_buf[0] ? error_buf : "unknown error"));
    }

    if (max_memory_kb > 0) {
        if (auto* mem = wasm_runtime_get_default_memory(inst)) {
            const auto cur_bytes = wasm_memory_get_cur_page_count(mem) * wasm_memory_get_bytes_per_page(mem);
            const auto max_bytes = static_cast<std::uint64_t>(max_memory_kb) * 1024ULL;
            if (cur_bytes > max_bytes) {
                {
                    std::lock_guard lock(inst_mutex_);
                    wasm_runtime_deinstantiate(inst);
                }
                throw std::runtime_error(std::format(
                    "wasm module '{}' requires {} KiB initial memory, exceeding max_memory_kb ({} KiB)",
                    label_, cur_bytes / 1024ULL, max_memory_kb));
            }
        }
    }

    WASMExecEnv* exec_env = wasm_runtime_create_exec_env(inst, stack_size_bytes);
    if (!exec_env) {
        {
            std::lock_guard lock(inst_mutex_);
            wasm_runtime_deinstantiate(inst);
        }
        throw std::runtime_error(std::format("failed to create wasm execution environment for '{}'", label_));
    }

    InstanceHandle handle;
    handle.inst = inst;
    handle.exec_env = exec_env;
    handle.owner = shared_from_this();
    return handle;
}

class WasmEngine::Runtime {
public:
    class ThreadEnvGuard {
    public:
        explicit ThreadEnvGuard(std::shared_ptr<Runtime> runtime)
            : runtime_(std::move(runtime))
        {
            if (!wasm_runtime_thread_env_inited()) {
                if (!wasm_runtime_init_thread_env())
                    throw std::runtime_error("failed to initialize WAMR thread environment");
                owned_ = true;
            }
        }

        ~ThreadEnvGuard()
        {
            if (owned_ && wasm_runtime_thread_env_inited())
                wasm_runtime_destroy_thread_env();
        }

        ThreadEnvGuard(const ThreadEnvGuard&) = delete;
        ThreadEnvGuard& operator=(const ThreadEnvGuard&) = delete;

    private:
        std::shared_ptr<Runtime> runtime_;
        bool owned_ = false;
    };

    Runtime();
    ~Runtime();

    WASMModuleCommon* load(std::vector<std::uint8_t>& bytecode, const std::string& label);
    void unload(WASMModuleCommon* module) noexcept;

private:
    std::mutex module_mutex_;
};

WasmEngine::Runtime::Runtime()
{
    RuntimeInitArgs init_args{};
    init_args.mem_alloc_type = Alloc_With_System_Allocator;
    init_args.running_mode = Mode_Interp;
    auto symbols = detail::host_native_symbols();
    init_args.native_module_name = "env";
    init_args.native_symbols = symbols.data();
    init_args.n_native_symbols = static_cast<std::uint32_t>(symbols.size());
    if (!wasm_runtime_full_init(&init_args))
        throw std::runtime_error("failed to initialize WAMR runtime");
    auto wasi_symbols = detail::wasi_native_symbols();
    if (!wasm_runtime_register_natives("wasi_snapshot_preview1", wasi_symbols.data(),
                                       static_cast<std::uint32_t>(wasi_symbols.size()))) {
        wasm_runtime_destroy();
        throw std::runtime_error("failed to register deterministic wasi_snapshot_preview1 stubs");
    }
    wasm_runtime_set_log_level(WASM_LOG_LEVEL_ERROR);
}

WasmEngine::Runtime::~Runtime()
{
    wasm_runtime_destroy();
}

WASMModuleCommon* WasmEngine::Runtime::load(std::vector<std::uint8_t>& bytecode, const std::string& label)
{
    if (!is_wasm_binary(bytecode))
        throw std::runtime_error(std::format("wasm module '{}' missing \\0asm header", label));
    if (bytecode.size() > std::numeric_limits<std::uint32_t>::max())
        throw std::runtime_error(std::format("wasm module '{}' exceeds maximum size", label));

    char error_buf[256]{};
    WASMModuleCommon* module;
    {
        std::lock_guard lock(module_mutex_);
        module = wasm_runtime_load(bytecode.data(), static_cast<std::uint32_t>(bytecode.size()),
                                   error_buf, sizeof(error_buf));
    }
    if (!module)
        throw std::runtime_error(std::format("failed to load wasm module '{}': {}",
                                             label, error_buf[0] ? error_buf : "unknown error"));
    return module;
}

void WasmEngine::Runtime::unload(WASMModuleCommon* module) noexcept
{
    std::lock_guard lock(module_mutex_);
    wasm_runtime_unload(module);
}

WasmEngine::WasmEngine() : runtime_(std::make_shared<Runtime>())
{
}

WasmEngine::~WasmEngine() = default;

WasmEngine& WasmEngine::instance()
{
    static WasmEngine engine;
    return engine;
}

void WasmEngine::ensure_thread_env()
{
    thread_local Runtime::ThreadEnvGuard guard(instance().runtime_);
    static_cast<void>(guard);
}

std::shared_ptr<const WasmModule> WasmEngine::load_file(const std::filesystem::path& path)
{
    const auto key = cache_key_for(path);
    {
        std::lock_guard lock(cache_mutex_);
        if (const auto it = cache_.find(key); it != cache_.end())
            return it->second;
    }

    auto mod = load_bytes(path.string(), read_binary_file(path));

    std::lock_guard lock(cache_mutex_);
    const auto [it, inserted] = cache_.emplace(key, std::move(mod));
    return it->second;
}

std::shared_ptr<const WasmModule> WasmEngine::load_bytes(std::string label, std::vector<std::uint8_t> bytecode)
{
    auto unload = [runtime = runtime_](WasmModule* module) mutable noexcept {
        if (module->module_)
            runtime->unload(module->module_);
        delete module;
        // Weak module references can outlive the deleter invocation.
        runtime.reset();
    };
    std::shared_ptr<WasmModule> module(new WasmModule(std::move(label), std::move(bytecode)), std::move(unload));
    module->module_ = runtime_->load(module->bytecode_, module->label_);
    return module;
}

} // namespace tickforge::wasm
