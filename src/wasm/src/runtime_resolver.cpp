#include <tickforge/wasm/runtime_resolver.hpp>
#include <tickforge/wasm/wasm_runtime.hpp>
#include <toml.hpp>
#include <algorithm>
#include <cstdlib>
#include <format>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

namespace tickforge::wasm {
namespace {

std::string lower_ascii(std::string_view raw)
{
    std::string out(raw);
    for (char& ch : out)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return out;
}

std::optional<std::string> env_var(const char* name)
{
#ifdef _WIN32
    char* buf = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&buf, &len, name) != 0 || !buf) return std::nullopt;
    std::string val(buf);
    std::free(buf);
    if (val.empty()) return std::nullopt;
    return val;
#else
    const char* val = std::getenv(name);
    if (!val || !*val) return std::nullopt;
    return std::string(val);
#endif
}

std::string norm_key(const std::filesystem::path& dir)
{
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(dir, ec);
    return ec ? dir.lexically_normal().string() : canon.string();
}

RuntimeManifest parse_manifest(const std::filesystem::path& toml_path)
{
    toml::table root;
    try {
        root = toml::parse_file(toml_path.string());
    } catch (const toml::parse_error& err) {
        throw std::runtime_error(std::format("runtime manifest '{}' line {}: {}",
                                             toml_path.string(), err.source().begin.line, err.description()));
    }

    for (const auto& [k, v] : root) {
        static_cast<void>(v);
        const auto key = k.str();
        if (key != "version" && key != "name" && key != "wasm" && key != "extensions" && key != "default_memory_kb") {
            throw std::runtime_error(std::format("runtime manifest '{}': unknown key '{}'",
                                                 toml_path.string(), key));
        }
    }

    const auto version = root["version"].value<std::int64_t>();
    if (!version || *version != 1)
        throw std::runtime_error(std::format("runtime manifest '{}': version must be 1", toml_path.string()));

    const auto name = root["name"].value<std::string>();
    if (!name || name->empty())
        throw std::runtime_error(std::format("runtime manifest '{}': name must be a non-empty string",
                                             toml_path.string()));

    const auto wasm_rel = root["wasm"].value<std::string>();
    if (!wasm_rel || wasm_rel->empty())
        throw std::runtime_error(std::format("runtime manifest '{}': wasm must be a non-empty path",
                                             toml_path.string()));

    const auto* ext_arr = root["extensions"].as_array();
    if (!ext_arr || ext_arr->empty())
        throw std::runtime_error(std::format("runtime manifest '{}': extensions must be a non-empty array",
                                             toml_path.string()));

    std::vector<std::string> extensions;
    for (const auto& elem : *ext_arr) {
        const auto ext = elem.value<std::string>();
        if (!ext || ext->size() < 2 || ext->front() != '.')
            throw std::runtime_error(std::format(
                "runtime manifest '{}': each extension must start with '.' (for example \".py\")",
                toml_path.string()));
        extensions.push_back(lower_ascii(*ext));
    }

    std::uint32_t default_mem_kb = 8192;
    if (const auto* mem_node = root.get("default_memory_kb")) {
        const auto val = mem_node->value<std::int64_t>();
        if (!val || *val <= 0 || *val > 1048576) {
            throw std::runtime_error(std::format(
                "runtime manifest '{}': default_memory_kb must be an integer in 1..1048576",
                toml_path.string()));
        }
        default_mem_kb = static_cast<std::uint32_t>(*val);
    }

    std::filesystem::path wasm_path(*wasm_rel);
    if (wasm_path.is_relative()) wasm_path = toml_path.parent_path() / wasm_path;
    wasm_path = wasm_path.lexically_normal();

    if (!std::filesystem::is_regular_file(wasm_path) || !is_wasm_file(wasm_path)) {
        throw std::runtime_error(std::format(
            "runtime manifest '{}': wasm binary '{}' does not exist or is not a valid WebAssembly module",
            toml_path.string(), wasm_path.string()));
    }

    return RuntimeManifest{*name, std::move(wasm_path), std::move(extensions), default_mem_kb, toml_path};
}

} // namespace

