#include <tickforge/scenario/paper_scenario.hpp>
#include <tickforge/core/amounts.hpp>
#include <tickforge/core/replay.hpp>
#include <tickforge/core/units.hpp>
#ifdef TICKFORGE_ENABLE_GUEST_STRATEGIES
#include <tickforge/wasm/runtime_resolver.hpp>
#include <tickforge/wasm/wasm_runtime.hpp>
#endif
#include <toml.hpp>
#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace tickforge::scenario {
namespace {
[[noreturn]] void fail(std::string_view key, std::string_view message)
{
    throw std::runtime_error(std::format("config {}: {}", key, message));
}

// Every value is read as text and converted by the exact unit parsers. TOML floats are
// binary approximations, so decimals must be written as strings ("0.01", "0.1%").
std::string scalar_text(const toml::node& node, std::string_view key)
{
    if (const auto* text = node.as_string()) return text->get();
    if (const auto* number = node.as_integer()) {
        if (number->get() < 0) fail(key, "must not be negative");
        return std::to_string(number->get());
    }
    if (node.is_floating_point())
        fail(key, "write decimal values as strings, for example \"0.01\": TOML floats are inexact");
    fail(key, "expected a string or a nonnegative integer");
}

std::int64_t parse_signed_percent_ppm(std::string_view text)
{
    if (text.empty()) throw std::invalid_argument("empty percentage");
    if (text.front() == '-') return -parse_percent_ppm(text.substr(1));
    if (text.front() == '+') return parse_percent_ppm(text.substr(1));
    return parse_percent_ppm(text);
}

// A table with a fixed set of keys: unknown keys are errors, so a typo cannot silently
// leave a setting at its default.
class Section {
public:
    Section(const toml::table& table, std::string prefix, std::vector<std::string_view> keys)
        : table_(table), prefix_(std::move(prefix))
    {
        for (const auto& [key, node] : table) {
            static_cast<void>(node);
            if (std::find(keys.begin(), keys.end(), key.str()) == keys.end()) fail(path(key.str()), "unknown key");
        }
    }
    std::string path(std::string_view key) const { return prefix_ + std::string(key); }
    bool has(std::string_view key) const { return table_.contains(key); }
    template<class Parse> std::int64_t get(std::string_view key, Parse parse) const
    {
        const auto* node = table_.get(key);
        if (!node) fail(path(key), "is required");
        return convert(key, *node, parse);
    }
    template<class Parse> std::int64_t get_or(std::string_view key, Parse parse, std::string_view fallback) const
    {
        const auto* node = table_.get(key);
        if (!node) return convert(key, toml::value<std::string>(std::string(fallback)), parse);
        return convert(key, *node, parse);
    }
    std::string text(std::string_view key) const
    {
        const auto* node = table_.get(key);
        if (!node || !node->is_string()) fail(path(key), "is required and must be a string");
        return node->as_string()->get();
    }
    std::string text_or(std::string_view key, std::string_view fallback) const
    {
        return has(key) ? text(key) : std::string(fallback);
    }
    // TOML true/false; overrides arrive as the strings "true"/"false".
    bool flag_or(std::string_view key, bool fallback) const
    {
        const auto* node = table_.get(key);
        if (!node) return fallback;
        if (const auto* value = node->as_boolean()) return value->get();
        if (const auto* text = node->as_string(); text && (text->get() == "true" || text->get() == "false"))
            return text->get() == "true";
        fail(path(key), "must be true or false");
    }
private:
    template<class Parse> std::int64_t convert(std::string_view key, const toml::node& node, Parse parse) const
    {
        const auto text = scalar_text(node, path(key));
        try {
            return parse(text);
        } catch (const std::invalid_argument& error) {
            fail(path(key), error.what());
        }
    }
    const toml::table& table_;
    std::string prefix_;
};

std::int64_t whole(std::string_view text) { return parse_decimal(text, 0); }

const toml::table* subtable(const toml::table& root, std::string_view key)
{
    const auto* node = root.get(key);
    if (!node) return nullptr;
    if (!node->is_table()) fail(key, "must be a table, for example [" + std::string(key) + "]");
    return node->as_table();
}

bool valid_name(std::string_view part)
{
    if (part.empty()) return false;
    const char first = part.front();
    if (!((first >= 'a' && first <= 'z') || first == '_')) return false;
    return part.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string_view::npos;
}

bool valid_override_segment(std::string_view part)
{
    if (part.empty()) return false;
    const char first = part.front();
    if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') || first == '_')) return false;
    return part.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string_view::npos;
}

void apply_override(toml::table& root, const std::string& assignment)
{
    const auto equals = assignment.find('=');
    if (equals == std::string::npos || equals == 0) fail(assignment, "override must look like key=value");
    const auto key = assignment.substr(0, equals);
    const auto value = assignment.substr(equals + 1);
    auto* table = &root;
    std::size_t start = 0;
    bool in_asset_map = false;
    for (;;) {
        const auto dot = key.find('.', start);
        const auto part = key.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (!(in_asset_map ? valid_override_segment(part) : valid_name(part)))
            fail(key, "override keys are lowercase names separated by dots");
        if (dot == std::string::npos) {
            const auto* existing = table->get(part);
            if (existing && !existing->is_value()) fail(key, "only single values can be overridden");
            table->insert_or_assign(part, value);
            return;
        }
        auto* node = table->get(part);
        if (table == &root && part == "strategies" && node && node->is_array()) {
            const auto next_start = dot + 1;
            const auto next_dot = key.find('.', next_start);
            if (next_dot == std::string::npos) fail(key, "only values inside tables can be overridden");
            const auto target_id = key.substr(next_start, next_dot - next_start);
            if (!valid_name(target_id)) fail(key, "override keys are lowercase names separated by dots");
            toml::table* matched = nullptr;
            for (auto& elem : *node->as_array()) {
                auto* entry = elem.as_table();
                if (!entry) continue;
                if (const auto id = (*entry)["id"].value<std::string>(); id && *id == target_id) {
                    matched = entry;
                    break;
                }
            }
            if (!matched) fail(key, std::format("unknown strategy id '{}'", target_id));
            table = matched;
            start = next_dot + 1;
            continue;
        }
        in_asset_map = (part == "assets" || part == "costs");
        if (!node) node = &table->insert(part, toml::table{}).first->second;
        if (!node->is_table()) fail(key, "only values inside tables can be overridden");
        table = node->as_table();
        start = dot + 1;
    }
}

std::string normalize_config_symbol(std::string_view raw, std::string_view key)
{
    if (raw.size() < 2 || raw.size() > 20)
        fail(key, "must be an ASCII symbol of 2..20 characters, for example \"BTCUSDT\"");
    std::string out;
    out.reserve(raw.size());
    for (const char ch : raw) {
        if (ch >= 'a' && ch <= 'z') out.push_back(static_cast<char>(ch - 'a' + 'A'));
        else if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) out.push_back(ch);
        else fail(key, "must contain ASCII letters and digits only");
    }
    return out;
}

std::string normalize_asset_name(std::string_view raw, std::string_view key)
{
    if (raw.empty() || raw.size() > 16)
        fail(key, "must be an ASCII asset code of 1..16 characters, for example \"USDT\"");
    std::string out;
    out.reserve(raw.size());
    for (const char ch : raw) {
        if (ch >= 'a' && ch <= 'z') out.push_back(static_cast<char>(ch - 'a' + 'A'));
        else if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) out.push_back(ch);
        else fail(key, "must contain ASCII letters and digits only");
    }
    return out;
}

