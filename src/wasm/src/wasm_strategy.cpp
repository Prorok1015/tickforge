#include <tickforge/wasm/wasm_strategy.hpp>
#include "wasm_abi_internal.hpp"
#include <tickforge/core/amounts.hpp>
#include <tickforge/core/units.hpp>
#include <wasm_export.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <locale>
#include <numeric>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace tickforge::wasm {

namespace {

std::string upper_ascii(std::string_view raw)
{
    std::string out(raw);
    for (char& ch : out)
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    return out;
}

std::int64_t parse_signed_i64(std::string_view text)
{
    if (text.empty()) throw std::invalid_argument("empty integer");
    if (text.front() == '-') {
        const auto body = text.substr(1);
        if (body == "9223372036854775808") return std::numeric_limits<std::int64_t>::min();
        return -parse_decimal(body, 0);
    }
    if (text.front() == '+') return parse_decimal(text.substr(1), 0);
    return parse_decimal(text, 0);
}

std::int64_t parse_signed_ppm(std::string_view text)
{
    if (text.empty()) throw std::invalid_argument("empty percentage");
    if (text.front() == '-') return -parse_percent_ppm(text.substr(1));
    if (text.front() == '+') return parse_percent_ppm(text.substr(1));
    return parse_percent_ppm(text);
}

double parse_strict_f64(std::string_view text)
{
    if (text.empty()) throw std::invalid_argument("empty number");
    bool has_digit = false;
    for (const char ch : text) {
        if (ch >= '0' && ch <= '9') {
            has_digit = true;
        } else if (ch != '+' && ch != '-' && ch != '.' && ch != 'e' && ch != 'E') {
            throw std::invalid_argument(std::format("invalid floating-point number '{}'", text));
        }
    }
    if (!has_digit) throw std::invalid_argument(std::format("invalid floating-point number '{}'", text));
    std::istringstream iss{std::string(text)};
    iss.imbue(std::locale::classic());
    double value = 0.0;
    if (!(iss >> value) || !iss.eof() || !std::isfinite(value))
        throw std::invalid_argument(std::format("invalid floating-point number '{}'", text));
    return value;
}

std::optional<std::int64_t> round_scaled_atoms(double value, std::int64_t scale)
{
    if (!std::isfinite(value) || scale <= 0) return std::nullopt;
    const double scaled = value * static_cast<double>(scale);
    if (!std::isfinite(scaled)) return std::nullopt;
    // Stay strictly inside int64_t representable range (9e18 < 2^63).
    if (scaled < -9.0e18 || scaled > 9.0e18) return std::nullopt;
    return static_cast<std::int64_t>(std::llround(scaled));
}

strategy::Signal decode_signal(std::int32_t raw)
{
    switch (raw) {
    case 1: return strategy::Signal::buy;
    case 2: return strategy::Signal::take_profit;
    case 3: return strategy::Signal::stop_loss;
    case 4: return strategy::Signal::arb_leg;
    default: return strategy::Signal::none;
    }
}

} // namespace

struct WasmAbiHost {
    static WasmStrategy* self(wasm_exec_env_t exec_env)
    {
        auto* s = static_cast<WasmStrategy*>(wasm_runtime_get_user_data(exec_env));
        if (!s) {
            if (auto* inst = wasm_runtime_get_module_inst(exec_env))
                wasm_runtime_set_exception(inst, "missing host strategy context");
        }
        return s;
    }

    static bool read_guest_str(wasm_exec_env_t exec_env, std::int32_t ptr, std::int32_t len, std::string_view& out)
    {
        auto* inst = wasm_runtime_get_module_inst(exec_env);
        if (len < 0 || ptr < 0) {
            wasm_runtime_set_exception(inst, "negative guest pointer or length");
            return false;
        }
        if (len == 0) {
            out = {};
            return true;
        }
        const auto uptr = static_cast<std::uint64_t>(static_cast<std::uint32_t>(ptr));
        const auto ulen = static_cast<std::uint64_t>(static_cast<std::uint32_t>(len));
        if (!wasm_runtime_validate_app_addr(inst, uptr, ulen))
            return false;
        const auto* native = static_cast<const char*>(wasm_runtime_addr_app_to_native(inst, uptr));
        if (!native) {
            wasm_runtime_set_exception(inst, "invalid guest address");
            return false;
        }
        out = std::string_view(native, static_cast<std::size_t>(len));
        return true;
    }

    static bool write_guest_bytes(wasm_exec_env_t exec_env, std::int32_t out_ptr, std::int32_t out_cap,
                                  const std::uint8_t* src, std::size_t total_len, std::int32_t& out_written)
    {
        auto* inst = wasm_runtime_get_module_inst(exec_env);
        if (out_cap < 0 || out_ptr < 0) {
            wasm_runtime_set_exception(inst, "negative guest buffer pointer or capacity");
            return false;
        }
        const std::size_t to_copy = std::min(total_len, static_cast<std::size_t>(out_cap));
        if (to_copy > 0) {
            const auto uptr = static_cast<std::uint64_t>(static_cast<std::uint32_t>(out_ptr));
            const auto ulen = static_cast<std::uint64_t>(to_copy);
            if (!wasm_runtime_validate_app_addr(inst, uptr, ulen))
                return false;
            auto* native = static_cast<std::uint8_t*>(wasm_runtime_addr_app_to_native(inst, uptr));
            if (!native) {
                wasm_runtime_set_exception(inst, "invalid guest output address");
                return false;
            }
            std::memcpy(native, src, to_copy);
        }
        out_written = static_cast<std::int32_t>(total_len);
        return true;
    }

    template <typename T>
    static bool write_guest_pod(wasm_exec_env_t exec_env, std::int32_t ptr, const T& value)
    {
        auto* inst = wasm_runtime_get_module_inst(exec_env);
        if (ptr < 0) {
            wasm_runtime_set_exception(inst, "negative guest pointer");
            return false;
        }
        const auto uptr = static_cast<std::uint64_t>(static_cast<std::uint32_t>(ptr));
        if (!wasm_runtime_validate_app_addr(inst, uptr, sizeof(T)))
            return false;
        auto* native = wasm_runtime_addr_app_to_native(inst, uptr);
        if (!native) {
            wasm_runtime_set_exception(inst, "invalid guest output address");
            return false;
        }
        std::memcpy(native, &value, sizeof(T));
        return true;
    }