std::filesystem::path executable_dir()
{
#ifdef _WIN32
    wchar_t buf[32768]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0 || len >= std::size(buf)) return {};
    return std::filesystem::path(buf).parent_path();
#elif defined(__APPLE__)
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size == 0) return {};
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) != 0) return {};
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(std::filesystem::path(buf.c_str()), ec);
    return (ec ? std::filesystem::path(buf.c_str()) : canon).parent_path();
#else
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) return {};
    return exe.parent_path();
#endif
}

std::vector<std::filesystem::path> runtime_search_dirs(const std::vector<std::filesystem::path>& extra_dirs)
{
    std::vector<std::filesystem::path> raw;
    if (const auto env_dir = env_var("TICKFORGE_RUNTIMES_DIR"))
        raw.emplace_back(*env_dir);
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    if (!ec) raw.push_back(cwd / "runtimes");
    const auto exe = executable_dir();
    if (!exe.empty()) {
        raw.push_back(exe / "runtimes");
        raw.push_back(exe.parent_path() / "share" / "tickforge" / "runtimes");
    }
    for (const auto& d : extra_dirs) raw.push_back(d);

    std::vector<std::filesystem::path> deduped;
    std::set<std::string> seen;
    for (const auto& d : raw) {
        if (d.empty()) continue;
        const auto key = norm_key(d);
        if (seen.insert(key).second) deduped.push_back(d.lexically_normal());
    }
    return deduped;
}

RuntimeManifest resolve_script_runtime(const std::filesystem::path& script_path,
                                       const std::vector<std::filesystem::path>& extra_dirs)
{
    const auto ext = lower_ascii(script_path.extension().string());
    if (ext.size() < 2) {
        throw std::runtime_error(std::format(
            "script '{}' has no file extension; specify runtime = \"...\" explicitly", script_path.string()));
    }

    const auto dirs = runtime_search_dirs(extra_dirs);
    std::map<std::string, RuntimeManifest> by_ext;

    for (const auto& dir : dirs) {
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec)) continue;

        std::vector<std::filesystem::path> tomls;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (ec) break;
            if (entry.is_regular_file() && lower_ascii(entry.path().extension().string()) == ".toml")
                tomls.push_back(entry.path());
        }
        std::sort(tomls.begin(), tomls.end());

        std::map<std::string, RuntimeManifest> dir_claims;
        for (const auto& toml_path : tomls) {
            auto manifest = parse_manifest(toml_path);
            for (const auto& claimed : manifest.extensions) {
                const auto [it, inserted] = dir_claims.emplace(claimed, manifest);
                if (!inserted) {
                    throw std::runtime_error(std::format(
                        "duplicate runtime manifest claim for extension '{}': '{}' and '{}'",
                        claimed, it->second.manifest_path.string(), toml_path.string()));
                }
            }
        }
        for (const auto& [ext_key, manifest] : dir_claims) by_ext.try_emplace(ext_key, manifest);
    }

    if (const auto it = by_ext.find(ext); it != by_ext.end())
        return it->second;

    // Fallback convention: runtimes/<ext_without_dot>.wasm
    const std::string stem = ext.substr(1);
    for (const auto& dir : dirs) {
        const auto candidate = dir / (stem + ".wasm");
        if (std::filesystem::is_regular_file(candidate) && is_wasm_file(candidate)) {
            return RuntimeManifest{stem, candidate.lexically_normal(), {ext}, 4096, {}};
        }
    }

    throw std::runtime_error(std::format(
        "no guest runtime found for script '{}' (extension '{}'): place a .toml manifest or '{}.wasm' in runtimes/, "
        "set TICKFORGE_RUNTIMES_DIR, or set runtime = \"...\" explicitly",
        script_path.string(), ext, stem));
}

} // namespace tickforge::wasm