InstrumentSpec merge_instrument_specs(InstrumentSpec merged, const InstrumentSpec& next,
                                      std::string_view first_path, std::string_view next_path)
{
    if (next.venue != merged.venue || next.symbol != merged.symbol ||
        next.base_asset != merged.base_asset || next.quote_asset != merged.quote_asset ||
        next.price_decimals != merged.price_decimals ||
        next.quantity_decimals != merged.quantity_decimals ||
        next.quote_decimals != merged.quote_decimals) {
        throw std::runtime_error(std::format(
            "session '{}' ({} {}/{}/{}) does not match '{}' ({} {}/{}/{})",
            next_path, next.symbol, next.price_decimals, next.quantity_decimals, next.quote_decimals,
            first_path, merged.symbol, merged.price_decimals, merged.quantity_decimals, merged.quote_decimals));
    }
    merged.price_tick_atoms = std::lcm(merged.price_tick_atoms, next.price_tick_atoms);
    merged.quantity_step_atoms = std::lcm(merged.quantity_step_atoms, next.quantity_step_atoms);
    merged.min_quantity_atoms = std::max(merged.min_quantity_atoms, next.min_quantity_atoms);
    merged.min_notional_quote_atoms = std::max(merged.min_notional_quote_atoms, next.min_notional_quote_atoms);
    merged.market_min_notional = merged.market_min_notional || next.market_min_notional;
    if (next.max_quantity_atoms > 0)
        merged.max_quantity_atoms = merged.max_quantity_atoms == 0 ? next.max_quantity_atoms
                                                                   : std::min(merged.max_quantity_atoms, next.max_quantity_atoms);
    if (next.market_step_atoms > 0)
        merged.market_step_atoms = merged.market_step_atoms == 0 ? next.market_step_atoms
                                                                 : std::lcm(merged.market_step_atoms, next.market_step_atoms);
    if (next.max_market_quantity_atoms > 0)
        merged.max_market_quantity_atoms = merged.max_market_quantity_atoms == 0 ? next.max_market_quantity_atoms
            : std::min(merged.max_market_quantity_atoms, next.max_market_quantity_atoms);
    return merged;
}

execution::RiskLimits parse_risk_table(const toml::table& table, std::string prefix, const InstrumentSpec& spec)
{
    const auto quote_unit = [&](std::string_view t) { return parse_instrument_quote(t, spec); };
    const Section risk(table, std::move(prefix), {"max_loss", "max_drawdown", "max_orders_per_minute"});
    return {
        risk.get_or("max_loss", quote_unit, "0"),
        risk.get_or("max_drawdown", quote_unit, "0"),
        risk.get_or("max_orders_per_minute", whole, "0"),
    };
}

struct PolicyOut {
    std::string& type;
    std::optional<strategy::ThresholdConfig>& threshold;
    std::optional<strategy::MeanReversionConfig>& mean_reversion;
    std::optional<strategy::CrossArbConfig>& cross_arb;
    std::optional<strategy::LeadLagConfig>& lead_lag;
    std::optional<wasm::WasmStrategyConfig>& wasm_strategy;
    std::optional<InstrumentId>& target_instrument;
};

std::filesystem::path resolve_strategy_file(std::string_view raw_path, const std::filesystem::path& config_dir,
                                            std::string_view key)
{
    if (raw_path.empty()) fail(key, "must be a non-empty file path");
    const std::filesystem::path p(raw_path);
    std::error_code ec;
    if (p.is_absolute()) {
        if (std::filesystem::is_regular_file(p, ec)) return p.lexically_normal();
        fail(key, std::format("file '{}' not found", raw_path));
    }
    if (std::filesystem::is_regular_file(p, ec)) return p.lexically_normal();
    if (!config_dir.empty()) {
        const auto rel = (config_dir / p).lexically_normal();
        if (std::filesystem::is_regular_file(rel, ec)) return rel;
    }
    fail(key, std::format("file '{}' not found", raw_path));
}

#ifdef TICKFORGE_ENABLE_GUEST_STRATEGIES
std::vector<std::uint8_t> read_script_bytes(const std::filesystem::path& path, std::string_view key)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) fail(key, std::format("cannot open script '{}'", path.string()));
    const auto end_pos = in.tellg();
    if (end_pos < 0) fail(key, std::format("cannot read script '{}'", path.string()));
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(end_pos));
    in.seekg(0, std::ios::beg);
    if (!bytes.empty() && !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        fail(key, std::format("failed reading script '{}'", path.string()));
    return bytes;
}

std::string wasm_param_text(const toml::node& node, std::string_view key)
{
    if (const auto* text = node.as_string()) return text->get();
    if (const auto* number = node.as_integer()) return std::to_string(number->get());
    if (const auto* flag = node.as_boolean()) return flag->get() ? "true" : "false";
    if (node.is_floating_point())
        fail(key, "write decimal values as strings, for example \"0.01\": TOML floats are inexact");
    fail(key, "expected a string, integer, or boolean");
}

#endif

InstrumentId lookup_instrument(const std::map<std::string, InstrumentId, std::less<>>& by_symbol,
                               std::string_view raw, std::string_view key)
{
    const auto sym = normalize_config_symbol(raw, key);
    const auto it = by_symbol.find(sym);
    if (it == by_symbol.end())
        fail(key, std::format("'{}' is not among session instruments", sym));
    return it->second;
}