    static std::uint64_t splitmix64(std::uint64_t& state)
    {
        state += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    static const InstrumentSpec* instrument_for(const WasmStrategy* s, std::int32_t inst_idx)
    {
        if (!s || inst_idx < 0 || static_cast<std::size_t>(inst_idx) >= s->config_.instruments.size())
            return nullptr;
        return &s->config_.instruments[static_cast<std::size_t>(inst_idx)];
    }

    static std::int64_t step_atoms_for(const WasmStrategy* s, std::int32_t inst_idx)
    {
        const auto* spec = instrument_for(s, inst_idx);
        if (!spec) return 0;
        const auto idx = static_cast<std::size_t>(inst_idx);
        if (idx < s->config_.quantity_steps_atoms.size() && s->config_.quantity_steps_atoms[idx] > 0)
            return std::lcm(s->config_.quantity_steps_atoms[idx], spec->quantity_step_atoms);
        return spec->quantity_step_atoms;
    }

    static std::optional<Level> best_bid_for(const WasmStrategy* s, std::int32_t inst_idx)
    {
        if (!s || !s->current_view_ || inst_idx < 0) return std::nullopt;
        const auto idx = static_cast<std::size_t>(inst_idx);
        if (!s->current_view_->markets.empty()) {
            if (idx >= s->current_view_->markets.size()) return std::nullopt;
            const auto& q = s->current_view_->markets[idx];
            return q.available ? q.bid : std::nullopt;
        }
        if (idx == 0 && s->current_view_->available) return s->current_view_->bid;
        return std::nullopt;
    }

    static std::optional<Level> best_ask_for(const WasmStrategy* s, std::int32_t inst_idx)
    {
        if (!s || !s->current_view_ || inst_idx < 0) return std::nullopt;
        const auto idx = static_cast<std::size_t>(inst_idx);
        if (!s->current_view_->markets.empty()) {
            if (idx >= s->current_view_->markets.size()) return std::nullopt;
            const auto& q = s->current_view_->markets[idx];
            return q.available ? q.ask : std::nullopt;
        }
        if (idx == 0 && s->current_view_->available) return s->current_view_->ask;
        return std::nullopt;
    }

    static bool book_avail_for(const WasmStrategy* s, std::int32_t inst_idx)
    {
        if (!s || !s->current_view_ || inst_idx < 0) return false;
        const auto idx = static_cast<std::size_t>(inst_idx);
        if (!s->current_view_->markets.empty())
            return idx < s->current_view_->markets.size() && s->current_view_->markets[idx].available;
        return idx == 0 && s->current_view_->available;
    }

    struct AssetLookup {
        std::int64_t available_atoms = 0;
        std::int64_t cost_basis_home_atoms = 0;
        int decimals = 8;
        int home_decimals = 8;
        bool found = false;
    };

    static AssetLookup lookup_asset(const WasmStrategy* s, std::string_view raw_name)
    {
        AssetLookup res;
        if (!s || !s->current_view_ || raw_name.empty()) return res;
        const auto name = upper_ascii(raw_name);
        const auto& spec0 = s->config_.instruments.front();
        res.home_decimals = s->config_.home_decimals.value_or(spec0.quote_decimals);

        if (!s->current_view_->assets.empty()) {
            const auto it = s->current_view_->assets.find(name);
            if (it == s->current_view_->assets.end()) return res;
            res.available_atoms = it->second.available();
            res.cost_basis_home_atoms = it->second.cost_basis_home;
            res.decimals = it->second.decimals;
            res.found = true;
            return res;
        }

        if (name == spec0.base_asset) {
            res.available_atoms = s->current_view_->balances.available_base();
            res.cost_basis_home_atoms = s->current_view_->position.base_cost_quote;
            res.decimals = spec0.quantity_decimals;
            res.found = true;
        } else if (name == spec0.quote_asset) {
            res.available_atoms = s->current_view_->balances.available_quote();
            res.cost_basis_home_atoms = 0;
            res.decimals = spec0.quote_decimals;
            res.found = true;
        }
        return res;
    }

    // --- Metadata & Config ---
    static std::int32_t tf_instrument_count(wasm_exec_env_t exec_env)
    {
        const auto* s = self(exec_env);
        return s ? static_cast<std::int32_t>(s->config_.instruments.size()) : 0;
    }

    static std::int32_t tf_target_instrument(wasm_exec_env_t exec_env)
    {
        const auto* s = self(exec_env);
        if (!s) return -1;
        return s->config_.target_instrument ? static_cast<std::int32_t>(*s->config_.target_instrument) : 0;
    }

    static std::int32_t tf_find_instrument(wasm_exec_env_t exec_env, std::int32_t sym_ptr, std::int32_t sym_len)
    {
        const auto* s = self(exec_env);
        if (!s) return -1;
        std::string_view sym;
        if (!read_guest_str(exec_env, sym_ptr, sym_len, sym)) return -1;
        const auto target = upper_ascii(sym);
        for (std::size_t i = 0; i < s->config_.instruments.size(); ++i) {
            if (s->config_.instruments[i].symbol == target)
                return static_cast<std::int32_t>(i);
        }
        return -1;
    }

    static std::int64_t tf_instrument_price_scale(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto* spec = instrument_for(self(exec_env), inst);
        return spec ? spec->price_scale() : 0;
    }

    static std::int64_t tf_instrument_qty_scale(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto* spec = instrument_for(self(exec_env), inst);
        return spec ? spec->quantity_scale() : 0;
    }

    static std::int64_t tf_instrument_quote_scale(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto* spec = instrument_for(self(exec_env), inst);
        return spec ? spec->quote_scale() : 0;
    }

    static std::int64_t tf_instrument_price_tick_atoms(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto* spec = instrument_for(self(exec_env), inst);
        return spec ? spec->price_tick_atoms : 0;
    }

    static std::int64_t tf_instrument_qty_step_atoms(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        return step_atoms_for(self(exec_env), inst);
    }

    static std::int64_t tf_fee_ppm(wasm_exec_env_t exec_env)
    {
        const auto* s = self(exec_env);
        return s ? s->config_.fee_ppm : 0;
    }

    static std::int64_t tf_maker_fee_ppm(wasm_exec_env_t exec_env)
    {
        const auto* s = self(exec_env);
        return s ? s->config_.maker_fee_ppm : 0;
    }

    static std::int32_t tf_param_raw(wasm_exec_env_t exec_env, std::int32_t key_ptr, std::int32_t key_len,
                                     std::int32_t out_ptr, std::int32_t out_cap)
    {
        auto* s = self(exec_env);
        if (!s) return -1;
        std::string_view key;
        if (!read_guest_str(exec_env, key_ptr, key_len, key)) return -1;
        s->read_params_.emplace(key);
        const auto it = s->config_.params.find(key);
        if (it == s->config_.params.end()) return -1;
        std::int32_t written = -1;
        if (!write_guest_bytes(exec_env, out_ptr, out_cap,
                               reinterpret_cast<const std::uint8_t*>(it->second.data()),
                               it->second.size(), written))
            return -1;
        return written;
    }

    static std::int64_t tf_param_i64(wasm_exec_env_t exec_env, std::int32_t key_ptr, std::int32_t key_len,
                                     std::int64_t default_val)
    {
        auto* s = self(exec_env);
        if (!s) return default_val;
        std::string_view key;
        if (!read_guest_str(exec_env, key_ptr, key_len, key)) return default_val;
        s->read_params_.emplace(key);
        const auto it = s->config_.params.find(key);
        if (it == s->config_.params.end()) return default_val;
        try {
            return parse_signed_i64(it->second);
        } catch (const std::exception& e) {
            const auto msg = std::format("parameter '{}': {}", key, e.what());
            wasm_runtime_set_exception(wasm_runtime_get_module_inst(exec_env), msg.c_str());
            return default_val;
        }
    }

    static double tf_param_f64(wasm_exec_env_t exec_env, std::int32_t key_ptr, std::int32_t key_len,
                               double default_val)
    {
        auto* s = self(exec_env);
        if (!s) return default_val;
        std::string_view key;
        if (!read_guest_str(exec_env, key_ptr, key_len, key)) return default_val;
        s->read_params_.emplace(key);
        const auto it = s->config_.params.find(key);
        if (it == s->config_.params.end()) return default_val;
        try {
            return parse_strict_f64(it->second);
        } catch (const std::exception& e) {
            const auto msg = std::format("parameter '{}': {}", key, e.what());
            wasm_runtime_set_exception(wasm_runtime_get_module_inst(exec_env), msg.c_str());
            return default_val;
        }
    }

    static std::int64_t tf_param_duration_ns(wasm_exec_env_t exec_env, std::int32_t key_ptr, std::int32_t key_len,
                                             std::int64_t default_ns)
    {
        auto* s = self(exec_env);
        if (!s) return default_ns;
        std::string_view key;
        if (!read_guest_str(exec_env, key_ptr, key_len, key)) return default_ns;
        s->read_params_.emplace(key);
        const auto it = s->config_.params.find(key);
        if (it == s->config_.params.end()) return default_ns;
        try {
            return parse_duration_ns(it->second);
        } catch (const std::exception& e) {
            const auto msg = std::format("parameter '{}': {}", key, e.what());
            wasm_runtime_set_exception(wasm_runtime_get_module_inst(exec_env), msg.c_str());
            return default_ns;
        }
    }

    static std::int64_t tf_param_ppm(wasm_exec_env_t exec_env, std::int32_t key_ptr, std::int32_t key_len,
                                     std::int64_t default_ppm)
    {
        auto* s = self(exec_env);
        if (!s) return default_ppm;
        std::string_view key;
        if (!read_guest_str(exec_env, key_ptr, key_len, key)) return default_ppm;
        s->read_params_.emplace(key);
        const auto it = s->config_.params.find(key);
        if (it == s->config_.params.end()) return default_ppm;
        try {
            return parse_signed_ppm(it->second);
        } catch (const std::exception& e) {
            const auto msg = std::format("parameter '{}': {}", key, e.what());
            wasm_runtime_set_exception(wasm_runtime_get_module_inst(exec_env), msg.c_str());
            return default_ppm;
        }
    }

    static std::int32_t tf_script_len(wasm_exec_env_t exec_env)
    {
        const auto* s = self(exec_env);
        return s ? static_cast<std::int32_t>(s->config_.script_bytes.size()) : 0;
    }

    static std::int32_t tf_read_script(wasm_exec_env_t exec_env, std::int32_t out_ptr, std::int32_t out_cap)
    {
        const auto* s = self(exec_env);
        if (!s) return -1;
        std::int32_t written = -1;
        if (!write_guest_bytes(exec_env, out_ptr, out_cap, s->config_.script_bytes.data(),
                               s->config_.script_bytes.size(), written))
            return -1;
        return written;
    }

    // --- Market State ---
    static std::int64_t tf_now_ns(wasm_exec_env_t exec_env)
    {
        const auto* s = self(exec_env);
        return (s && s->current_view_) ? s->current_view_->time.receive_elapsed_ns : 0;
    }

    static std::int64_t tf_ordinal(wasm_exec_env_t exec_env)
    {
        const auto* s = self(exec_env);
        return (s && s->current_view_) ? s->current_view_->time.ordinal : 0;
    }

    static std::int32_t tf_book_available(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        return book_avail_for(self(exec_env), inst) ? 1 : 0;
    }

    static std::int64_t tf_best_bid_atoms(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto b = best_bid_for(self(exec_env), inst);
        return b ? b->price_atoms : 0;
    }

    static std::int64_t tf_best_ask_atoms(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto a = best_ask_for(self(exec_env), inst);
        return a ? a->price_atoms : 0;
    }

    static std::int64_t tf_best_bid_qty_atoms(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto b = best_bid_for(self(exec_env), inst);
        return b ? b->quantity_atoms : 0;
    }

    static std::int64_t tf_best_ask_qty_atoms(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto a = best_ask_for(self(exec_env), inst);
        return a ? a->quantity_atoms : 0;
    }

    static double tf_best_bid_f64(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto* s = self(exec_env);
        const auto* spec = instrument_for(s, inst);
        const auto b = best_bid_for(s, inst);
        return (spec && b) ? static_cast<double>(b->price_atoms) / static_cast<double>(spec->price_scale()) : 0.0;
    }

    static double tf_best_ask_f64(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto* s = self(exec_env);
        const auto* spec = instrument_for(s, inst);
        const auto a = best_ask_for(s, inst);
        return (spec && a) ? static_cast<double>(a->price_atoms) / static_cast<double>(spec->price_scale()) : 0.0;
    }

    static double tf_best_bid_qty_f64(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto* s = self(exec_env);
        const auto* spec = instrument_for(s, inst);
        const auto b = best_bid_for(s, inst);
        return (spec && b) ? static_cast<double>(b->quantity_atoms) / static_cast<double>(spec->quantity_scale()) : 0.0;
    }

    static double tf_best_ask_qty_f64(wasm_exec_env_t exec_env, std::int32_t inst)
    {
        const auto* s = self(exec_env);
        const auto* spec = instrument_for(s, inst);
        const auto a = best_ask_for(s, inst);
        return (spec && a) ? static_cast<double>(a->quantity_atoms) / static_cast<double>(spec->quantity_scale()) : 0.0;
    }

    // --- Wallet, Risk & Open Orders ---
    static std::int32_t tf_buys_allowed(wasm_exec_env_t exec_env)
    {
        const auto* s = self(exec_env);
        return (s && s->current_view_ && s->current_view_->buys_allowed) ? 1 : 0;
    }

    static std::int32_t tf_sells_allowed(wasm_exec_env_t exec_env)
    {
        const auto* s = self(exec_env);
        return (s && s->current_view_ && s->current_view_->sells_allowed) ? 1 : 0;
    }

    static std::int64_t tf_asset_available_atoms(wasm_exec_env_t exec_env, std::int32_t ptr, std::int32_t len)
    {
        const auto* s = self(exec_env);
        if (!s) return 0;
        std::string_view name;
        if (!read_guest_str(exec_env, ptr, len, name)) return 0;
        return lookup_asset(s, name).available_atoms;
    }

    static double tf_asset_available_f64(wasm_exec_env_t exec_env, std::int32_t ptr, std::int32_t len)
    {
        const auto* s = self(exec_env);
        if (!s) return 0.0;
        std::string_view name;
        if (!read_guest_str(exec_env, ptr, len, name)) return 0.0;
        const auto info = lookup_asset(s, name);
        if (!info.found) return 0.0;
        double scale = 1.0;
        for (int i = 0; i < info.decimals; ++i) scale *= 10.0;
        return static_cast<double>(info.available_atoms) / scale;
    }

    static double tf_asset_cost_basis_f64(wasm_exec_env_t exec_env, std::int32_t ptr, std::int32_t len)
    {
        const auto* s = self(exec_env);
        if (!s) return 0.0;
        std::string_view name;
        if (!read_guest_str(exec_env, ptr, len, name)) return 0.0;
        const auto info = lookup_asset(s, name);
        if (!info.found) return 0.0;
        double scale = 1.0;
        for (int i = 0; i < info.home_decimals; ++i) scale *= 10.0;
        return static_cast<double>(info.cost_basis_home_atoms) / scale;
    }

    static std::int32_t tf_open_order_count(wasm_exec_env_t exec_env)
    {
        const auto* s = self(exec_env);
        return (s && s->current_view_) ? static_cast<std::int32_t>(s->current_view_->open_orders.size()) : 0;
    }

    static std::int64_t tf_open_order_id(wasm_exec_env_t exec_env, std::int32_t idx)
    {
        const auto* s = self(exec_env);
        if (!s || !s->current_view_ || idx < 0 || static_cast<std::size_t>(idx) >= s->current_view_->open_orders.size())
            return 0;
        return s->current_view_->open_orders[static_cast<std::size_t>(idx)].order.id;
    }

    static std::int32_t tf_open_order_side(wasm_exec_env_t exec_env, std::int32_t idx)
    {
        const auto* s = self(exec_env);
        if (!s || !s->current_view_ || idx < 0 || static_cast<std::size_t>(idx) >= s->current_view_->open_orders.size())
            return -1;
        return s->current_view_->open_orders[static_cast<std::size_t>(idx)].order.side == Side::buy ? 0 : 1;
    }

    static std::int32_t tf_open_order_instrument(wasm_exec_env_t exec_env, std::int32_t idx)
    {
        const auto* s = self(exec_env);
        if (!s || !s->current_view_ || idx < 0 || static_cast<std::size_t>(idx) >= s->current_view_->open_orders.size())
            return -1;
        return static_cast<std::int32_t>(s->current_view_->open_orders[static_cast<std::size_t>(idx)].order.instrument);
    }

    static double tf_open_order_price_f64(wasm_exec_env_t exec_env, std::int32_t idx)
    {
        const auto* s = self(exec_env);
        if (!s || !s->current_view_ || idx < 0 || static_cast<std::size_t>(idx) >= s->current_view_->open_orders.size())
            return 0.0;
        const auto& ord = s->current_view_->open_orders[static_cast<std::size_t>(idx)].order;
        const auto* spec = instrument_for(s, static_cast<std::int32_t>(ord.instrument));
        return spec ? static_cast<double>(ord.limit_price_atoms) / static_cast<double>(spec->price_scale()) : 0.0;
    }

    static double tf_open_order_qty_f64(wasm_exec_env_t exec_env, std::int32_t idx)
    {
        const auto* s = self(exec_env);
        if (!s || !s->current_view_ || idx < 0 || static_cast<std::size_t>(idx) >= s->current_view_->open_orders.size())
            return 0.0;
        const auto& oo = s->current_view_->open_orders[static_cast<std::size_t>(idx)];
        const auto* spec = instrument_for(s, static_cast<std::int32_t>(oo.order.instrument));
        const auto rem = oo.order.quantity_atoms - oo.filled_quantity_atoms;
        return spec ? static_cast<double>(rem) / static_cast<double>(spec->quantity_scale()) : 0.0;
    }

    // --- Actions & UI Status ---
    static std::int64_t tf_place_market_atoms(wasm_exec_env_t exec_env, std::int32_t inst, std::int32_t side_raw,
                                              std::int64_t qty_atoms, std::int64_t max_spend_atoms,
                                              std::int32_t signal_raw)
    {
        auto* s = self(exec_env);
        if (!s || !s->in_on_market_) return -1;
        const auto* spec = instrument_for(s, inst);
        if (!spec || (side_raw != 0 && side_raw != 1) || qty_atoms <= 0 || max_spend_atoms < 0) return -1;
        const Side side = side_raw == 0 ? Side::buy : Side::sell;
        const std::int64_t budget = side == Side::buy ? max_spend_atoms : 0;
        const std::int64_t id = s->next_order_id_;
        s->next_order_id_ = amount_add(s->next_order_id_, 1);
        Order order{id, side, qty_atoms, budget, OrderType::market, 0, false, static_cast<InstrumentId>(inst)};
        s->pending_actions_.push_back(strategy::Place{order, decode_signal(signal_raw)});
        return id;
    }

    static std::int64_t tf_place_market_f64(wasm_exec_env_t exec_env, std::int32_t inst, std::int32_t side_raw,
                                            double qty, double max_spend, std::int32_t signal_raw)
    {
        auto* s = self(exec_env);
        if (!s || !s->in_on_market_) return -1;
        const auto* spec = instrument_for(s, inst);
        if (!spec || (side_raw != 0 && side_raw != 1) || !std::isfinite(qty) || qty <= 0.0 ||
            !std::isfinite(max_spend) || max_spend < 0.0)
            return -1;
        const auto qty_atoms_opt = round_scaled_atoms(qty, spec->quantity_scale());
        if (!qty_atoms_opt) return -1;
        std::int64_t step = step_atoms_for(s, inst);
        if (spec->market_step_atoms > 0) step = std::lcm(step, spec->market_step_atoms);
        const std::int64_t aligned_qty = (*qty_atoms_opt / step) * step;
        if (aligned_qty <= 0) return -1;
        std::int64_t budget_atoms = 0;
        if (side_raw == 0) {
            const auto b_opt = round_scaled_atoms(max_spend, spec->quote_scale());
            if (!b_opt || *b_opt < 0) return -1;
            budget_atoms = *b_opt;
        }
        return tf_place_market_atoms(exec_env, inst, side_raw, aligned_qty, budget_atoms, signal_raw);
    }

    static std::int64_t tf_place_limit_atoms(wasm_exec_env_t exec_env, std::int32_t inst, std::int32_t side_raw,
                                             std::int64_t qty_atoms, std::int64_t price_atoms,
                                             std::int32_t post_only, std::int32_t signal_raw)
    {
        auto* s = self(exec_env);
        if (!s || !s->in_on_market_) return -1;
        const auto* spec = instrument_for(s, inst);
        if (!spec || (side_raw != 0 && side_raw != 1) || qty_atoms <= 0 || price_atoms <= 0) return -1;
        const Side side = side_raw == 0 ? Side::buy : Side::sell;
        const std::int64_t id = s->next_order_id_;
        s->next_order_id_ = amount_add(s->next_order_id_, 1);
        Order order{id, side, qty_atoms, 0, OrderType::limit, price_atoms, post_only != 0,
                    static_cast<InstrumentId>(inst)};
        s->pending_actions_.push_back(strategy::Place{order, decode_signal(signal_raw)});
        return id;
    }

    static std::int64_t tf_place_limit_f64(wasm_exec_env_t exec_env, std::int32_t inst, std::int32_t side_raw,
                                           double qty, double price, std::int32_t post_only,
                                           std::int32_t signal_raw)
    {
        auto* s = self(exec_env);
        if (!s || !s->in_on_market_) return -1;
        const auto* spec = instrument_for(s, inst);
        if (!spec || (side_raw != 0 && side_raw != 1) || !std::isfinite(qty) || qty <= 0.0 ||
            !std::isfinite(price) || price <= 0.0)
            return -1;
        const auto qty_atoms_opt = round_scaled_atoms(qty, spec->quantity_scale());
        const auto price_atoms_opt = round_scaled_atoms(price, spec->price_scale());
        if (!qty_atoms_opt || !price_atoms_opt) return -1;
        const std::int64_t qty_step = step_atoms_for(s, inst);
        const std::int64_t aligned_qty = (*qty_atoms_opt / qty_step) * qty_step;
        const std::int64_t tick = spec->price_tick_atoms;
        const std::int64_t aligned_price = side_raw == 0
            ? (*price_atoms_opt / tick) * tick
            : ((*price_atoms_opt + tick - 1) / tick) * tick;
        if (aligned_qty <= 0 || aligned_price <= 0) return -1;
        return tf_place_limit_atoms(exec_env, inst, side_raw, aligned_qty, aligned_price, post_only, signal_raw);
    }

    static std::int32_t tf_cancel_order(wasm_exec_env_t exec_env, std::int64_t order_id)
    {
        auto* s = self(exec_env);
        if (!s || !s->in_on_market_ || order_id <= 0) return 0;
        s->pending_actions_.push_back(strategy::Cancel{order_id});
        return 1;
    }

    static std::int32_t tf_notice(wasm_exec_env_t exec_env, std::int32_t ptr, std::int32_t len)
    {
        auto* s = self(exec_env);
        if (!s || !s->in_on_market_) return -1;
        std::string_view text;
        if (!read_guest_str(exec_env, ptr, len, text)) return -1;
        s->pending_actions_.push_back(strategy::Notice{std::string(text)});
        return 0;
    }

    static std::int32_t tf_set_status(wasm_exec_env_t exec_env, std::int32_t ptr, std::int32_t len)
    {
        auto* s = self(exec_env);
        if (!s) return -1;
        std::string_view text;
        if (!read_guest_str(exec_env, ptr, len, text)) return -1;
        s->status_.assign(text);
        return 0;
    }

    static void tf_fail(wasm_exec_env_t exec_env, std::int32_t ptr, std::int32_t len)
    {
        auto* inst = wasm_runtime_get_module_inst(exec_env);
        std::string_view text;
        if (!read_guest_str(exec_env, ptr, len, text)) return;
        const std::string msg = text.empty() ? std::string("guest error") : std::string(text);
        wasm_runtime_set_exception(inst, msg.c_str());
    }

    // --- Deterministic wasi_snapshot_preview1 Sandbox Stubs ---
    static std::int32_t wasi_args_sizes_get(wasm_exec_env_t exec_env, std::int32_t argc_ptr,
                                            std::int32_t argv_buf_size_ptr)
    {
        const std::uint32_t zero = 0;
        if (!write_guest_pod(exec_env, argc_ptr, zero) || !write_guest_pod(exec_env, argv_buf_size_ptr, zero))
            return 28;
        return 0;
    }

    static std::int32_t wasi_args_get(wasm_exec_env_t /*exec_env*/, std::int32_t /*argv*/,
                                      std::int32_t /*argv_buf*/)
    {
        return 0;
    }

    static std::int32_t wasi_environ_sizes_get(wasm_exec_env_t exec_env, std::int32_t count_ptr,
                                               std::int32_t buf_size_ptr)
    {
        const std::uint32_t zero = 0;
        if (!write_guest_pod(exec_env, count_ptr, zero) || !write_guest_pod(exec_env, buf_size_ptr, zero))
            return 28;
        return 0;
    }

    static std::int32_t wasi_environ_get(wasm_exec_env_t /*exec_env*/, std::int32_t /*environ*/,
                                         std::int32_t /*environ_buf*/)
    {
        return 0;
    }

    static std::int32_t wasi_clock_time_get(wasm_exec_env_t exec_env, std::int32_t /*clock_id*/,
                                            std::int64_t /*precision*/, std::int32_t time_out_ptr)
    {
        const auto* s = self(exec_env);
        if (!s) return 28;
        // Return a non-zero deterministic sentinel before the first event so Go wasip1 runtime.main
        // does not abort on `nanotime() == 0` during `_initialize`.
        const std::uint64_t ns =
            s->current_view_ ? static_cast<std::uint64_t>(s->current_view_->time.receive_elapsed_ns) : 1ULL;
        if (!write_guest_pod(exec_env, time_out_ptr, ns)) return 28;
        return 0;
    }

    static std::int32_t wasi_random_get(wasm_exec_env_t exec_env, std::int32_t buf_ptr, std::int32_t buf_len)
    {
        auto* s = self(exec_env);
        if (!s) return 28;
        auto* inst = wasm_runtime_get_module_inst(exec_env);
        if (buf_ptr < 0 || buf_len < 0) {
            wasm_runtime_set_exception(inst, "negative guest pointer or length");
            return 28;
        }
        if (buf_len == 0) return 0;
        const auto uptr = static_cast<std::uint64_t>(static_cast<std::uint32_t>(buf_ptr));
        const auto ulen = static_cast<std::uint64_t>(static_cast<std::uint32_t>(buf_len));
        if (!wasm_runtime_validate_app_addr(inst, uptr, ulen)) return 28;
        auto* native = static_cast<std::uint8_t*>(wasm_runtime_addr_app_to_native(inst, uptr));
        if (!native) {
            wasm_runtime_set_exception(inst, "invalid guest address");
            return 28;
        }
        std::size_t off = 0;
        const auto total = static_cast<std::size_t>(buf_len);
        while (off < total) {
            const std::uint64_t r = splitmix64(s->rng_state_);
            const std::size_t chunk = std::min<std::size_t>(sizeof(r), total - off);
            for (std::size_t b = 0; b < chunk; ++b)
                native[off + b] = static_cast<std::uint8_t>((r >> (b * 8U)) & 0xFFU);
            off += chunk;
        }
        return 0;
    }

    static std::int32_t wasi_fd_write(wasm_exec_env_t exec_env, std::int32_t fd, std::int32_t iovs_ptr,
                                      std::int32_t iovs_len, std::int32_t nwritten_ptr)
    {
        if (fd != 1 && fd != 2) return 8;
        auto* inst = wasm_runtime_get_module_inst(exec_env);
        if (iovs_ptr < 0 || iovs_len < 0 || nwritten_ptr < 0) {
            wasm_runtime_set_exception(inst, "negative guest pointer or length");
            return 28;
        }
        std::uint32_t total = 0;
        if (iovs_len > 0) {
            const auto uiovs = static_cast<std::uint64_t>(static_cast<std::uint32_t>(iovs_ptr));
            const auto iov_bytes = static_cast<std::uint64_t>(static_cast<std::uint32_t>(iovs_len)) * 8ULL;
            if (!wasm_runtime_validate_app_addr(inst, uiovs, iov_bytes)) return 28;
            const auto* iovs_native =
                static_cast<const std::uint8_t*>(wasm_runtime_addr_app_to_native(inst, uiovs));
            if (!iovs_native) {
                wasm_runtime_set_exception(inst, "invalid guest address");
                return 28;
            }
            for (std::int32_t i = 0; i < iovs_len; ++i) {
                std::uint32_t buf_offset = 0;
                std::uint32_t buf_len = 0;
                std::memcpy(&buf_offset, iovs_native + static_cast<std::size_t>(i) * 8U, 4);
                std::memcpy(&buf_len, iovs_native + static_cast<std::size_t>(i) * 8U + 4U, 4);
                if (buf_len > 0 && !wasm_runtime_validate_app_addr(inst, buf_offset, buf_len)) return 28;
                total += buf_len;
            }
        }
        if (!write_guest_pod(exec_env, nwritten_ptr, total)) return 28;
        return 0;
    }

    static std::int32_t wasi_fd_read(wasm_exec_env_t /*exec_env*/, std::int32_t /*fd*/, std::int32_t /*iovs_ptr*/,
                                     std::int32_t /*iovs_len*/, std::int32_t /*nread_ptr*/)
    {
        return 8;
    }

    static std::int32_t wasi_fd_close(wasm_exec_env_t /*exec_env*/, std::int32_t /*fd*/)
    {
        return 8;
    }

    static std::int32_t wasi_fd_fdstat_get(wasm_exec_env_t /*exec_env*/, std::int32_t /*fd*/,
                                           std::int32_t /*stat_ptr*/)
    {
        return 8;
    }

    static std::int32_t wasi_fd_fdstat_set_flags(wasm_exec_env_t /*exec_env*/, std::int32_t /*fd*/,
                                                 std::int32_t /*flags*/)
    {
        return 8;
    }

    static std::int32_t wasi_fd_prestat_get(wasm_exec_env_t /*exec_env*/, std::int32_t /*fd*/,
                                            std::int32_t /*prestat_ptr*/)
    {
        return 8;
    }

    static std::int32_t wasi_fd_prestat_dir_name(wasm_exec_env_t /*exec_env*/, std::int32_t /*fd*/,
                                                 std::int32_t /*path_ptr*/, std::int32_t /*path_len*/)
    {
        return 8;
    }

    static std::int32_t wasi_fd_seek(wasm_exec_env_t /*exec_env*/, std::int32_t /*fd*/, std::int64_t /*offset*/,
                                     std::int32_t /*whence*/, std::int32_t /*newoffset_ptr*/)
    {
        return 8;
    }

    static std::int32_t wasi_path_open(wasm_exec_env_t /*exec_env*/, std::int32_t /*fd*/,
                                       std::int32_t /*dirflags*/, std::int32_t /*path_ptr*/,
                                       std::int32_t /*path_len*/, std::int32_t /*oflags*/,
                                       std::int64_t /*fs_rights_base*/, std::int64_t /*fs_rights_inheriting*/,
                                       std::int32_t /*fdflags*/, std::int32_t /*opened_fd_ptr*/)
    {
        return 52;
    }

    static std::int32_t wasi_sched_yield(wasm_exec_env_t /*exec_env*/)
    {
        return 0;
    }

    static std::int32_t wasi_poll_oneoff(wasm_exec_env_t /*exec_env*/, std::int32_t /*in_ptr*/,
                                         std::int32_t /*out_ptr*/, std::int32_t /*nsubscriptions*/,
                                         std::int32_t /*nevents_ptr*/)
    {
        return 52;
    }

    static void wasi_proc_exit(wasm_exec_env_t exec_env, std::int32_t code)
    {
        auto* inst = wasm_runtime_get_module_inst(exec_env);
        const auto msg = std::format("guest called proc_exit({})", code);
        wasm_runtime_set_exception(inst, msg.c_str());
    }
};

namespace detail {
std::span<NativeSymbol> host_native_symbols()
{
    static NativeSymbol symbols[] = {
        {"tf_instrument_count", reinterpret_cast<void*>(&WasmAbiHost::tf_instrument_count), "()i", nullptr},
        {"tf_target_instrument", reinterpret_cast<void*>(&WasmAbiHost::tf_target_instrument), "()i", nullptr},
        {"tf_find_instrument", reinterpret_cast<void*>(&WasmAbiHost::tf_find_instrument), "(ii)i", nullptr},
        {"tf_instrument_price_scale", reinterpret_cast<void*>(&WasmAbiHost::tf_instrument_price_scale), "(i)I", nullptr},
        {"tf_instrument_qty_scale", reinterpret_cast<void*>(&WasmAbiHost::tf_instrument_qty_scale), "(i)I", nullptr},
        {"tf_instrument_quote_scale", reinterpret_cast<void*>(&WasmAbiHost::tf_instrument_quote_scale), "(i)I", nullptr},
        {"tf_instrument_price_tick_atoms", reinterpret_cast<void*>(&WasmAbiHost::tf_instrument_price_tick_atoms), "(i)I", nullptr},
        {"tf_instrument_qty_step_atoms", reinterpret_cast<void*>(&WasmAbiHost::tf_instrument_qty_step_atoms), "(i)I", nullptr},
        {"tf_fee_ppm", reinterpret_cast<void*>(&WasmAbiHost::tf_fee_ppm), "()I", nullptr},
        {"tf_maker_fee_ppm", reinterpret_cast<void*>(&WasmAbiHost::tf_maker_fee_ppm), "()I", nullptr},
        {"tf_param_raw", reinterpret_cast<void*>(&WasmAbiHost::tf_param_raw), "(iiii)i", nullptr},
        {"tf_param_i64", reinterpret_cast<void*>(&WasmAbiHost::tf_param_i64), "(iiI)I", nullptr},
        {"tf_param_f64", reinterpret_cast<void*>(&WasmAbiHost::tf_param_f64), "(iiF)F", nullptr},
        {"tf_param_duration_ns", reinterpret_cast<void*>(&WasmAbiHost::tf_param_duration_ns), "(iiI)I", nullptr},
        {"tf_param_ppm", reinterpret_cast<void*>(&WasmAbiHost::tf_param_ppm), "(iiI)I", nullptr},
        {"tf_script_len", reinterpret_cast<void*>(&WasmAbiHost::tf_script_len), "()i", nullptr},
        {"tf_read_script", reinterpret_cast<void*>(&WasmAbiHost::tf_read_script), "(ii)i", nullptr},

        {"tf_now_ns", reinterpret_cast<void*>(&WasmAbiHost::tf_now_ns), "()I", nullptr},
        {"tf_ordinal", reinterpret_cast<void*>(&WasmAbiHost::tf_ordinal), "()I", nullptr},
        {"tf_book_available", reinterpret_cast<void*>(&WasmAbiHost::tf_book_available), "(i)i", nullptr},
        {"tf_best_bid_atoms", reinterpret_cast<void*>(&WasmAbiHost::tf_best_bid_atoms), "(i)I", nullptr},
        {"tf_best_ask_atoms", reinterpret_cast<void*>(&WasmAbiHost::tf_best_ask_atoms), "(i)I", nullptr},
        {"tf_best_bid_qty_atoms", reinterpret_cast<void*>(&WasmAbiHost::tf_best_bid_qty_atoms), "(i)I", nullptr},
        {"tf_best_ask_qty_atoms", reinterpret_cast<void*>(&WasmAbiHost::tf_best_ask_qty_atoms), "(i)I", nullptr},
        {"tf_best_bid_f64", reinterpret_cast<void*>(&WasmAbiHost::tf_best_bid_f64), "(i)F", nullptr},
        {"tf_best_ask_f64", reinterpret_cast<void*>(&WasmAbiHost::tf_best_ask_f64), "(i)F", nullptr},
        {"tf_best_bid_qty_f64", reinterpret_cast<void*>(&WasmAbiHost::tf_best_bid_qty_f64), "(i)F", nullptr},
        {"tf_best_ask_qty_f64", reinterpret_cast<void*>(&WasmAbiHost::tf_best_ask_qty_f64), "(i)F", nullptr},

        {"tf_buys_allowed", reinterpret_cast<void*>(&WasmAbiHost::tf_buys_allowed), "()i", nullptr},
        {"tf_sells_allowed", reinterpret_cast<void*>(&WasmAbiHost::tf_sells_allowed), "()i", nullptr},
        {"tf_asset_available_atoms", reinterpret_cast<void*>(&WasmAbiHost::tf_asset_available_atoms), "(ii)I", nullptr},
        {"tf_asset_available_f64", reinterpret_cast<void*>(&WasmAbiHost::tf_asset_available_f64), "(ii)F", nullptr},
        {"tf_asset_cost_basis_f64", reinterpret_cast<void*>(&WasmAbiHost::tf_asset_cost_basis_f64), "(ii)F", nullptr},
        {"tf_open_order_count", reinterpret_cast<void*>(&WasmAbiHost::tf_open_order_count), "()i", nullptr},
        {"tf_open_order_id", reinterpret_cast<void*>(&WasmAbiHost::tf_open_order_id), "(i)I", nullptr},
        {"tf_open_order_side", reinterpret_cast<void*>(&WasmAbiHost::tf_open_order_side), "(i)i", nullptr},
        {"tf_open_order_instrument", reinterpret_cast<void*>(&WasmAbiHost::tf_open_order_instrument), "(i)i", nullptr},
        {"tf_open_order_price_f64", reinterpret_cast<void*>(&WasmAbiHost::tf_open_order_price_f64), "(i)F", nullptr},
        {"tf_open_order_qty_f64", reinterpret_cast<void*>(&WasmAbiHost::tf_open_order_qty_f64), "(i)F", nullptr},

        {"tf_place_market_atoms", reinterpret_cast<void*>(&WasmAbiHost::tf_place_market_atoms), "(iiIIi)I", nullptr},
        {"tf_place_market_f64", reinterpret_cast<void*>(&WasmAbiHost::tf_place_market_f64), "(iiFFi)I", nullptr},
        {"tf_place_limit_atoms", reinterpret_cast<void*>(&WasmAbiHost::tf_place_limit_atoms), "(iiIIii)I", nullptr},
        {"tf_place_limit_f64", reinterpret_cast<void*>(&WasmAbiHost::tf_place_limit_f64), "(iiFFii)I", nullptr},
        {"tf_cancel_order", reinterpret_cast<void*>(&WasmAbiHost::tf_cancel_order), "(I)i", nullptr},
        {"tf_notice", reinterpret_cast<void*>(&WasmAbiHost::tf_notice), "(ii)i", nullptr},
        {"tf_set_status", reinterpret_cast<void*>(&WasmAbiHost::tf_set_status), "(ii)i", nullptr},
        {"tf_fail", reinterpret_cast<void*>(&WasmAbiHost::tf_fail), "(ii)", nullptr},
    };
    return symbols;
}

std::span<NativeSymbol> wasi_native_symbols()
{
    static NativeSymbol symbols[] = {
        {"args_sizes_get", reinterpret_cast<void*>(&WasmAbiHost::wasi_args_sizes_get), "(ii)i", nullptr},
        {"args_get", reinterpret_cast<void*>(&WasmAbiHost::wasi_args_get), "(ii)i", nullptr},
        {"environ_sizes_get", reinterpret_cast<void*>(&WasmAbiHost::wasi_environ_sizes_get), "(ii)i", nullptr},
        {"environ_get", reinterpret_cast<void*>(&WasmAbiHost::wasi_environ_get), "(ii)i", nullptr},
        {"clock_time_get", reinterpret_cast<void*>(&WasmAbiHost::wasi_clock_time_get), "(iIi)i", nullptr},
        {"random_get", reinterpret_cast<void*>(&WasmAbiHost::wasi_random_get), "(ii)i", nullptr},
        {"fd_write", reinterpret_cast<void*>(&WasmAbiHost::wasi_fd_write), "(iiii)i", nullptr},
        {"fd_read", reinterpret_cast<void*>(&WasmAbiHost::wasi_fd_read), "(iiii)i", nullptr},
        {"fd_close", reinterpret_cast<void*>(&WasmAbiHost::wasi_fd_close), "(i)i", nullptr},
        {"fd_fdstat_get", reinterpret_cast<void*>(&WasmAbiHost::wasi_fd_fdstat_get), "(ii)i", nullptr},
        {"fd_fdstat_set_flags", reinterpret_cast<void*>(&WasmAbiHost::wasi_fd_fdstat_set_flags), "(ii)i", nullptr},
        {"fd_prestat_get", reinterpret_cast<void*>(&WasmAbiHost::wasi_fd_prestat_get), "(ii)i", nullptr},
        {"fd_prestat_dir_name", reinterpret_cast<void*>(&WasmAbiHost::wasi_fd_prestat_dir_name), "(iii)i", nullptr},
        {"fd_seek", reinterpret_cast<void*>(&WasmAbiHost::wasi_fd_seek), "(iIii)i", nullptr},
        {"path_open", reinterpret_cast<void*>(&WasmAbiHost::wasi_path_open), "(iiiiiIIii)i", nullptr},
        {"sched_yield", reinterpret_cast<void*>(&WasmAbiHost::wasi_sched_yield), "()i", nullptr},
        {"poll_oneoff", reinterpret_cast<void*>(&WasmAbiHost::wasi_poll_oneoff), "(iiii)i", nullptr},
        {"proc_exit", reinterpret_cast<void*>(&WasmAbiHost::wasi_proc_exit), "(i)", nullptr},
    };
    return symbols;
}
} // namespace detail

namespace {

wasm_function_inst_t lookup_checked_export(wasm_module_inst_t inst, const char* name, std::string_view label,
                                           std::initializer_list<wasm_valkind_t> expected_params,
                                           std::initializer_list<wasm_valkind_t> expected_results, bool required)
{
    auto* fn = wasm_runtime_lookup_function(inst, name);
    if (!fn) {
        if (!required) return nullptr;
        throw std::runtime_error(std::format("wasm strategy '{}' is missing required export '{}'", label, name));
    }
    const auto n_params = wasm_func_get_param_count(fn, inst);
    const auto n_results = wasm_func_get_result_count(fn, inst);
    if (n_params != expected_params.size() || n_results != expected_results.size()) {
        throw std::runtime_error(std::format("wasm strategy '{}' export '{}' has wrong signature", label, name));
    }
    if (n_params > 0) {
        std::vector<wasm_valkind_t> actual(n_params);
        wasm_func_get_param_types(fn, inst, actual.data());
        if (!std::equal(actual.begin(), actual.end(), expected_params.begin()))
            throw std::runtime_error(std::format("wasm strategy '{}' export '{}' has wrong parameter types", label, name));
    }
    if (n_results > 0) {
        std::vector<wasm_valkind_t> actual(n_results);
        wasm_func_get_result_types(fn, inst, actual.data());
        if (!std::equal(actual.begin(), actual.end(), expected_results.begin()))
            throw std::runtime_error(std::format("wasm strategy '{}' export '{}' has wrong return type", label, name));
    }
    return fn;
}

} // namespace

WasmStrategy::WasmStrategy(WasmStrategyConfig config) : config_(std::move(config))
{
    auto mod = WasmEngine::instance().load_file(config_.wasm_path);
    init_instance(std::move(mod));
}

WasmStrategy::WasmStrategy(WasmStrategyConfig config, std::shared_ptr<const WasmModule> module)
    : config_(std::move(config))
{
    init_instance(std::move(module));
}

WasmStrategy::~WasmStrategy() = default;

void WasmStrategy::init_instance(std::shared_ptr<const WasmModule> module)
{
    if (!module) throw std::invalid_argument("WasmStrategy requires a non-null WasmModule");
    if (config_.instruments.empty()) throw std::invalid_argument("WasmStrategy requires at least one instrument");
    if (config_.display_name.empty()) config_.display_name = module->label();

    handle_ = module->instantiate(config_.max_memory_kb);

    wasm_runtime_set_user_data(handle_.exec_env, this);

    fn_init_ = lookup_checked_export(handle_.inst, "tf_init", config_.display_name, {}, {WASM_I32}, true);
    fn_on_market_ = lookup_checked_export(handle_.inst, "tf_on_market", config_.display_name, {WASM_I32}, {WASM_I32}, true);
    fn_set_next_order_id_ = lookup_checked_export(handle_.inst, "tf_set_next_order_id", config_.display_name,
                                                  {WASM_I64}, {}, false);

    if (auto* fn_initialize = lookup_checked_export(handle_.inst, "_initialize", config_.display_name, {}, {}, false)) {
        if (!wasm_runtime_call_wasm(handle_.exec_env, static_cast<wasm_function_inst_t>(fn_initialize), 0, nullptr)) {
            const char* exc = wasm_runtime_get_exception(handle_.inst);
            const std::string reason = exc ? exc : "unknown wasm exception";
            wasm_runtime_clear_exception(handle_.inst);
            throw std::runtime_error(
                std::format("wasm strategy '{}' trapped in _initialize: {}", config_.display_name, reason));
        }
    }

    std::uint32_t argv[1]{};
    if (!wasm_runtime_call_wasm(handle_.exec_env, static_cast<wasm_function_inst_t>(fn_init_), 0, argv)) {
        const char* exc = wasm_runtime_get_exception(handle_.inst);
        const std::string reason = exc ? exc : "unknown wasm exception";
        wasm_runtime_clear_exception(handle_.inst);
        throw std::runtime_error(std::format("wasm strategy '{}' trapped in tf_init: {}", config_.display_name, reason));
    }
    const auto rc = static_cast<std::int32_t>(argv[0]);
    if (rc != 0)
        throw std::runtime_error(std::format("wasm strategy '{}' tf_init failed with code {}", config_.display_name, rc));
}

std::vector<strategy::Action> WasmStrategy::on_market(const strategy::View& view)
{
    WasmEngine::ensure_thread_env();
    pending_actions_.clear();
    current_view_ = &view;
    in_on_market_ = true;

    struct ResetGuard {
        WasmStrategy& owner;
        ~ResetGuard()
        {
            owner.in_on_market_ = false;
            owner.current_view_ = nullptr;
        }
    } guard{*this};

    std::uint32_t argv[1]{static_cast<std::uint32_t>(static_cast<std::int32_t>(view.event_instrument))};
    if (!wasm_runtime_call_wasm(handle_.exec_env, static_cast<wasm_function_inst_t>(fn_on_market_), 1, argv)) {
        const char* exc = wasm_runtime_get_exception(handle_.inst);
        const std::string reason = exc ? exc : "unknown wasm exception";
        wasm_runtime_clear_exception(handle_.inst);
        throw std::runtime_error(std::format("wasm strategy '{}' trapped in tf_on_market: {}", config_.display_name, reason));
    }
    const auto rc = static_cast<std::int32_t>(argv[0]);
    if (rc != 0)
        throw std::runtime_error(std::format("wasm strategy '{}' tf_on_market failed with code {}", config_.display_name, rc));

    return std::move(pending_actions_);
}

void WasmStrategy::set_next_order_id(std::int64_t next_id)
{
    next_order_id_ = next_id;
    if (!fn_set_next_order_id_) return;
    WasmEngine::ensure_thread_env();
    std::uint32_t argv[2]{};
    std::memcpy(argv, &next_id, sizeof(next_id));
    if (!wasm_runtime_call_wasm(handle_.exec_env, static_cast<wasm_function_inst_t>(fn_set_next_order_id_), 2, argv)) {
        const char* exc = wasm_runtime_get_exception(handle_.inst);
        const std::string reason = exc ? exc : "unknown wasm exception";
        wasm_runtime_clear_exception(handle_.inst);
        throw std::runtime_error(std::format("wasm strategy '{}' trapped in tf_set_next_order_id: {}",
                                             config_.display_name, reason));
    }
}

std::vector<std::string> WasmStrategy::unread_params() const
{
    std::vector<std::string> unread;
    for (const auto& [k, v] : config_.params) {
        static_cast<void>(v);
        if (!read_params_.contains(k)) unread.push_back(k);
    }
    return unread;
}

} // namespace tickforge::wasm
