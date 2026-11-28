#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace tickforge::wasm {

struct RuntimeManifest {
    std::string name;
    std::filesystem::path wasm_path;
    std::vector<std::string> extensions; // lowercase with leading dot, e.g. ".py"
    std::uint32_t default_memory_kb = 8192;
    std::filesystem::path manifest_path; // empty when resolved via <ext>.wasm convention
};

// Returns the directory containing the running executable, or empty if unavailable.
std::filesystem::path executable_dir();

// Returns deduplicated runtime search directories in priority order:
//   1. TICKFORGE_RUNTIMES_DIR (if set and non-empty)
//   2. ./runtimes
//   3. <exe_dir>/runtimes
//   4. any caller-provided extra_dirs
std::vector<std::filesystem::path> runtime_search_dirs(const std::vector<std::filesystem::path>& extra_dirs = {});

// Discovers *.toml runtime manifests and resolves the guest .wasm runtime for `script_path`.
// Falls back to `<dir>/<ext_without_dot>.wasm` when no manifest claims the extension.
// Throws std::runtime_error on malformed manifests, duplicate extension claims, or missing runtimes.
RuntimeManifest resolve_script_runtime(const std::filesystem::path& script_path,
                                       const std::vector<std::filesystem::path>& extra_dirs = {});

} // namespace tickforge::wasm