void parse_strategy_policy(const toml::table& table, std::string section_name, const std::filesystem::path& config_dir,
                           const execution::PaperConfig& exec_cfg,
                           const std::map<std::string, InstrumentId, std::less<>>& by_symbol,
                           std::string_view home_asset,
                           std::initializer_list<std::string_view> extra_keys, PolicyOut out)
{
    const bool multi = exec_cfg.instrument_count() > 1;
    const auto prefix = section_name + ".";
    const bool has_type = table.contains("type");
    const bool has_file = table.contains("file");
    const bool has_wasm = table.contains("wasm");
    const bool has_script = table.contains("script");
    const int mode_count = (has_type ? 1 : 0) + (has_file ? 1 : 0) + (has_wasm ? 1 : 0) + (has_script ? 1 : 0);
    if (mode_count == 0)
        fail(section_name, "must specify one of 'type', 'file', 'wasm', or 'script'");
    if (mode_count > 1)
        fail(section_name, "specify only one of 'type', 'file', 'wasm', or 'script'");

    if (!has_type) {
#ifndef TICKFORGE_ENABLE_GUEST_STRATEGIES
        static_cast<void>(config_dir);
        fail(section_name, "this build supports built-in strategies only");
#else
        if (const auto* inst_node = table.get("instrument")) {
            if (!inst_node->is_string()) fail(prefix + "instrument", "must be a string");
            if (multi) {
                out.target_instrument = lookup_instrument(by_symbol, inst_node->as_string()->get(), prefix + "instrument");
            } else {
                const auto sym = normalize_config_symbol(inst_node->as_string()->get(), prefix + "instrument");
                if (sym != exec_cfg.instrument.symbol)
                    fail(prefix + "instrument", std::format("'{}' does not match session instrument '{}'",
                                                           sym, exec_cfg.instrument.symbol));
            }
        }

        std::optional<std::uint32_t> max_memory_kb;
        if (const auto* mem_node = table.get("max_memory_kb")) {
            const auto* num = mem_node->as_integer();
            if (!num || num->get() <= 0 || num->get() > 1048576)
                fail(prefix + "max_memory_kb", "must be an integer in 1..1048576");
            max_memory_kb = static_cast<std::uint32_t>(num->get());
        }

        const auto string_value = [&](std::string_view key) {
            const auto* node = table.get(key);
            if (!node || !node->is_string()) fail(prefix + std::string(key), "must be a string");
            return node->as_string()->get();
        };

        std::filesystem::path wasm_path;
        std::vector<std::uint8_t> script_bytes;
        std::string display_name;
        std::uint32_t default_mem_kb = 4096;

        if (has_wasm) {
            if (table.contains("runtime"))
                fail(prefix + "runtime", "cannot be used together with 'wasm'");
            wasm_path = resolve_strategy_file(string_value("wasm"), config_dir, prefix + "wasm");
            if (!wasm::is_wasm_file(wasm_path))
                fail(prefix + "wasm", "file is not a valid WebAssembly binary (missing \\0asm header)");
            out.type = "wasm";
            display_name = wasm_path.filename().string();
        } else {
            const std::string_view src_key = has_file ? "file" : "script";
            const auto src_path = resolve_strategy_file(string_value(src_key), config_dir, prefix + std::string(src_key));
            if (has_file && wasm::is_wasm_file(src_path)) {
                if (table.contains("runtime"))
                    fail(prefix + "runtime", "cannot specify 'runtime' for a compiled WebAssembly binary");
                wasm_path = src_path;
                out.type = "wasm";
                display_name = src_path.filename().string();
            } else {
                script_bytes = read_script_bytes(src_path, prefix + std::string(src_key));
                display_name = src_path.filename().string();
                if (table.contains("runtime")) {
                    wasm_path = resolve_strategy_file(string_value("runtime"), config_dir, prefix + "runtime");
                    if (!wasm::is_wasm_file(wasm_path))
                        fail(prefix + "runtime", "file is not a valid WebAssembly binary (missing \\0asm header)");
                    out.type = wasm_path.stem().string();
                    default_mem_kb = 8192;
                } else {
                    std::vector<std::filesystem::path> extra_dirs;
                    if (!config_dir.empty()) extra_dirs.push_back(config_dir / "runtimes");
                    try {
                        const auto manifest = wasm::resolve_script_runtime(src_path, extra_dirs);
                        wasm_path = manifest.wasm_path;
                        out.type = manifest.name;
                        default_mem_kb = manifest.default_memory_kb;
                    } catch (const std::exception& e) {
                        fail(prefix + std::string(src_key), e.what());
                    }
                }
            }
        }

        if (out.type == "wasm" && !max_memory_kb) {
            try {
                const auto mod = wasm::WasmEngine::instance().load_file(wasm_path);
                if (mod->has_export("_initialize")) default_mem_kb = 32768;
            } catch (const std::exception&) {
                // Module load errors are reported by the WasmStrategy probe below.
            }
        }

        std::map<std::string, std::string, std::less<>> params;
        for (const auto& [k, v] : table) {
            const auto key = k.str();
            if (key == "type" || key == "file" || key == "wasm" || key == "script" || key == "runtime" ||
                key == "max_memory_kb" || key == "instrument" ||
                std::find(extra_keys.begin(), extra_keys.end(), key) != extra_keys.end())
                continue;
            params.emplace(std::string(key), wasm_param_text(v, prefix + std::string(key)));
        }

        wasm::WasmStrategyConfig wcfg;
        wcfg.display_name = std::move(display_name);
        wcfg.wasm_path = std::move(wasm_path);
        wcfg.script_bytes = std::move(script_bytes);
        wcfg.params = std::move(params);
        wcfg.instruments = multi ? exec_cfg.instruments : std::vector<InstrumentSpec>{exec_cfg.instrument};
        wcfg.quantity_steps_atoms.reserve(wcfg.instruments.size());
        for (std::size_t i = 0; i < wcfg.instruments.size(); ++i)
            wcfg.quantity_steps_atoms.push_back(exec_cfg.step_atoms_for(static_cast<InstrumentId>(i)));
        if (!home_asset.empty()) {
            for (const auto& inst : wcfg.instruments) {
                if (inst.quote_asset == home_asset) { wcfg.home_decimals = inst.quote_decimals; break; }
                if (inst.base_asset == home_asset) { wcfg.home_decimals = inst.quantity_decimals; break; }
            }
        }
        wcfg.target_instrument = out.target_instrument;
        wcfg.fee_ppm = exec_cfg.fee_ppm;
        wcfg.maker_fee_ppm = exec_cfg.maker_fee_ppm;
        wcfg.max_memory_kb = max_memory_kb.value_or(default_mem_kb);

        try {
            wasm::WasmStrategy probe(wcfg);
            const auto unread = probe.unread_params();
            if (!unread.empty()) {
                fail(prefix + unread.front(),
                     std::format("unknown key '{}' not read by strategy", unread.front()));
            }
        } catch (const std::runtime_error& e) {
            const std::string_view msg(e.what());
            if (msg.rfind("config ", 0) == 0) throw;
            fail(section_name, msg);
        }

        out.wasm_strategy = std::move(wcfg);
        return;
#endif
    }

    const auto* type_node = table.get("type");
    const std::string type_name = (type_node && type_node->is_string()) ? type_node->as_string()->get() : "";
    std::vector<std::string_view> allowed(extra_keys);

    if (type_name == "cross_arb") {
        if (!multi || exec_cfg.instrument_count() < 3)
            fail(prefix + "type", "cross_arb requires a session with at least 3 instruments");
        for (const auto k : {"type", "anchor", "target", "cross", "trade_quote", "min_edge", "cooldown"})
            allowed.push_back(k);
        const Section section(table, prefix, std::move(allowed));
        out.type = type_name;
        const auto anchor_id = lookup_instrument(by_symbol, section.text("anchor"), prefix + "anchor");
        const auto target_id = lookup_instrument(by_symbol, section.text("target"), prefix + "target");
        const auto cross_id = lookup_instrument(by_symbol, section.text("cross"), prefix + "cross");
        const auto& anchor_spec = exec_cfg.instrument_at(anchor_id);
        if (!home_asset.empty() && anchor_spec.quote_asset != home_asset)
            fail(prefix + "anchor", std::format("quote asset '{}' must match account home asset '{}'",
                anchor_spec.quote_asset, home_asset));
        const auto quote_unit = [&](std::string_view t) { return parse_instrument_quote(t, anchor_spec); };
        out.cross_arb = strategy::CrossArbConfig{
            anchor_id, target_id, cross_id,
            anchor_spec, exec_cfg.instrument_at(target_id), exec_cfg.instrument_at(cross_id),
            section.get("trade_quote", quote_unit),
            section.get("min_edge", parse_signed_percent_ppm),
            exec_cfg.fee_ppm,
            section.get_or("cooldown", parse_duration_ns, "0s"),
        };
        try {
            strategy::validate_config(*out.cross_arb);
        } catch (const std::runtime_error& error) {
            fail(section_name, error.what());
        }
        return;
    }

    if (type_name == "lead_lag") {
        if (!multi || exec_cfg.instrument_count() < 2)
            fail(prefix + "type", "lead_lag requires a session with at least 2 instruments");
        for (const auto k : {"type", "leader", "follower", "window", "signal", "lag", "take_profit",
                             "quantity", "buy_budget", "stop_loss", "cooldown", "max_hold", "max_gap"})
            allowed.push_back(k);
        const Section section(table, prefix, std::move(allowed));
        out.type = type_name;
        const auto leader_id = lookup_instrument(by_symbol, section.text("leader"), prefix + "leader");
        const auto follower_id = lookup_instrument(by_symbol, section.text("follower"), prefix + "follower");
        const auto& leader_spec = exec_cfg.instrument_at(leader_id);
        const auto& follower_spec = exec_cfg.instrument_at(follower_id);
        const auto qty_unit = [&](std::string_view t) { return parse_instrument_quantity(t, follower_spec); };
        const auto quote_unit = [&](std::string_view t) { return parse_instrument_quote(t, follower_spec); };
        out.lead_lag = strategy::LeadLagConfig{
            leader_id, follower_id, leader_spec, follower_spec,
            section.get("window", parse_duration_ns),
            section.get("signal", parse_percent_ppm),
            section.get_or("lag", parse_percent_ppm, "0%"),
            section.get("take_profit", parse_percent_ppm),
            section.get("quantity", qty_unit),
            section.get("buy_budget", quote_unit),
            exec_cfg.fee_ppm,
            section.get_or("stop_loss", parse_percent_ppm, "0%"),
            section.get_or("cooldown", parse_duration_ns, "0s"),
            section.get_or("max_hold", parse_duration_ns, "0s"),
            section.get_or("max_gap", parse_duration_ns, "10s"),
        };
        try {
            strategy::validate_config(*out.lead_lag);
        } catch (const std::runtime_error& error) {
            fail(section_name, error.what());
        }
        return;
    }

    InstrumentId target_id = 0;
    if (multi) {
        allowed.push_back("instrument");
        const auto* inst_node = table.get("instrument");
        if (!inst_node || !inst_node->is_string())
            fail(prefix + "instrument", "is required for single-pair strategies in a multi-instrument session");
        target_id = lookup_instrument(by_symbol, inst_node->as_string()->get(), prefix + "instrument");
        out.target_instrument = target_id;
    }
    const auto& spec = multi ? exec_cfg.instrument_at(target_id) : exec_cfg.instrument;
    const auto step_atoms = multi ? exec_cfg.step_atoms_for(target_id) : exec_cfg.quantity_step_atoms;
    const auto price_unit = [&](std::string_view t) { return parse_instrument_price(t, spec); };
    const auto qty_unit = [&](std::string_view t) { return parse_instrument_quantity(t, spec); };
    const auto quote_unit = [&](std::string_view t) { return parse_instrument_quote(t, spec); };

    if (type_name == "mean_reversion" || type_name == "mean_reversion_maker") {
        const bool maker = type_name == "mean_reversion_maker";
        for (const auto k : {"type", "window", "entry_below", "take_profit", "quantity",
                             "buy_budget", "stop_loss", "cooldown", "max_gap"})
            allowed.push_back(k);
        if (maker) allowed.push_back("reprice");
        const Section section(table, prefix, std::move(allowed));
        out.type = type_name;
        out.mean_reversion = strategy::MeanReversionConfig{section.get("window", parse_duration_ns),
            section.get("entry_below", parse_percent_ppm), section.get("take_profit", parse_percent_ppm),
            section.get("quantity", qty_unit), section.get("buy_budget", quote_unit),
            step_atoms, exec_cfg.fee_ppm,
            section.get_or("stop_loss", parse_percent_ppm, "0%"), section.get_or("cooldown", parse_duration_ns, "0s"),
            section.get_or("max_gap", parse_duration_ns, "10s"), exec_cfg.maker_fee_ppm,
            maker ? section.get_or("reprice", parse_percent_ppm, "0.05%") : 0, spec};
        try {
            strategy::validate_config(*out.mean_reversion);
        } catch (const std::runtime_error& error) {
            fail(section_name, error.what());
        }
        return;
    }

    for (const auto k : {"type", "buy_below", "sell_above", "quantity", "buy_budget", "stop_loss", "cooldown"})
        allowed.push_back(k);
    const Section section(table, prefix, std::move(allowed));
    out.type = section.text("type");
    if (out.type != "threshold" && out.type != "threshold_maker")
        fail(prefix + "type", "must be \"threshold\", \"threshold_maker\", \"mean_reversion\", "
                              "\"mean_reversion_maker\", \"cross_arb\", or \"lead_lag\"");
    out.threshold = strategy::ThresholdConfig{section.get("buy_below", price_unit),
        section.get("sell_above", price_unit), section.get("quantity", qty_unit),
        section.get("buy_budget", quote_unit), step_atoms, exec_cfg.fee_ppm,
        section.get_or("stop_loss", parse_percent_ppm, "0%"), section.get_or("cooldown", parse_duration_ns, "0s"),
        exec_cfg.maker_fee_ppm, spec};
    try {
        strategy::validate_config(*out.threshold);
    } catch (const std::runtime_error& error) {
        fail(section_name, error.what());
    }
}

std::map<std::string, accounting::InitialAsset, std::less<>> parse_multi_allocation(
    const toml::table& table, std::string_view section_name, std::string_view home_asset,
    const std::map<std::string, int, std::less<>>& asset_decimals)
{
    const auto prefix = std::string(section_name) + ".";
    const bool has_quote = table.contains("quote");
    const bool has_usdt = table.contains("usdt");
    if (has_quote && has_usdt) fail(prefix + "quote", "use either quote or usdt, not both");
    if (!has_quote && !has_usdt && !table.contains("assets"))
        fail(prefix + "quote", "quote (or assets) is required");

    const int home_dec = asset_decimals.at(std::string(home_asset));
    std::map<std::string, accounting::InitialAsset, std::less<>> out;
    if (has_quote || has_usdt) {
        const std::string_view qk = has_quote ? "quote" : "usdt";
        const auto txt = scalar_text(*table.get(qk), prefix + std::string(qk));
        try {
            out[std::string(home_asset)].total = parse_decimal(txt, home_dec);
        } catch (const std::invalid_argument& e) {
            fail(prefix + std::string(qk), e.what());
        }
    }
    if (const auto* assets_node = table.get("assets")) {
        if (!assets_node->is_table()) fail(prefix + "assets", "must be a table");
        for (const auto& [k, v] : *assets_node->as_table()) {
            const auto asset = normalize_asset_name(k.str(), prefix + "assets." + std::string(k.str()));
            const auto dec_it = asset_decimals.find(asset);
            if (dec_it == asset_decimals.end())
                fail(prefix + "assets." + asset, "asset is not traded in session instruments");
            if (asset == home_asset && (has_quote || has_usdt))
                fail(prefix + "assets." + asset, "home asset balance is already set via quote/usdt");
            const auto txt = scalar_text(v, prefix + "assets." + asset);
            try {
                out[asset].total = parse_decimal(txt, dec_it->second);
            } catch (const std::invalid_argument& e) {
                fail(prefix + "assets." + asset, e.what());
            }
        }
    }
    std::set<std::string> explicit_costs;
    if (const auto* costs_node = table.get("costs")) {
        if (!costs_node->is_table()) fail(prefix + "costs", "must be a table");
        for (const auto& [k, v] : *costs_node->as_table()) {
            const auto asset = normalize_asset_name(k.str(), prefix + "costs." + std::string(k.str()));
            if (asset == home_asset) fail(prefix + "costs." + asset, "home asset must not specify a cost basis");
            if (!asset_decimals.contains(asset))
                fail(prefix + "costs." + asset, "asset is not traded in session instruments");
            const auto txt = scalar_text(v, prefix + "costs." + asset);
            try {
                out[asset].cost_basis_home = parse_decimal(txt, home_dec);
            } catch (const std::invalid_argument& e) {
                fail(prefix + "costs." + asset, e.what());
            }
            explicit_costs.insert(asset);
        }
    }
    for (const auto& [asset, init] : out) {
        if (asset == home_asset) continue;
        if (init.total > 0 && !explicit_costs.contains(asset))
            fail(std::format("{}costs.{}", prefix, asset), std::format("is required with initial {}", asset));
        if (init.total == 0 && init.cost_basis_home != 0)
            fail(std::format("{}costs.{}", prefix, asset), std::format("requires initial {}", asset));
    }
    return out;
}

toml::table read_config(std::string_view path, const std::vector<std::string>& overrides)
{
    toml::table root;
    try {
        root = toml::parse_file(path);
    } catch (const toml::parse_error& error) {
        const auto& where = error.source().begin;
        throw std::runtime_error(std::format("config '{}' line {}, column {}: {}", path, where.line, where.column,
                                             error.description()));
    }
    for (const auto& assignment : overrides) apply_override(root, assignment);
    return root;
}
} // namespace

std::vector<std::string> PaperScenario::symbols() const
{
    if (config.instruments.empty()) return {config.instrument.symbol};
    std::vector<std::string> out;
    out.reserve(config.instruments.size());
    for (const auto& s : config.instruments) out.push_back(s.symbol);
    return out;
}

InstrumentSpec PaperScenario::home_spec() const
{
    if (home_asset.empty()) return config.instrument;
    InstrumentSpec s = config.instrument;
    s.quote_asset = home_asset;
    for (const auto& inst : config.instruments) {
        if (inst.quote_asset == home_asset) { s.quote_decimals = inst.quote_decimals; break; }
        if (inst.base_asset == home_asset) { s.quote_decimals = inst.quantity_decimals; break; }
    }
    return s;
}

std::vector<std::string> peek_config_instruments(std::string_view path, const std::vector<std::string>& overrides,
                                                 bool* out_has_strategy)
{
    const auto root = read_config(path, overrides);
    if (out_has_strategy) *out_has_strategy = root.contains("strategy") || root.contains("strategies");
    const auto* single = root.get("instrument");
    const auto* multi = root.get("instruments");
    if (single && multi) fail("instruments", "use either instrument or instruments, not both");
    if (single) {
        if (!single->is_string()) fail("instrument", "must be a string");
        return {normalize_config_symbol(single->as_string()->get(), "instrument")};
    }
    if (!multi) return {};
    if (!multi->is_array() || multi->as_array()->empty())
        fail("instruments", "must be a non-empty array of symbol strings");
    std::vector<std::string> out;
    std::set<std::string> seen;
    std::size_t idx = 0;
    for (const auto& elem : *multi->as_array()) {
        const auto key = std::format("instruments[{}]", idx++);
        if (!elem.is_string()) fail(key, "must be a symbol string");
        const auto sym = normalize_config_symbol(elem.as_string()->get(), key);
        if (!seen.insert(sym).second) fail(key, std::format("duplicate symbol '{}'", sym));
        out.push_back(sym);
    }
    return out;
}

std::optional<std::string> peek_config_instrument(std::string_view path, const std::vector<std::string>& overrides,
                                                  bool* out_has_strategy)
{
    const auto syms = peek_config_instruments(path, overrides, out_has_strategy);
    if (syms.empty()) return std::nullopt;
    if (syms.size() > 1) fail("instruments", "multiple instruments require a multi-symbol command path");
    return syms.front();
}

std::vector<InstrumentSpec> read_session_instruments(std::string_view session_path)
{
    const auto meta = read_session_metadata_file(session_path);
    if (meta.instruments.empty())
        throw std::runtime_error(std::format("session '{}' declares no instruments", session_path));
    return meta.instruments;
}

InstrumentSpec read_single_session_instrument(std::string_view session_path)
{
    const auto insts = read_session_instruments(session_path);
    if (insts.size() != 1)
        throw std::runtime_error(std::format("session '{}' declares {} instruments; expected 1",
                                             session_path, insts.size()));
    return insts.front();
}

std::vector<InstrumentSpec> read_common_session_instruments(const std::vector<std::string>& session_paths)
{
    if (session_paths.empty()) return {btcusdt_legacy_spec()};
    auto merged = read_session_instruments(session_paths.front());
    for (std::size_t i = 1; i < session_paths.size(); ++i) {
        const auto next = read_session_instruments(session_paths[i]);
        if (next.size() != merged.size())
            throw std::runtime_error(std::format(
                "session '{}' ({} instruments) does not match '{}' ({} instruments)",
                session_paths[i], next.size(), session_paths.front(), merged.size()));
        for (std::size_t k = 0; k < merged.size(); ++k)
            merged[k] = merge_instrument_specs(merged[k], next[k], session_paths.front(), session_paths[i]);
    }
    return merged;
}

InstrumentSpec read_common_session_instrument(const std::vector<std::string>& session_paths)
{
    const auto merged = read_common_session_instruments(session_paths);
    if (merged.size() != 1)
        throw std::runtime_error(std::format("sessions declare {} instruments; expected 1", merged.size()));
    return merged.front();
}

std::string effective_config_text(std::string_view path, const std::vector<std::string>& overrides,
                                  const InstrumentSpec& session_instrument)
{
    return effective_config_text(path, overrides, std::vector<InstrumentSpec>{session_instrument});
}

std::string effective_config_text(std::string_view path, const std::vector<std::string>& overrides,
                                  const std::vector<InstrumentSpec>& session_instruments)
{
    load_paper_scenario(path, overrides, session_instruments); // the same validation as a run
    auto root = read_config(path, overrides);
    const auto config_dir = std::filesystem::path(path).parent_path();
    const auto absolutize_paths = [&](toml::table& tbl, std::string_view prefix) {
        for (const auto key : {"file", "wasm", "script", "runtime"}) {
            if (const auto* node = tbl.get(key)) {
                if (node->is_string()) {
                    const auto resolved = resolve_strategy_file(
                        node->as_string()->get(), config_dir, std::string(prefix) + key);
                    tbl.insert_or_assign(key,
                        std::filesystem::absolute(resolved).lexically_normal().generic_string());
                }
            }
        }
    };
    if (auto* st = root["strategy"].as_table()) absolutize_paths(*st, "strategy.");
    if (auto* arr = root["strategies"].as_array()) {
        std::size_t idx = 0;
        for (auto& elem : *arr) {
            if (auto* st = elem.as_table())
                absolutize_paths(*st, std::format("strategies[{}].", idx));
            ++idx;
        }
    }
    std::ostringstream text;
    text << root << '\n';
    return text.str();
}

PaperScenario load_paper_scenario(std::string_view path, const std::vector<std::string>& overrides,
                                  const InstrumentSpec& session_instrument)
{
    return load_paper_scenario(path, overrides, std::vector<InstrumentSpec>{session_instrument});
}

PaperScenario load_paper_scenario(std::string_view path, const std::vector<std::string>& overrides,
                                  const std::vector<InstrumentSpec>& session_instruments)
{
    if (session_instruments.empty()) throw std::invalid_argument("at least one session instrument is required");
    std::map<std::string, InstrumentId, std::less<>> by_symbol;
    std::map<std::string, int, std::less<>> asset_decimals;
    for (std::size_t i = 0; i < session_instruments.size(); ++i) {
        const auto& s = session_instruments[i];
        validate_instrument(s);
        if (!by_symbol.emplace(s.symbol, static_cast<InstrumentId>(i)).second)
            throw std::invalid_argument("duplicate symbol in session instruments");
        const auto set_dec = [&](const std::string& asset, int dec) {
            const auto [it, ok] = asset_decimals.emplace(asset, dec);
            if (!ok && it->second != dec)
                throw std::invalid_argument("conflicting asset decimals across session instruments");
        };
        set_dec(s.base_asset, s.quantity_decimals);
        set_dec(s.quote_asset, s.quote_decimals);
    }

    const bool multi = session_instruments.size() > 1;
    const auto& primary = session_instruments.front();
    const auto root = read_config(path, overrides);

    PaperScenario result{};
    result.overrides = overrides;
    result.config.instrument = primary;
    if (multi) result.config.instruments = session_instruments;

    const Section top(root, "", {"version", "instrument", "instruments", "account", "execution", "risk",
                                 "strategy", "strategies", "orders", "cancels"});
    if (top.get("version", whole) != 1) fail("version", "only version 1 is supported");
    if (top.has("instrument") && top.has("instruments"))
        fail("instruments", "use either instrument or instruments, not both");
    if (top.has("instrument")) {
        const auto inst = normalize_config_symbol(top.text("instrument"), "instrument");
        if (multi || inst != primary.symbol)
            fail("instrument", std::format("'{}' does not match session instrument '{}'", inst, primary.symbol));
    }
    if (top.has("instruments")) {
        const auto* arr = root.get("instruments")->as_array();
        if (!arr || arr->empty()) fail("instruments", "must be a non-empty array of symbol strings");
        std::vector<std::string> cfg_syms;
        std::size_t idx = 0;
        for (const auto& elem : *arr) {
            const auto k = std::format("instruments[{}]", idx++);
            if (!elem.is_string()) fail(k, "must be a symbol string");
            cfg_syms.push_back(normalize_config_symbol(elem.as_string()->get(), k));
        }
        std::vector<std::string> sess_syms;
        for (const auto& s : session_instruments) sess_syms.push_back(s.symbol);
        if (cfg_syms != sess_syms) {
            std::string a, b;
            for (const auto& x : cfg_syms) a += (a.empty() ? "" : ",") + x;
            for (const auto& x : sess_syms) b += (b.empty() ? "" : ",") + x;
            fail("instruments", std::format("[{}] does not match session instruments [{}]", a, b));
        }
    }

    const auto* account_table = subtable(root, "account");
    if (!account_table) fail("account", "section is required");

    bool generic_quote = false;
    bool generic_base = false;
    if (multi) {
        const Section account(*account_table, "account.", {"home", "usdt", "quote", "assets", "costs"});
        result.home_asset = account.has("home") ? normalize_asset_name(account.text("home"), "account.home")
                                                : primary.quote_asset;
        if (!asset_decimals.contains(result.home_asset))
            fail("account.home", std::format("'{}' is not traded in session instruments", result.home_asset));
        result.initial_assets = parse_multi_allocation(*account_table, "account", result.home_asset, asset_decimals);
        result.initial_quote_atoms = result.initial_assets[result.home_asset].total;
        for (const auto& [asset, init] : result.initial_assets)
            if (asset != result.home_asset)
                result.initial_base_cost_atoms = amount_add(result.initial_base_cost_atoms, init.cost_basis_home);
    } else {
        const auto quote_unit = [&](std::string_view t) { return parse_instrument_quote(t, primary); };
        const auto qty_unit = [&](std::string_view t) { return parse_instrument_quantity(t, primary); };
        const Section account(*account_table, "account.", {"usdt", "btc", "btc_cost", "quote", "base", "base_cost"});
        if (account.has("quote") && account.has("usdt")) fail("account.quote", "use either quote or usdt, not both");
        if (account.has("base") && account.has("btc")) fail("account.base", "use either base or btc, not both");
        if (account.has("base_cost") && account.has("btc_cost")) fail("account.base_cost", "use either base_cost or btc_cost, not both");

        generic_quote = account.has("quote");
        generic_base = account.has("base") || account.has("base_cost");
        result.initial_quote_atoms = account.get(generic_quote ? "quote" : "usdt", quote_unit);
        result.initial_base_atoms = account.get_or(account.has("base") ? "base" : "btc", qty_unit, "0");
        const std::string_view cost_key = generic_base ? "base_cost" : "btc_cost";
        const std::string base_label = generic_base ? primary.base_asset : std::string("BTC");
        if (result.initial_base_atoms > 0 && !account.has(cost_key))
            fail(std::format("account.{}", cost_key), std::format("is required with initial {}", base_label));
        result.initial_base_cost_atoms = account.get_or(cost_key, quote_unit, "0");
        if (result.initial_base_atoms == 0 && result.initial_base_cost_atoms != 0)
            fail(std::format("account.{}", cost_key), std::format("requires initial {}", base_label));
    }

    const auto qty0_unit = [&](std::string_view t) { return parse_instrument_quantity(t, primary); };
    const auto* execution_table = subtable(root, "execution");
    if (!execution_table) fail("execution", "section is required");
    const Section execution(*execution_table, "execution.", {"fee", "quantity_step", "max_order", "max_position",
        "stale_after", "order_latency", "report_latency", "maker_fee", "queue_model", "stp"});
    result.config.fee_ppm = execution.get("fee", parse_percent_ppm);
    result.config.maker_fee_ppm = execution.has("maker_fee") ? execution.get("maker_fee", parse_percent_ppm)
                                                              : result.config.fee_ppm;
    const auto queue_model = execution.text_or("queue_model", "conservative");
    if (queue_model == "conservative") result.config.queue_model = execution::QueueModel::conservative;
    else if (queue_model == "proportional") result.config.queue_model = execution::QueueModel::proportional;
    else if (queue_model == "trade_through") result.config.queue_model = execution::QueueModel::trade_through;
    else fail("execution.queue_model", "must be \"conservative\", \"proportional\", or \"trade_through\"");
    const auto stp = execution.text_or("stp", "cancel_taker");
    if (stp == "cancel_taker") result.config.stp = execution::SelfTradePrevention::cancel_taker;
    else if (stp == "cancel_maker") result.config.stp = execution::SelfTradePrevention::cancel_maker;
    else if (stp == "cancel_both") result.config.stp = execution::SelfTradePrevention::cancel_both;
    else fail("execution.stp", "must be \"cancel_taker\", \"cancel_maker\", or \"cancel_both\"");
    // These limits are counted in one instrument's quantity units and are only enforced for
    // a single instrument; with several, accepting them would promise a check that never runs.
    if (multi)
        for (const auto* key : {"max_order", "max_position", "quantity_step"})
            if (execution.has(key))
                fail(std::string("execution.") + key,
                     "applies to single-instrument sessions only; with several instruments the venue "
                     "filters apply, and a strategy's max_position limits its own holdings");
    result.config.quantity_step_atoms = execution.has("quantity_step")
        ? execution.get("quantity_step", qty0_unit)
        : primary.quantity_step_atoms;
    const std::int64_t multi_default_limit = std::max<std::int64_t>(primary.max_quantity_atoms, 1000000000000LL);
    result.config.max_order_quantity_atoms = (!multi || execution.has("max_order"))
        ? execution.get("max_order", qty0_unit) : multi_default_limit;
    result.config.max_position_quantity_atoms = (!multi || execution.has("max_position"))
        ? execution.get("max_position", qty0_unit) : multi_default_limit;
    result.config.stale_after_ns = execution.get("stale_after", parse_duration_ns);
    result.config.order_latency_ns = execution.get_or("order_latency", parse_duration_ns, "0s");
    result.config.report_latency_ns = execution.get_or("report_latency", parse_duration_ns, "0s");
    if (result.config.quantity_step_atoms > 0 &&
        result.config.quantity_step_atoms % primary.quantity_step_atoms != 0) {
        fail("execution.quantity_step", "must be a multiple of the venue quantity step");
    }
    try {
        execution::validate_config(result.config);
    } catch (const std::invalid_argument&) {
        fail("execution", "fee must be at most 100% and the step and limits must be positive");
    }

    const auto risk_spec = result.home_spec();
    if (const auto* risk_table = subtable(root, "risk"))
        result.risk = parse_risk_table(*risk_table, "risk.", risk_spec);

    const auto* strategy_table = subtable(root, "strategy");
    const auto* strategies_node = root.get("strategies");
    const auto* orders = root.get("orders");
    const auto* cancels = root.get("cancels");
    if (strategy_table && strategies_node) fail("strategies", "use either [strategy] or [[strategies]], not both");
    if (strategy_table && (orders || cancels)) fail("strategy", "use either [strategy] or [[orders]], not both");
    if (strategies_node && (orders || cancels)) fail("strategies", "use either [[strategies]] or [[orders]], not both");

    const auto config_dir = std::filesystem::path(path).parent_path();
    if (strategy_table) {
        parse_strategy_policy(*strategy_table, "strategy", config_dir, result.config, by_symbol, result.home_asset, {},
                              {result.strategy_type, result.strategy, result.mean_reversion,
                               result.cross_arb, result.lead_lag, result.wasm_strategy, result.strategy_instrument});
    } else if (strategies_node) {
        if (!strategies_node->is_array_of_tables() || strategies_node->as_array()->empty())
            fail("strategies", "must be one or more [[strategies]] tables");
        std::set<std::string> seen_ids;
        std::int64_t sum_quote = 0, sum_base = 0, sum_cost = 0;
        std::map<std::string, accounting::InitialAsset, std::less<>> sum_assets;
        std::size_t index = 0;
        for (const auto& item : *strategies_node->as_array()) {
            const auto& entry_table = *item.as_table();
            const auto raw_label = std::format("strategies[{}]", index++);
            const auto* id_node = entry_table.get("id");
            if (!id_node || !id_node->is_string() || id_node->as_string()->get().empty())
                fail(raw_label + ".id", "is required and must be a non-empty string");
            StrategyEntry entry{};
            entry.id = id_node->as_string()->get();
            const auto section_name = "strategies." + entry.id;
            if (!valid_name(entry.id) || entry.id == "script")
                fail(section_name + ".id", "must be a lowercase identifier (letters, digits, '_') and not 'script'");
            if (!seen_ids.insert(entry.id).second)
                fail(section_name + ".id", std::format("strategy id '{}' is defined twice", entry.id));

            if (multi) {
                parse_strategy_policy(entry_table, section_name, config_dir, result.config, by_symbol, result.home_asset,
                                      {"id", "usdt", "quote", "assets", "costs", "max_position", "risk"},
                                      {entry.strategy_type, entry.strategy, entry.mean_reversion,
                                       entry.cross_arb, entry.lead_lag, entry.wasm_strategy, entry.target_instrument});
                entry.initial_assets = parse_multi_allocation(entry_table, section_name, result.home_asset, asset_decimals);
                entry.initial_quote_atoms = entry.initial_assets[result.home_asset].total;
                for (const auto& [asset, init] : entry.initial_assets) {
                    auto& dst = sum_assets[asset];
                    dst.total = amount_add(dst.total, init.total);
                    dst.cost_basis_home = amount_add(dst.cost_basis_home, init.cost_basis_home);
                }
                if (entry_table.contains("max_position")) {
                    const auto& target_spec = entry.target_instrument ? result.config.instrument_at(*entry.target_instrument)
                        : entry.lead_lag ? entry.lead_lag->follower_spec : primary;
                    std::vector<std::string_view> all_keys;
                    for (const auto& [k, v] : entry_table) { static_cast<void>(v); all_keys.push_back(k.str()); }
                    const Section alloc(entry_table, section_name + ".", std::move(all_keys));
                    const auto max_pos = alloc.get("max_position",
                        [&](std::string_view t) { return parse_instrument_quantity(t, target_spec); });
                    if (max_pos <= 0) fail(section_name + ".max_position", "must be positive");
                    entry.max_position_quantity_atoms = max_pos;
                }
                if (const auto* r_node = entry_table.get("risk")) {
                    if (!r_node->is_table()) fail(section_name + ".risk", "must be a table");
                    entry.risk = parse_risk_table(*r_node->as_table(), section_name + ".risk.", risk_spec);
                }
            } else {
                const auto quote_unit = [&](std::string_view t) { return parse_instrument_quote(t, primary); };
                const auto qty_unit = [&](std::string_view t) { return parse_instrument_quantity(t, primary); };
                parse_strategy_policy(entry_table, section_name, config_dir, result.config, by_symbol, result.home_asset,
                                      {"id", "usdt", "btc", "btc_cost", "quote", "base", "base_cost", "max_position", "risk"},
                                      {entry.strategy_type, entry.strategy, entry.mean_reversion,
                                       entry.cross_arb, entry.lead_lag, entry.wasm_strategy, entry.target_instrument});
                std::vector<std::string_view> all_keys;
                for (const auto& [k, v] : entry_table) { static_cast<void>(v); all_keys.push_back(k.str()); }
                const Section alloc(entry_table, section_name + ".", std::move(all_keys));
                if (alloc.has("quote") && alloc.has("usdt")) fail(section_name + ".quote", "use either quote or usdt, not both");
                if (alloc.has("base") && alloc.has("btc")) fail(section_name + ".base", "use either base or btc, not both");
                if (alloc.has("base_cost") && alloc.has("btc_cost"))
                    fail(section_name + ".base_cost", "use either base_cost or btc_cost, not both");
                const bool entry_generic_base = alloc.has("base") || alloc.has("base_cost");
                const std::string_view entry_cost_key = entry_generic_base ? "base_cost" : "btc_cost";
                const std::string entry_base_label = entry_generic_base ? primary.base_asset : std::string("BTC");
                entry.initial_quote_atoms = alloc.get(alloc.has("quote") ? "quote" : "usdt", quote_unit);
                entry.initial_base_atoms = alloc.get_or(alloc.has("base") ? "base" : "btc", qty_unit, "0");
                if (entry.initial_base_atoms > 0 && !alloc.has(entry_cost_key))
                    fail(std::format("{}.{}", section_name, entry_cost_key), std::format("is required with initial {}", entry_base_label));
                entry.initial_base_cost_atoms = alloc.get_or(entry_cost_key, quote_unit, "0");
                if (entry.initial_base_atoms == 0 && entry.initial_base_cost_atoms != 0)
                    fail(std::format("{}.{}", section_name, entry_cost_key), std::format("requires initial {}", entry_base_label));
                if (alloc.has("max_position")) {
                    const auto max_pos = alloc.get("max_position", qty_unit);
                    if (max_pos <= 0) fail(section_name + ".max_position", "must be positive");
                    entry.max_position_quantity_atoms = max_pos;
                }
                if (const auto* r_node = entry_table.get("risk")) {
                    if (!r_node->is_table()) fail(section_name + ".risk", "must be a table");
                    entry.risk = parse_risk_table(*r_node->as_table(), section_name + ".risk.", primary);
                }
                sum_quote = amount_add(sum_quote, entry.initial_quote_atoms);
                sum_base = amount_add(sum_base, entry.initial_base_atoms);
                sum_cost = amount_add(sum_cost, entry.initial_base_cost_atoms);
            }
            result.strategies.push_back(std::move(entry));
        }
        if (multi) {
            for (const auto& [asset, used] : sum_assets) {
                const auto avail = result.initial_assets.contains(asset)
                    ? result.initial_assets.at(asset) : accounting::InitialAsset{};
                if (used.total > avail.total || used.cost_basis_home > avail.cost_basis_home)
                    fail("strategies", std::format("allocated {} across [[strategies]] exceeds account balance", asset));
                if (asset != result.home_asset && used.total == avail.total && used.cost_basis_home != avail.cost_basis_home)
                    fail("strategies", std::format("allocating all account {} requires allocating its entire cost basis", asset));
                if (asset != result.home_asset && used.total < avail.total && avail.cost_basis_home > 0 &&
                    used.cost_basis_home == avail.cost_basis_home)
                    fail("strategies", std::format("leaving unallocated {} requires leaving positive cost basis", asset));
            }
        } else {
            const std::string_view q_name = generic_quote ? "quote" : "usdt";
            const std::string_view b_name = generic_base ? "base" : "btc";
            const std::string_view c_name = generic_base ? "base_cost" : "btc_cost";
            if (sum_quote > result.initial_quote_atoms)
                fail("strategies", std::format("allocated {} across [[strategies]] exceeds account.{}", q_name, q_name));
            if (sum_base > result.initial_base_atoms)
                fail("strategies", std::format("allocated {} across [[strategies]] exceeds account.{}", b_name, b_name));
            if (sum_cost > result.initial_base_cost_atoms)
                fail("strategies", std::format("allocated {} across [[strategies]] exceeds account.{}", c_name, c_name));
            if (sum_base == result.initial_base_atoms && sum_cost != result.initial_base_cost_atoms)
                fail("strategies", std::format("allocating all account.{} requires allocating all account.{}", b_name, c_name));
            if (sum_base < result.initial_base_atoms && result.initial_base_cost_atoms > 0 &&
                sum_cost == result.initial_base_cost_atoms)
                fail("strategies", std::format("leaving unallocated account.{} requires leaving positive {}", b_name, c_name));
        }
    }
    if (orders) {
        if (!orders->is_array_of_tables()) fail("orders", "must be [[orders]] tables");
        std::int64_t previous = 0;
        std::set<std::int64_t> ids;
        std::size_t index = 0;
        for (const auto& node : *orders->as_array()) {
            std::vector<std::string_view> okeys{"after_event", "id", "side", "quantity", "max_spend", "type", "price", "post_only"};
            if (multi) okeys.push_back("instrument");
            const Section order(*node.as_table(), std::format("orders[{}].", index++), std::move(okeys));
            const InstrumentId inst_id = multi
                ? lookup_instrument(by_symbol, order.text("instrument"), order.path("instrument"))
                : InstrumentId{0};
            const auto& ord_spec = multi ? result.config.instrument_at(inst_id) : primary;
            const auto price_unit = [&](std::string_view t) { return parse_instrument_price(t, ord_spec); };
            const auto qty_unit = [&](std::string_view t) { return parse_instrument_quantity(t, ord_spec); };
            const auto quote_unit = [&](std::string_view t) { return parse_instrument_quote(t, ord_spec); };
            const auto side = order.text("side");
            if (side != "buy" && side != "sell") fail(order.path("side"), "must be \"buy\" or \"sell\"");
            const auto type = order.text_or("type", "market");
            if (type != "market" && type != "limit") fail(order.path("type"), "must be \"market\" or \"limit\"");
            ScriptOrder request{order.get("after_event", whole), {order.get("id", whole),
                side == "buy" ? Side::buy : Side::sell, order.get("quantity", qty_unit), 0,
                OrderType::market, 0, false, inst_id}};
            if (type == "limit") {
                request.order.type = OrderType::limit;
                request.order.limit_price_atoms = order.get("price", price_unit);
                request.order.post_only = order.flag_or("post_only", false);
                if (request.order.limit_price_atoms <= 0) fail(order.path("price"), "must be positive");
                if (order.has("max_spend")) fail(order.path("max_spend"), "applies to market buys only");
            } else {
                if (order.has("price") || order.has("post_only"))
                    fail(order.path(order.has("price") ? "price" : "post_only"), "applies to limit orders only");
                if (side == "buy") request.order.max_spend_quote_atoms = order.get("max_spend", quote_unit);
                else if (order.has("max_spend")) fail(order.path("max_spend"), "applies to market buys only");
            }
            if (request.after_ordinal < 1 || request.after_ordinal < previous)
                fail(order.path("after_event"), "must be positive and nondecreasing");
            if (request.order.id < 1 || !ids.insert(request.order.id).second)
                fail(order.path("id"), "must be positive and unique");
            previous = request.after_ordinal;
            result.orders.push_back(request);
        }
    }
    if (cancels) {
        if (!cancels->is_array_of_tables()) fail("cancels", "must be [[cancels]] tables");
        std::int64_t previous = 0;
        std::size_t index = 0;
        for (const auto& node : *cancels->as_array()) {
            const Section cancel(*node.as_table(), std::format("cancels[{}].", index++), {"after_event", "id"});
            ScriptCancel request{cancel.get("after_event", whole), cancel.get("id", whole)};
            if (request.after_ordinal < 1 || request.after_ordinal < previous)
                fail(cancel.path("after_event"), "must be positive and nondecreasing");
            if (std::none_of(result.orders.begin(), result.orders.end(),
                    [&](const ScriptOrder& order) { return order.order.id == request.order_id; }))
                fail(cancel.path("id"), "must name an order of this config");
            previous = request.after_ordinal;
            result.cancels.push_back(request);
        }
    }
    return result;
}
} // namespace tickforge::scenario
