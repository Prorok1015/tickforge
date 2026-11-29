#include <tickforge/engine/session.hpp>
#include <tickforge/wasm/runtime_resolver.hpp>
#include <tickforge/wasm/wasm_runtime.hpp>
#include <tickforge/wasm/wasm_strategy.hpp>

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <source_location>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

void check(bool ok, std::source_location where = std::source_location::current())
{
    if (!ok) throw std::runtime_error("wasm test failed at line " + std::to_string(where.line()));
}

// Minimal WebAssembly binary builder for self-contained unit test fixtures.
struct WasmBuilder {
    enum ValType : std::uint8_t { I32 = 0x7F, I64 = 0x7E, F32 = 0x7D, F64 = 0x7C };

    struct FuncType {
        std::vector<ValType> params;
        std::vector<ValType> results;
    };
    struct Import {
        std::string mod;
        std::string name;
        std::uint32_t type_idx;
    };
    struct FuncDef {
        std::uint32_t type_idx;
        std::vector<ValType> locals;
        std::vector<std::uint8_t> body;
    };
    struct Export {
        std::string name;
        std::uint8_t kind; // 0 = func, 2 = memory
        std::uint32_t index;
    };
    struct DataSeg {
        std::uint32_t offset;
        std::vector<std::uint8_t> bytes;
    };

    std::vector<FuncType> types;
    std::vector<Import> imports;
    std::vector<FuncDef> funcs;
    std::uint32_t init_pages = 1;
    std::uint32_t max_pages = 4;
    std::vector<Export> exports;
    std::vector<DataSeg> data;

    std::uint32_t add_type(std::vector<ValType> params, std::vector<ValType> results)
    {
        types.push_back({std::move(params), std::move(results)});
        return static_cast<std::uint32_t>(types.size() - 1);
    }

    std::uint32_t add_import(std::string mod, std::string name, std::uint32_t type_idx)
    {
        imports.push_back({std::move(mod), std::move(name), type_idx});
        return static_cast<std::uint32_t>(imports.size() - 1);
    }

    std::uint32_t add_func(std::uint32_t type_idx, std::vector<ValType> locals, std::vector<std::uint8_t> body)
    {
        funcs.push_back({type_idx, std::move(locals), std::move(body)});
        return static_cast<std::uint32_t>(imports.size() + funcs.size() - 1);
    }

    void add_export_func(std::string name, std::uint32_t func_idx)
    {
        exports.push_back({std::move(name), 0x00, func_idx});
    }

    void add_export_memory(std::string name = "memory")
    {
        exports.push_back({std::move(name), 0x02, 0});
    }

    std::uint32_t add_data(std::uint32_t offset, std::string_view text)
    {
        std::vector<std::uint8_t> bytes(text.begin(), text.end());
        data.push_back({offset, std::move(bytes)});
        return offset;
    }

    static void uleb(std::vector<std::uint8_t>& out, std::uint32_t v)
    {
        do {
            std::uint8_t b = static_cast<std::uint8_t>(v & 0x7FU);
            v >>= 7U;
            if (v != 0) b |= 0x80U;
            out.push_back(b);
        } while (v != 0);
    }

    static void sleb32(std::vector<std::uint8_t>& out, std::int32_t v)
    {
        bool more = true;
        while (more) {
            std::uint8_t b = static_cast<std::uint8_t>(v & 0x7F);
            v >>= 7;
            if ((v == 0 && (b & 0x40) == 0) || (v == -1 && (b & 0x40) != 0)) more = false;
            else b |= 0x80U;
            out.push_back(b);
        }
    }

    static void sleb64(std::vector<std::uint8_t>& out, std::int64_t v)
    {
        bool more = true;
        while (more) {
            std::uint8_t b = static_cast<std::uint8_t>(v & 0x7F);
            v >>= 7;
            if ((v == 0 && (b & 0x40) == 0) || (v == -1 && (b & 0x40) != 0)) more = false;
            else b |= 0x80U;
            out.push_back(b);
        }
    }

    static void f64_const(std::vector<std::uint8_t>& out, double v)
    {
        out.push_back(0x44); // f64.const
        std::uint8_t raw[8]{};
        std::memcpy(raw, &v, 8);
        out.insert(out.end(), raw, raw + 8);
    }

    static void i32_const(std::vector<std::uint8_t>& out, std::int32_t v)
    {
        out.push_back(0x41);
        sleb32(out, v);
    }

    static void i64_const(std::vector<std::uint8_t>& out, std::int64_t v)
    {
        out.push_back(0x42);
        sleb64(out, v);
    }

    static void call(std::vector<std::uint8_t>& out, std::uint32_t fn_idx)
    {
        out.push_back(0x10);
        uleb(out, fn_idx);
    }

    static void str(std::vector<std::uint8_t>& out, std::string_view s)
    {
        uleb(out, static_cast<std::uint32_t>(s.size()));
        out.insert(out.end(), s.begin(), s.end());
    }

    static void section(std::vector<std::uint8_t>& out, std::uint8_t id, const std::vector<std::uint8_t>& payload)
    {
        out.push_back(id);
        uleb(out, static_cast<std::uint32_t>(payload.size()));
        out.insert(out.end(), payload.begin(), payload.end());
    }

    std::vector<std::uint8_t> build() const
    {
        std::vector<std::uint8_t> out = {0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00};

        if (!types.empty()) {
            std::vector<std::uint8_t> sec;
            uleb(sec, static_cast<std::uint32_t>(types.size()));
            for (const auto& t : types) {
                sec.push_back(0x60);
                uleb(sec, static_cast<std::uint32_t>(t.params.size()));
                for (auto p : t.params) sec.push_back(p);
                uleb(sec, static_cast<std::uint32_t>(t.results.size()));
                for (auto r : t.results) sec.push_back(r);
            }
            section(out, 1, sec);
        }

        if (!imports.empty()) {
            std::vector<std::uint8_t> sec;
            uleb(sec, static_cast<std::uint32_t>(imports.size()));
            for (const auto& imp : imports) {
                str(sec, imp.mod);
                str(sec, imp.name);
                sec.push_back(0x00); // func
                uleb(sec, imp.type_idx);
            }
            section(out, 2, sec);
        }

        if (!funcs.empty()) {
            std::vector<std::uint8_t> sec;
            uleb(sec, static_cast<std::uint32_t>(funcs.size()));
            for (const auto& f : funcs) uleb(sec, f.type_idx);
            section(out, 3, sec);
        }

        {
            std::vector<std::uint8_t> sec;
            uleb(sec, 1); // 1 memory
            sec.push_back(0x01); // has max
            uleb(sec, init_pages);
            uleb(sec, max_pages);
            section(out, 5, sec);
        }

        if (!exports.empty()) {
            std::vector<std::uint8_t> sec;
            uleb(sec, static_cast<std::uint32_t>(exports.size()));
            for (const auto& ex : exports) {
                str(sec, ex.name);
                sec.push_back(ex.kind);
                uleb(sec, ex.index);
            }
            section(out, 7, sec);
        }

        if (!funcs.empty()) {
            std::vector<std::uint8_t> sec;
            uleb(sec, static_cast<std::uint32_t>(funcs.size()));
            for (const auto& f : funcs) {
                std::vector<std::uint8_t> fn;
                uleb(fn, static_cast<std::uint32_t>(f.locals.size()));
                for (auto l : f.locals) {
                    uleb(fn, 1);
                    fn.push_back(l);
                }
                fn.insert(fn.end(), f.body.begin(), f.body.end());
                fn.push_back(0x0B); // end
                uleb(sec, static_cast<std::uint32_t>(fn.size()));
                sec.insert(sec.end(), fn.begin(), fn.end());
            }
            section(out, 10, sec);
        }

        if (!data.empty()) {
            std::vector<std::uint8_t> sec;
            uleb(sec, static_cast<std::uint32_t>(data.size()));
            for (const auto& d : data) {
                sec.push_back(0x00); // active, memory 0
                i32_const(sec, static_cast<std::int32_t>(d.offset));
                sec.push_back(0x0B); // end expr
                uleb(sec, static_cast<std::uint32_t>(d.bytes.size()));
                sec.insert(sec.end(), d.bytes.begin(), d.bytes.end());
            }
            section(out, 11, sec);
        }

        return out;
    }
};

void test_magic_detection()
{
    const std::uint8_t wasm_bytes[] = {0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00};
    const std::uint8_t py_bytes[] = {'d', 'e', 'f', ' ', 'f', '(', ')', ':'};
    check(tickforge::wasm::is_wasm_binary(wasm_bytes));
    check(!tickforge::wasm::is_wasm_binary(py_bytes));
    check(!tickforge::wasm::is_wasm_binary(std::span<const std::uint8_t>(wasm_bytes, 3)));
}

void test_abi_and_orders()
{
    WasmBuilder b;
    const auto ty_init = b.add_type({}, {WasmBuilder::I32});
    const auto ty_on_market = b.add_type({WasmBuilder::I32}, {WasmBuilder::I32});
    const auto ty_set_next = b.add_type({WasmBuilder::I64}, {});
    const auto ty_ii_i = b.add_type({WasmBuilder::I32, WasmBuilder::I32}, {WasmBuilder::I32});
    const auto ty_iiii_i = b.add_type({WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::I32},
                                      {WasmBuilder::I32});
    const auto ty_iiI_I = b.add_type({WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::I64}, {WasmBuilder::I64});
    const auto ty_iiF_F = b.add_type({WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::F64}, {WasmBuilder::F64});
    const auto ty_i_F = b.add_type({WasmBuilder::I32}, {WasmBuilder::F64});
    const auto ty_iiF_i = b.add_type({WasmBuilder::I32, WasmBuilder::I32}, {WasmBuilder::F64});
    const auto ty_place_mkt_f64 = b.add_type(
        {WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::F64, WasmBuilder::F64, WasmBuilder::I32},
        {WasmBuilder::I64});
    const auto ty_place_lmt_atoms = b.add_type(
        {WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::I64, WasmBuilder::I64, WasmBuilder::I32, WasmBuilder::I32},
        {WasmBuilder::I64});
    const auto ty_cancel = b.add_type({WasmBuilder::I64}, {WasmBuilder::I32});
    const auto ty_i = b.add_type({}, {WasmBuilder::I32});
    const auto ty_i_I = b.add_type({WasmBuilder::I32}, {WasmBuilder::I64});
    const auto ty_script_len = b.add_type({}, {WasmBuilder::I32});

    const auto fn_param_raw = b.add_import("env", "tf_param_raw", ty_iiii_i);
    const auto fn_param_i64 = b.add_import("env", "tf_param_i64", ty_iiI_I);
    const auto fn_param_f64 = b.add_import("env", "tf_param_f64", ty_iiF_F);
    const auto fn_param_dur = b.add_import("env", "tf_param_duration_ns", ty_iiI_I);
    const auto fn_param_ppm = b.add_import("env", "tf_param_ppm", ty_iiI_I);
    const auto fn_script_len = b.add_import("env", "tf_script_len", ty_script_len);
    const auto fn_read_script = b.add_import("env", "tf_read_script", ty_ii_i);
    const auto fn_set_status = b.add_import("env", "tf_set_status", ty_ii_i);
    const auto fn_find_inst = b.add_import("env", "tf_find_instrument", ty_ii_i);
    const auto fn_best_ask_f64 = b.add_import("env", "tf_best_ask_f64", ty_i_F);
    const auto fn_avail_f64 = b.add_import("env", "tf_asset_available_f64", ty_iiF_i);
    const auto fn_place_mkt_f64 = b.add_import("env", "tf_place_market_f64", ty_place_mkt_f64);
    const auto fn_place_lmt_atoms = b.add_import("env", "tf_place_limit_atoms", ty_place_lmt_atoms);
    const auto fn_cancel = b.add_import("env", "tf_cancel_order", ty_cancel);
    const auto fn_notice = b.add_import("env", "tf_notice", ty_ii_i);
    const auto fn_oo_count = b.add_import("env", "tf_open_order_count", ty_i);
    const auto fn_oo_id = b.add_import("env", "tf_open_order_id", ty_i_I);

    // Data strings in linear memory
    const auto k_raw = b.add_data(16, "mode");
    const auto k_i64 = b.add_data(32, "lots");
    const auto k_f64 = b.add_data(48, "buy_below");
    const auto k_dur = b.add_data(64, "window");
    const auto k_ppm = b.add_data(80, "edge");
    const auto s_status = b.add_data(96, "watching");
    const auto s_sym = b.add_data(112, "BTCUSDT");
    const auto s_usdt = b.add_data(128, "USDT");
    const auto s_notice = b.add_data(144, "hello_wasm");

    // tf_init(): read all 5 params, check script, set status, return 0
    std::vector<std::uint8_t> init_body;
    // tf_param_raw("mode", buf=512, cap=64)
    WasmBuilder::i32_const(init_body, static_cast<std::int32_t>(k_raw));
    WasmBuilder::i32_const(init_body, 4);
    WasmBuilder::i32_const(init_body, 512);
    WasmBuilder::i32_const(init_body, 64);
    WasmBuilder::call(init_body, fn_param_raw);
    init_body.push_back(0x1A); // drop

    WasmBuilder::i32_const(init_body, static_cast<std::int32_t>(k_i64));
    WasmBuilder::i32_const(init_body, 4);
    WasmBuilder::i64_const(init_body, 0);
    WasmBuilder::call(init_body, fn_param_i64);
    init_body.push_back(0x1A);

    WasmBuilder::i32_const(init_body, static_cast<std::int32_t>(k_f64));
    WasmBuilder::i32_const(init_body, 9);
    WasmBuilder::f64_const(init_body, 0.0);
    WasmBuilder::call(init_body, fn_param_f64);
    init_body.push_back(0x1A);

    WasmBuilder::i32_const(init_body, static_cast<std::int32_t>(k_dur));
    WasmBuilder::i32_const(init_body, 6);
    WasmBuilder::i64_const(init_body, 0);
    WasmBuilder::call(init_body, fn_param_dur);
    init_body.push_back(0x1A);

    WasmBuilder::i32_const(init_body, static_cast<std::int32_t>(k_ppm));
    WasmBuilder::i32_const(init_body, 4);
    WasmBuilder::i64_const(init_body, 0);
    WasmBuilder::call(init_body, fn_param_ppm);
    init_body.push_back(0x1A);

    WasmBuilder::call(init_body, fn_script_len);
    init_body.push_back(0x1A);
    WasmBuilder::i32_const(init_body, 600);
    WasmBuilder::i32_const(init_body, 64);
    WasmBuilder::call(init_body, fn_read_script);
    init_body.push_back(0x1A);

    WasmBuilder::i32_const(init_body, static_cast<std::int32_t>(s_status));
    WasmBuilder::i32_const(init_body, 8);
    WasmBuilder::call(init_body, fn_set_status);
    init_body.push_back(0x1A);

    WasmBuilder::i32_const(init_body, 0);

    // tf_on_market(inst):
    // 1. emit notice
    // 2. if open_order_count() > 0: cancel open_order_id(0)
    // 3. else if best_ask_f64(inst) <= 100.0 && asset_available_f64("USDT") > 1.0:
    //      place_market_f64(inst, buy=0, 0.002, 1.0, signal=buy(1))
    //      place_limit_atoms(inst, sell=1, 100000, 10200, post_only=1, signal=take_profit(2))
    std::vector<std::uint8_t> mkt_body;
    WasmBuilder::i32_const(mkt_body, static_cast<std::int32_t>(s_notice));
    WasmBuilder::i32_const(mkt_body, 10);
    WasmBuilder::call(mkt_body, fn_notice);
    mkt_body.push_back(0x1A);

    // Verify tf_find_instrument("BTCUSDT") == 0
    WasmBuilder::i32_const(mkt_body, static_cast<std::int32_t>(s_sym));
    WasmBuilder::i32_const(mkt_body, 7);
    WasmBuilder::call(mkt_body, fn_find_inst);
    mkt_body.push_back(0x1A);

    WasmBuilder::call(mkt_body, fn_oo_count);
    WasmBuilder::i32_const(mkt_body, 0);
    mkt_body.push_back(0x4A); // i32.gt_s
    mkt_body.push_back(0x04); // if
    mkt_body.push_back(0x40); // void
    {
        WasmBuilder::i32_const(mkt_body, 0);
        WasmBuilder::call(mkt_body, fn_oo_id);
        WasmBuilder::call(mkt_body, fn_cancel);
        mkt_body.push_back(0x1A);
    }
    mkt_body.push_back(0x05); // else
    {
        mkt_body.push_back(0x20); mkt_body.push_back(0x00); // local.get 0 (inst)
        WasmBuilder::call(mkt_body, fn_best_ask_f64);
        WasmBuilder::f64_const(mkt_body, 100.0);
        mkt_body.push_back(0x65); // f64.le
        mkt_body.push_back(0x04); mkt_body.push_back(0x40);
        {
            WasmBuilder::i32_const(mkt_body, static_cast<std::int32_t>(s_usdt));
            WasmBuilder::i32_const(mkt_body, 4);
            WasmBuilder::call(mkt_body, fn_avail_f64);
            WasmBuilder::f64_const(mkt_body, 1.0);
            mkt_body.push_back(0x64); // f64.gt
            mkt_body.push_back(0x04); mkt_body.push_back(0x40);
            {
                // market buy
                mkt_body.push_back(0x20); mkt_body.push_back(0x00);
                WasmBuilder::i32_const(mkt_body, 0); // buy
                WasmBuilder::f64_const(mkt_body, 0.002);
                WasmBuilder::f64_const(mkt_body, 1.0);
                WasmBuilder::i32_const(mkt_body, 1); // Signal::buy
                WasmBuilder::call(mkt_body, fn_place_mkt_f64);
                mkt_body.push_back(0x1A);

                // limit sell
                mkt_body.push_back(0x20); mkt_body.push_back(0x00);
                WasmBuilder::i32_const(mkt_body, 1); // sell
                WasmBuilder::i64_const(mkt_body, 100000);
                WasmBuilder::i64_const(mkt_body, 10200);
                WasmBuilder::i32_const(mkt_body, 1); // post_only
                WasmBuilder::i32_const(mkt_body, 2); // Signal::take_profit
                WasmBuilder::call(mkt_body, fn_place_lmt_atoms);
                mkt_body.push_back(0x1A);
            }
            mkt_body.push_back(0x0B);
        }
        mkt_body.push_back(0x0B);
    }
    mkt_body.push_back(0x0B);

    // Reject NaN/negative qty cleanly (must return -1 and emit no action)
    mkt_body.push_back(0x20); mkt_body.push_back(0x00);
    WasmBuilder::i32_const(mkt_body, 0);
    WasmBuilder::f64_const(mkt_body, std::numeric_limits<double>::quiet_NaN());
    WasmBuilder::f64_const(mkt_body, 1.0);
    WasmBuilder::i32_const(mkt_body, 1);
    WasmBuilder::call(mkt_body, fn_place_mkt_f64);
    mkt_body.push_back(0x1A);

    WasmBuilder::i32_const(mkt_body, 0);

    // Optional tf_set_next_order_id(i64)
    std::vector<std::uint8_t> set_next_body;

    const auto f_init = b.add_func(ty_init, {}, std::move(init_body));
    const auto f_mkt = b.add_func(ty_on_market, {}, std::move(mkt_body));
    const auto f_set_next = b.add_func(ty_set_next, {}, std::move(set_next_body));

    b.add_export_memory();
    b.add_export_func("tf_init", f_init);
    b.add_export_func("tf_on_market", f_mkt);
    b.add_export_func("tf_set_next_order_id", f_set_next);

    auto mod = tickforge::wasm::WasmEngine::instance().load_bytes("abi_test.wasm", b.build());

    tickforge::wasm::WasmStrategyConfig cfg;
    cfg.display_name = "abi_test";
    cfg.instruments = {tickforge::btcusdt_legacy_spec()};
    cfg.script_bytes = {'a', 'b', 'c'};
    cfg.params = {
        {"mode", "fast"},
        {"lots", "2"},
        {"buy_below", "100.0"},
        {"window", "5s"},
        {"edge", "0.1%"},
        {"typo_key", "unused"},
    };

    tickforge::wasm::WasmStrategy strat(cfg, mod);
    check(strat.status() == "watching");
    const auto unread = strat.unread_params();
    check(unread.size() == 1 && unread[0] == "typo_key");

    strat.set_next_order_id(42);

    tickforge::strategy::View v1{{1, 0, 0, 0}, true, tickforge::Level{9900, 1000000}, tickforge::Level{10000, 1000000},
                                 {10000000000LL, 0, 0, 0}, {}};
    const auto a1 = strat.on_market(v1);
    check(a1.size() == 3);
    check(std::get_if<tickforge::strategy::Notice>(&a1[0]) &&
          std::get<tickforge::strategy::Notice>(a1[0]).text == "hello_wasm");

    const auto* p1 = std::get_if<tickforge::strategy::Place>(&a1[1]);
    check(p1 && p1->order.id == 42 && p1->order.side == tickforge::Side::buy &&
          p1->order.type == tickforge::OrderType::market && p1->order.quantity_atoms == 200000 &&
          p1->order.max_spend_quote_atoms == 100000000LL && p1->signal == tickforge::strategy::Signal::buy);

    const auto* p2 = std::get_if<tickforge::strategy::Place>(&a1[2]);
    check(p2 && p2->order.id == 43 && p2->order.side == tickforge::Side::sell &&
          p2->order.type == tickforge::OrderType::limit && p2->order.post_only &&
          p2->order.quantity_atoms == 100000 && p2->order.limit_price_atoms == 10200 &&
          p2->signal == tickforge::strategy::Signal::take_profit);

    // Open order triggers cancel on next tick
    tickforge::strategy::View v2 = v1;
    v2.time.ordinal = 2;
    v2.open_orders = {{p2->order, 0, false}};
    const auto a2 = strat.on_market(v2);
    check(a2.size() == 2);
    const auto* c2 = std::get_if<tickforge::strategy::Cancel>(&a2[1]);
    check(c2 && c2->order_id == 43);
}

void test_errors_traps_and_memory_limits()
{
    // 1. Missing exports
    {
        WasmBuilder b;
        const auto ty_init = b.add_type({}, {WasmBuilder::I32});
        const auto f_init = b.add_func(ty_init, {}, {0x41, 0x00});
        b.add_export_memory();
        b.add_export_func("tf_init", f_init);
        auto mod = tickforge::wasm::WasmEngine::instance().load_bytes("missing_export.wasm", b.build());
        tickforge::wasm::WasmStrategyConfig cfg;
        cfg.instruments = {tickforge::btcusdt_legacy_spec()};
        bool threw = false;
        try {
            tickforge::wasm::WasmStrategy strat(cfg, mod);
        } catch (const std::runtime_error& e) {
            threw = std::string_view(e.what()).find("tf_on_market") != std::string_view::npos;
        }
        check(threw);
    }

    // 2. Trap (unreachable) in tf_on_market
    {
        WasmBuilder b;
        const auto ty_init = b.add_type({}, {WasmBuilder::I32});
        const auto ty_mkt = b.add_type({WasmBuilder::I32}, {WasmBuilder::I32});
        const auto f_init = b.add_func(ty_init, {}, {0x41, 0x00});
        const auto f_mkt = b.add_func(ty_mkt, {}, {0x00, 0x41, 0x00}); // unreachable
        b.add_export_memory();
        b.add_export_func("tf_init", f_init);
        b.add_export_func("tf_on_market", f_mkt);
        auto mod = tickforge::wasm::WasmEngine::instance().load_bytes("trap.wasm", b.build());
        tickforge::wasm::WasmStrategyConfig cfg;
        cfg.instruments = {tickforge::btcusdt_legacy_spec()};
        tickforge::wasm::WasmStrategy strat(cfg, mod);
        bool threw = false;
        try {
            tickforge::strategy::View v{{1, 0, 0, 0}, false, std::nullopt, std::nullopt, {}, {}};
            static_cast<void>(strat.on_market(v));
        } catch (const std::runtime_error& e) {
            threw = std::string_view(e.what()).find("trapped") != std::string_view::npos;
        }
        check(threw);
    }

    // 2b. No host clock or console: WAMR's libc-builtin imports (env.clock, env.printf) are
    // not linked, so a module that reaches for them cannot load or traps, never reads time.
    for (const auto* name : {"clock", "printf"}) {
        WasmBuilder b;
        const auto ty_init = b.add_type({}, {WasmBuilder::I32});
        const auto ty_mkt = b.add_type({WasmBuilder::I32}, {WasmBuilder::I32});
        const bool clock = std::string_view(name) == "clock";
        const auto ty_host = clock ? b.add_type({}, {WasmBuilder::I64})
                                   : b.add_type({WasmBuilder::I32, WasmBuilder::I32}, {WasmBuilder::I32});
        const auto fn_host = b.add_import("env", name, ty_host);
        const auto f_init = b.add_func(ty_init, {}, {0x41, 0x00});
        std::vector<std::uint8_t> mkt;
        if (!clock) { WasmBuilder::i32_const(mkt, 0); WasmBuilder::i32_const(mkt, 0); }
        WasmBuilder::call(mkt, fn_host);
        mkt.push_back(0x1A); // drop
        WasmBuilder::i32_const(mkt, 0);
        const auto f_mkt = b.add_func(ty_mkt, {}, mkt);
        b.add_export_memory();
        b.add_export_func("tf_init", f_init);
        b.add_export_func("tf_on_market", f_mkt);
        tickforge::wasm::WasmStrategyConfig cfg;
        cfg.instruments = {tickforge::btcusdt_legacy_spec()};
        bool refused = false;
        try {
            auto mod = tickforge::wasm::WasmEngine::instance().load_bytes(std::string("libc_") + name + ".wasm", b.build());
            tickforge::wasm::WasmStrategy strat(cfg, mod);
            tickforge::strategy::View v{{1, 0, 0, 0}, false, std::nullopt, std::nullopt, {}, {}};
            static_cast<void>(strat.on_market(v));
        } catch (const std::runtime_error&) {
            refused = true;
        }
        check(refused);
    }

    // 2c. An endless loop ends at the instruction budget instead of hanging the host. The
    // interpreter counts instructions, so the trap comes at the same point on every machine.
    {
        WasmBuilder b;
        const auto ty_init = b.add_type({}, {WasmBuilder::I32});
        const auto ty_mkt = b.add_type({WasmBuilder::I32}, {WasmBuilder::I32});
        const auto f_init = b.add_func(ty_init, {}, {0x41, 0x00});
        // loop br 0 end; i32.const 0
        const auto f_mkt = b.add_func(ty_mkt, {}, {0x03, 0x40, 0x0C, 0x00, 0x0B, 0x41, 0x00});
        b.add_export_memory();
        b.add_export_func("tf_init", f_init);
        b.add_export_func("tf_on_market", f_mkt);
        auto mod = tickforge::wasm::WasmEngine::instance().load_bytes("endless.wasm", b.build());
        tickforge::wasm::WasmStrategyConfig cfg;
        cfg.instruments = {tickforge::btcusdt_legacy_spec()};
        cfg.max_instructions_per_call = 100000;
        tickforge::wasm::WasmStrategy strat(cfg, mod);
        std::string message;
        for (int run = 0; run < 2; ++run) {
            try {
                tickforge::strategy::View v{{1 + run, 0, 0, 0}, false, std::nullopt, std::nullopt, {}, {}};
                static_cast<void>(strat.on_market(v));
            } catch (const std::runtime_error& e) {
                message = e.what();
            }
            check(message.find("trapped in tf_on_market: exceeded its budget of 100000 instructions per call") !=
                  std::string::npos);
            message.clear();
        }
        cfg.max_instructions_per_call = 0;
        bool refused = false;
        try { tickforge::wasm::WasmStrategy zero(cfg, mod); } catch (const std::runtime_error&) { refused = true; }
        check(refused);
    }

    // 3. Out-of-bounds pointer passed to host tf_notice
    {
        WasmBuilder b;
        const auto ty_init = b.add_type({}, {WasmBuilder::I32});
        const auto ty_mkt = b.add_type({WasmBuilder::I32}, {WasmBuilder::I32});
        const auto ty_notice = b.add_type({WasmBuilder::I32, WasmBuilder::I32}, {WasmBuilder::I32});
        const auto fn_notice = b.add_import("env", "tf_notice", ty_notice);

        std::vector<std::uint8_t> mkt;
        WasmBuilder::i32_const(mkt, 1024 * 1024); // way past 1 page
        WasmBuilder::i32_const(mkt, 64);
        WasmBuilder::call(mkt, fn_notice);
        mkt.push_back(0x1A);
        WasmBuilder::i32_const(mkt, 0);

        const auto f_init = b.add_func(ty_init, {}, {0x41, 0x00});
        const auto f_mkt = b.add_func(ty_mkt, {}, std::move(mkt));
        b.add_export_memory();
        b.add_export_func("tf_init", f_init);
        b.add_export_func("tf_on_market", f_mkt);
        auto mod = tickforge::wasm::WasmEngine::instance().load_bytes("oob_ptr.wasm", b.build());
        tickforge::wasm::WasmStrategyConfig cfg;
        cfg.instruments = {tickforge::btcusdt_legacy_spec()};
        tickforge::wasm::WasmStrategy strat(cfg, mod);
        bool threw = false;
        try {
            tickforge::strategy::View v{{1, 0, 0, 0}, false, std::nullopt, std::nullopt, {}, {}};
            static_cast<void>(strat.on_market(v));
        } catch (const std::runtime_error& e) {
            threw = std::string_view(e.what()).find("trapped") != std::string_view::npos;
        }
        check(threw);
    }

    // 4. max_memory_kb limit enforcement
    {
        WasmBuilder b;
        b.init_pages = 2; // 128 KiB
        b.max_pages = 4;
        const auto ty_init = b.add_type({}, {WasmBuilder::I32});
        const auto ty_mkt = b.add_type({WasmBuilder::I32}, {WasmBuilder::I32});
        const auto f_init = b.add_func(ty_init, {}, {0x41, 0x00});
        const auto f_mkt = b.add_func(ty_mkt, {}, {0x41, 0x00});
        b.add_export_memory();
        b.add_export_func("tf_init", f_init);
        b.add_export_func("tf_on_market", f_mkt);
        auto mod = tickforge::wasm::WasmEngine::instance().load_bytes("big_mem.wasm", b.build());
        tickforge::wasm::WasmStrategyConfig cfg;
        cfg.instruments = {tickforge::btcusdt_legacy_spec()};
        cfg.max_memory_kb = 64;
        bool threw = false;
        std::string msg;
        try {
            tickforge::wasm::WasmStrategy strat(cfg, mod);
        } catch (const std::runtime_error& e) {
            msg = e.what();
            threw = msg.find("max_memory_kb") != std::string::npos;
        }
        if (!threw) throw std::runtime_error("big_mem unexpected result: " + msg);
    }
}

void test_multithread_session_determinism()
{
    WasmBuilder b;
    const auto ty_init = b.add_type({}, {WasmBuilder::I32});
    const auto ty_mkt = b.add_type({WasmBuilder::I32}, {WasmBuilder::I32});
    const auto ty_i_I = b.add_type({WasmBuilder::I32}, {WasmBuilder::I64});
    const auto ty_place = b.add_type(
        {WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::I64, WasmBuilder::I64, WasmBuilder::I32},
        {WasmBuilder::I64});
    const auto fn_avail = b.add_import("env", "tf_book_available", b.add_type({WasmBuilder::I32}, {WasmBuilder::I32}));
    const auto fn_ask = b.add_import("env", "tf_best_ask_atoms", ty_i_I);
    const auto fn_bid = b.add_import("env", "tf_best_bid_atoms", ty_i_I);
    const auto fn_asset = b.add_import("env", "tf_asset_available_atoms",
                                       b.add_type({WasmBuilder::I32, WasmBuilder::I32}, {WasmBuilder::I64}));
    const auto fn_place = b.add_import("env", "tf_place_market_atoms", ty_place);

    const auto s_btc = b.add_data(16, "BTC");
    // Buy 100000 atoms when ask <= 10000 and BTC == 0; sell 100000 atoms when bid >= 10200 and BTC > 0.
    std::vector<std::uint8_t> mkt;
    mkt.push_back(0x20); mkt.push_back(0x00);
    WasmBuilder::call(mkt, fn_avail);
    mkt.push_back(0x04); mkt.push_back(0x40); // if available
    {
        WasmBuilder::i32_const(mkt, static_cast<std::int32_t>(s_btc));
        WasmBuilder::i32_const(mkt, 3);
        WasmBuilder::call(mkt, fn_asset);
        WasmBuilder::i64_const(mkt, 0);
        mkt.push_back(0x51); // i64.eq
        mkt.push_back(0x04); mkt.push_back(0x40);
        {
            mkt.push_back(0x20); mkt.push_back(0x00);
            WasmBuilder::call(mkt, fn_ask);
            WasmBuilder::i64_const(mkt, 10000);
            mkt.push_back(0x57); // i64.le_s
            mkt.push_back(0x04); mkt.push_back(0x40);
            {
                mkt.push_back(0x20); mkt.push_back(0x00);
                WasmBuilder::i32_const(mkt, 0);
                WasmBuilder::i64_const(mkt, 100000);
                WasmBuilder::i64_const(mkt, 1000000000LL);
                WasmBuilder::i32_const(mkt, 1);
                WasmBuilder::call(mkt, fn_place);
                mkt.push_back(0x1A);
            }
            mkt.push_back(0x0B);
        }
        mkt.push_back(0x05); // else BTC > 0
        {
            mkt.push_back(0x20); mkt.push_back(0x00);
            WasmBuilder::call(mkt, fn_bid);
            WasmBuilder::i64_const(mkt, 10200);
            mkt.push_back(0x59); // i64.ge_s
            mkt.push_back(0x04); mkt.push_back(0x40);
            {
                mkt.push_back(0x20); mkt.push_back(0x00);
                WasmBuilder::i32_const(mkt, 1);
                WasmBuilder::i64_const(mkt, 100000);
                WasmBuilder::i64_const(mkt, 0);
                WasmBuilder::i32_const(mkt, 2);
                WasmBuilder::call(mkt, fn_place);
                mkt.push_back(0x1A);
            }
            mkt.push_back(0x0B);
        }
        mkt.push_back(0x0B);
    }
    mkt.push_back(0x0B);
    WasmBuilder::i32_const(mkt, 0);

    const auto f_init = b.add_func(ty_init, {}, {0x41, 0x00});
    const auto f_mkt = b.add_func(ty_mkt, {}, std::move(mkt));
    b.add_export_memory();
    b.add_export_func("tf_init", f_init);
    b.add_export_func("tf_on_market", f_mkt);

    const auto temp_wasm = std::filesystem::temp_directory_path() / "tickforge_test_mt.wasm";
    {
        const auto bytes = b.build();
        std::ofstream out(temp_wasm, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    check(tickforge::wasm::is_wasm_file(temp_wasm));

    const auto run_one = [&]() -> std::int64_t {
        tickforge::engine::SessionConfig sc;
        sc.execution.instrument = tickforge::btcusdt_legacy_spec();
        sc.execution.fee_ppm = 1000;
        sc.execution.maker_fee_ppm = 1000;
        sc.execution.stale_after_ns = 1000000000LL;
        sc.initial_quote_atoms = 10000000000LL;

        tickforge::wasm::WasmStrategyConfig wcfg;
        wcfg.wasm_path = temp_wasm;
        wcfg.instruments = {sc.execution.instrument};

        tickforge::engine::SessionObserver obs;
        auto strat = std::make_unique<tickforge::wasm::WasmStrategy>(wcfg);
        tickforge::engine::Session session(sc, std::move(strat), obs);

        tickforge::MarketEvent e1{};
        e1.time = {1, 0, 0, 0};
        e1.data = tickforge::BookSnapshot{1, {{9900, 1000000}}, {{10000, 1000000}}};
        tickforge::MarketEvent e2{};
        e2.time = {2, 0, 0, 100};
        e2.data = tickforge::BookSnapshot{2, {{10200, 1000000}}, {{10300, 1000000}}};

        session.on_event(e1);
        session.on_event(e2);
        session.finish();
        return session.account().position().realized_pnl_quote;
    };

    const auto expected_pnl = run_one();
    check(expected_pnl == 179800);

    constexpr int kThreads = 8;
    std::vector<std::int64_t> pnls(kThreads, 0);
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t]() {
            for (int iter = 0; iter < 5; ++iter)
                pnls[t] = run_one();
        });
    }
    for (auto& th : threads) th.join();
    for (int t = 0; t < kThreads; ++t) check(pnls[t] == expected_pnl);

    std::error_code ec;
    std::filesystem::remove(temp_wasm, ec);
}

void test_runtime_resolver()
{
    const auto base = std::filesystem::temp_directory_path() / "tickforge_resolver_test";
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base / "rt1");
    std::filesystem::create_directories(base / "rt2");

    const std::uint8_t valid_wasm[] = {0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00};
    {
        std::ofstream f(base / "rt1" / "alpha.wasm", std::ios::binary);
        f.write(reinterpret_cast<const char*>(valid_wasm), sizeof(valid_wasm));
    }
    {
        std::ofstream f(base / "rt1" / "beta.wasm", std::ios::binary);
        f.write(reinterpret_cast<const char*>(valid_wasm), sizeof(valid_wasm));
    }
    {
        std::ofstream f(base / "rt1" / "alpha.toml");
        f << "version = 1\nname = \"alpha\"\nwasm = \"alpha.wasm\"\nextensions = [\".alp\"]\ndefault_memory_kb = 12288\n";
    }

    // 1. Manifest resolution
    {
        const auto m = tickforge::wasm::resolve_script_runtime(base / "strat.alp", {base / "rt1"});
        check(m.name == "alpha" && m.default_memory_kb == 12288 &&
              m.wasm_path.filename() == "alpha.wasm");
    }

    // 2. Fallback <ext>.wasm convention
    {
        const auto m = tickforge::wasm::resolve_script_runtime(base / "strat.beta", {base / "rt1"});
        check(m.name == "beta" && m.manifest_path.empty() && m.wasm_path.filename() == "beta.wasm");
    }

    // 3. Missing runtime error
    {
        bool threw = false;
        try {
            static_cast<void>(tickforge::wasm::resolve_script_runtime(base / "strat.unknown", {base / "rt1"}));
        } catch (const std::runtime_error& e) {
            threw = std::string_view(e.what()).find("no guest runtime found") != std::string_view::npos;
        }
        check(threw);
    }

    // 4. Duplicate extension conflict inside same directory
    {
        {
            std::ofstream f(base / "rt1" / "dup.toml");
            f << "version = 1\nname = \"dup\"\nwasm = \"beta.wasm\"\nextensions = [\".alp\"]\n";
        }
        bool threw = false;
        try {
            static_cast<void>(tickforge::wasm::resolve_script_runtime(base / "strat.alp", {base / "rt1"}));
        } catch (const std::runtime_error& e) {
            threw = std::string_view(e.what()).find("duplicate runtime manifest") != std::string_view::npos;
        }
        check(threw);
    }

    std::filesystem::remove_all(base, ec);
}

void test_instance_ownership_and_step_alignment()
{
    // 1. Direct WasmModule::instantiate retains ownership even if caller drops shared_ptr<const WasmModule>.
    WasmBuilder b;
    const auto ty_init = b.add_type({}, {WasmBuilder::I32});
    const auto ty_mkt = b.add_type({WasmBuilder::I32}, {WasmBuilder::I32});
    const auto fn_qty_step = b.add_import("env", "tf_instrument_qty_step_atoms",
                                          b.add_type({WasmBuilder::I32}, {WasmBuilder::I64}));
    const auto fn_cost_f64 = b.add_import("env", "tf_asset_cost_basis_f64",
                                          b.add_type({WasmBuilder::I32, WasmBuilder::I32}, {WasmBuilder::F64}));
    const auto fn_mkt_f64 = b.add_import(
        "env", "tf_place_market_f64",
        b.add_type({WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::F64, WasmBuilder::F64, WasmBuilder::I32},
                   {WasmBuilder::I64}));
    const auto fn_lmt_f64 = b.add_import(
        "env", "tf_place_limit_f64",
        b.add_type({WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::F64, WasmBuilder::F64,
                    WasmBuilder::I32, WasmBuilder::I32},
                   {WasmBuilder::I64}));
    const auto s_eth = b.add_data(16, "ETH");

    std::vector<std::uint8_t> init_body;
    WasmBuilder::i32_const(init_body, 0);

    std::vector<std::uint8_t> mkt_body;
    // Verify tf_instrument_qty_step_atoms(0) reflects configured step (1000 atoms)
    WasmBuilder::i32_const(mkt_body, 0);
    WasmBuilder::call(mkt_body, fn_qty_step);
    WasmBuilder::i64_const(mkt_body, 1000);
    mkt_body.push_back(0x51); // i64.eq
    mkt_body.push_back(0x04); mkt_body.push_back(0x40);
    {
        // Verify tf_asset_cost_basis_f64("ETH") uses home_decimals = 6 (2500000 atoms -> 2.5)
        WasmBuilder::i32_const(mkt_body, static_cast<std::int32_t>(s_eth));
        WasmBuilder::i32_const(mkt_body, 3);
        WasmBuilder::call(mkt_body, fn_cost_f64);
        WasmBuilder::f64_const(mkt_body, 2.5);
        mkt_body.push_back(0x61); // f64.eq
        mkt_body.push_back(0x04); mkt_body.push_back(0x40);
        {
            // Market buy 0.00033333 (33333 atoms) with step=1000 and market_step=400 -> lcm(1000,400)=2000 -> 32000 atoms
            WasmBuilder::i32_const(mkt_body, 0);
            WasmBuilder::i32_const(mkt_body, 0);
            WasmBuilder::f64_const(mkt_body, 0.00033333);
            WasmBuilder::f64_const(mkt_body, 10.0);
            WasmBuilder::i32_const(mkt_body, 1);
            WasmBuilder::call(mkt_body, fn_mkt_f64);
            mkt_body.push_back(0x1A);

            // Limit buy 0.00033333 (33333 atoms) with step=1000 -> 33000 atoms
            WasmBuilder::i32_const(mkt_body, 0);
            WasmBuilder::i32_const(mkt_body, 0);
            WasmBuilder::f64_const(mkt_body, 0.00033333);
            WasmBuilder::f64_const(mkt_body, 100.0);
            WasmBuilder::i32_const(mkt_body, 1);
            WasmBuilder::i32_const(mkt_body, 1);
            WasmBuilder::call(mkt_body, fn_lmt_f64);
            mkt_body.push_back(0x1A);
        }
        mkt_body.push_back(0x0B);
    }
    mkt_body.push_back(0x0B);
    WasmBuilder::i32_const(mkt_body, 0);

    const auto f_init = b.add_func(ty_init, {}, std::move(init_body));
    const auto f_mkt = b.add_func(ty_mkt, {}, std::move(mkt_body));
    b.add_export_memory();
    b.add_export_func("tf_init", f_init);
    b.add_export_func("tf_on_market", f_mkt);

    auto bytes = b.build();
    {
        tickforge::wasm::WasmModule::InstanceHandle standalone;
        {
            auto temp_mod = tickforge::wasm::WasmEngine::instance().load_bytes("own_test.wasm", bytes);
            standalone = temp_mod->instantiate(1024);
            check(standalone.owner != nullptr);
        }
        // temp_mod went out of scope here; standalone.owner must still keep WasmModule alive safely.
        check(standalone.owner.use_count() == 1);
    }

    auto spec = tickforge::btcusdt_legacy_spec();
    spec.market_step_atoms = 400; // lcm(1000, 400) == 2000
    tickforge::wasm::WasmStrategyConfig cfg;
    cfg.display_name = "step_test";
    cfg.instruments = {spec};
    cfg.quantity_steps_atoms = {1000};
    cfg.home_decimals = 6;

    auto mod = tickforge::wasm::WasmEngine::instance().load_bytes("step_test.wasm", std::move(bytes));
    tickforge::wasm::WasmStrategy strat(cfg, mod);

    tickforge::strategy::View view{{1, 0, 0, 0}, true, tickforge::Level{9900, 1000000}, tickforge::Level{10000, 1000000},
                                   {1000000000LL, 0, 0, 0}, {}};
    view.assets.emplace("ETH", tickforge::accounting::AssetHolding{100000000LL, 0, 2500000LL, 8});

    const auto actions = strat.on_market(view);
    check(actions.size() == 2);
    const auto* mkt_place = std::get_if<tickforge::strategy::Place>(&actions[0]);
    const auto* lmt_place = std::get_if<tickforge::strategy::Place>(&actions[1]);
    check(mkt_place && mkt_place->order.quantity_atoms == 32000);
    check(lmt_place && lmt_place->order.quantity_atoms == 33000);
}

void test_wasi_sandbox_stubs()
{
    // 1. _initialize runs before tf_init; clock_time_get, random_get, and fd_write are deterministic.
    {
        WasmBuilder b;
        const auto ty_void = b.add_type({}, {});
        const auto ty_init = b.add_type({}, {WasmBuilder::I32});
        const auto ty_mkt = b.add_type({WasmBuilder::I32}, {WasmBuilder::I32});
        const auto ty_clock = b.add_type({WasmBuilder::I32, WasmBuilder::I64, WasmBuilder::I32}, {WasmBuilder::I32});
        const auto ty_rand = b.add_type({WasmBuilder::I32, WasmBuilder::I32}, {WasmBuilder::I32});
        const auto ty_fdwrite = b.add_type(
            {WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::I32}, {WasmBuilder::I32});
        const auto ty_place = b.add_type(
            {WasmBuilder::I32, WasmBuilder::I32, WasmBuilder::I64, WasmBuilder::I64, WasmBuilder::I32},
            {WasmBuilder::I64});
        const auto ty_fail = b.add_type({WasmBuilder::I32, WasmBuilder::I32}, {});

        const auto fn_clock = b.add_import("wasi_snapshot_preview1", "clock_time_get", ty_clock);
        const auto fn_rand = b.add_import("wasi_snapshot_preview1", "random_get", ty_rand);
        const auto fn_fdwrite = b.add_import("wasi_snapshot_preview1", "fd_write", ty_fdwrite);
        const auto fn_place = b.add_import("env", "tf_place_market_atoms", ty_place);
        const auto fn_fail = b.add_import("env", "tf_fail", ty_fail);

        const auto err_init = b.add_data(16, "init_order");
        const auto err_clk = b.add_data(32, "init_clock");
        const auto err_fd1 = b.add_data(48, "fd1");
        const auto err_fd3 = b.add_data(64, "fd3");
        static_cast<void>(b.add_data(256, "hello"));
        // iovec at 200: {offset=256, len=5}
        {
            std::vector<std::uint8_t> iov(8, 0);
            const std::uint32_t ptr = 256;
            const std::uint32_t len = 5;
            std::memcpy(iov.data(), &ptr, 4);
            std::memcpy(iov.data() + 4, &len, 4);
            b.data.push_back({200, std::move(iov)});
        }

        auto emit_fail_if_nz = [&](std::vector<std::uint8_t>& code, std::uint32_t msg_ptr, std::int32_t msg_len) {
            code.push_back(0x04);
            code.push_back(0x40);
            WasmBuilder::i32_const(code, static_cast<std::int32_t>(msg_ptr));
            WasmBuilder::i32_const(code, msg_len);
            WasmBuilder::call(code, fn_fail);
            code.push_back(0x0B);
        };

        // _initialize(): store 0x12345678 at addr 1024
        std::vector<std::uint8_t> initialize_body;
        WasmBuilder::i32_const(initialize_body, 1024);
        WasmBuilder::i32_const(initialize_body, 0x12345678);
        initialize_body.insert(initialize_body.end(), {0x36, 0x02, 0x00}); // i32.store

        // tf_init(): verify addr 1024 == 0x12345678 and clock_time_get == 0
        std::vector<std::uint8_t> init_body;
        WasmBuilder::i32_const(init_body, 1024);
        init_body.insert(init_body.end(), {0x28, 0x02, 0x00}); // i32.load
        WasmBuilder::i32_const(init_body, 0x12345678);
        init_body.push_back(0x47); // i32.ne
        emit_fail_if_nz(init_body, err_init, 10);

        WasmBuilder::i32_const(init_body, 0);
        WasmBuilder::i64_const(init_body, 0);
        WasmBuilder::i32_const(init_body, 1040);
        WasmBuilder::call(init_body, fn_clock);
        emit_fail_if_nz(init_body, err_clk, 10);

        WasmBuilder::i32_const(init_body, 1040);
        init_body.insert(init_body.end(), {0x29, 0x03, 0x00}); // i64.load
        WasmBuilder::i64_const(init_body, 1);
        init_body.push_back(0x52); // i64.ne
        emit_fail_if_nz(init_body, err_clk, 10);
        WasmBuilder::i32_const(init_body, 0);

        // tf_on_market(inst):
        // 1. clock_time_get -> place order #1 with qty_atoms = elapsed_ns
        // 2. random_get(1056, 16) -> place order #2 with masked positive r0, r1
        // 3. fd_write(1, 200, 1, 1080) -> rc==0 && nwritten==5
        // 4. fd_write(3, 200, 1, 1080) -> rc==8 (EBADF)
        std::vector<std::uint8_t> mkt_body;
        WasmBuilder::i32_const(mkt_body, 0);
        WasmBuilder::i64_const(mkt_body, 0);
        WasmBuilder::i32_const(mkt_body, 1040);
        WasmBuilder::call(mkt_body, fn_clock);
        mkt_body.push_back(0x1A); // drop

        WasmBuilder::i32_const(mkt_body, 0);
        WasmBuilder::i32_const(mkt_body, 0);
        WasmBuilder::i32_const(mkt_body, 1040);
        mkt_body.insert(mkt_body.end(), {0x29, 0x03, 0x00}); // clock_ns
        WasmBuilder::i64_const(mkt_body, 0);
        WasmBuilder::i32_const(mkt_body, 1);
        WasmBuilder::call(mkt_body, fn_place);
        mkt_body.push_back(0x1A);

        WasmBuilder::i32_const(mkt_body, 1056);
        WasmBuilder::i32_const(mkt_body, 16);
        WasmBuilder::call(mkt_body, fn_rand);
        mkt_body.push_back(0x1A);

        WasmBuilder::i32_const(mkt_body, 0);
        WasmBuilder::i32_const(mkt_body, 0);
        WasmBuilder::i32_const(mkt_body, 1056);
        mkt_body.insert(mkt_body.end(), {0x29, 0x03, 0x00});
        WasmBuilder::i64_const(mkt_body, 0x7FFFFFFFFFFFFFFFLL);
        mkt_body.push_back(0x83); // i64.and
        WasmBuilder::i64_const(mkt_body, 1);
        mkt_body.push_back(0x84); // i64.or
        WasmBuilder::i32_const(mkt_body, 1064);
        mkt_body.insert(mkt_body.end(), {0x29, 0x03, 0x00});
        WasmBuilder::i64_const(mkt_body, 0x7FFFFFFFFFFFFFFFLL);
        mkt_body.push_back(0x83); // i64.and
        WasmBuilder::i64_const(mkt_body, 1);
        mkt_body.push_back(0x84); // i64.or
        WasmBuilder::i32_const(mkt_body, 1);
        WasmBuilder::call(mkt_body, fn_place);
        mkt_body.push_back(0x1A);

        WasmBuilder::i32_const(mkt_body, 1);
        WasmBuilder::i32_const(mkt_body, 200);
        WasmBuilder::i32_const(mkt_body, 1);
        WasmBuilder::i32_const(mkt_body, 1080);
        WasmBuilder::call(mkt_body, fn_fdwrite);
        emit_fail_if_nz(mkt_body, err_fd1, 3);
        WasmBuilder::i32_const(mkt_body, 1080);
        mkt_body.insert(mkt_body.end(), {0x28, 0x02, 0x00});
        WasmBuilder::i32_const(mkt_body, 5);
        mkt_body.push_back(0x47); // i32.ne
        emit_fail_if_nz(mkt_body, err_fd1, 3);

        WasmBuilder::i32_const(mkt_body, 3);
        WasmBuilder::i32_const(mkt_body, 200);
        WasmBuilder::i32_const(mkt_body, 1);
        WasmBuilder::i32_const(mkt_body, 1080);
        WasmBuilder::call(mkt_body, fn_fdwrite);
        WasmBuilder::i32_const(mkt_body, 8);
        mkt_body.push_back(0x47); // i32.ne
        emit_fail_if_nz(mkt_body, err_fd3, 3);

        WasmBuilder::i32_const(mkt_body, 0);

        const auto f_initialize = b.add_func(ty_void, {}, std::move(initialize_body));
        const auto f_init = b.add_func(ty_init, {}, std::move(init_body));
        const auto f_mkt = b.add_func(ty_mkt, {}, std::move(mkt_body));
        b.add_export_memory();
        b.add_export_func("_initialize", f_initialize);
        b.add_export_func("tf_init", f_init);
        b.add_export_func("tf_on_market", f_mkt);

        auto mod = tickforge::wasm::WasmEngine::instance().load_bytes("wasi_stubs.wasm", b.build());
        tickforge::wasm::WasmStrategyConfig cfg;
        cfg.display_name = "wasi_stubs";
        cfg.instruments = {tickforge::btcusdt_legacy_spec()};

        tickforge::wasm::WasmStrategy s1(cfg, mod);
        tickforge::wasm::WasmStrategy s2(cfg, mod);

        tickforge::strategy::View view{{1, 0, 0, 1234567890LL}, false, std::nullopt, std::nullopt, {}, {}};
        const auto a1 = s1.on_market(view);
        const auto a2 = s2.on_market(view);
        check(a1.size() == 2 && a2.size() == 2);
        const auto* clk1 = std::get_if<tickforge::strategy::Place>(&a1[0]);
        const auto* clk2 = std::get_if<tickforge::strategy::Place>(&a2[0]);
        check(clk1 && clk1->order.quantity_atoms == 1234567890LL);
        check(clk2 && clk2->order.quantity_atoms == 1234567890LL);

        const auto* rnd1 = std::get_if<tickforge::strategy::Place>(&a1[1]);
        const auto* rnd2 = std::get_if<tickforge::strategy::Place>(&a2[1]);
        check(rnd1 && rnd2);
        check(rnd1->order.quantity_atoms == rnd2->order.quantity_atoms);
        check(rnd1->order.max_spend_quote_atoms == rnd2->order.max_spend_quote_atoms);
        check(rnd1->order.quantity_atoms != rnd1->order.max_spend_quote_atoms);

        // Subsequent random_get call advances deterministic stream
        const auto a1_next = s1.on_market(view);
        const auto* rnd1_next = std::get_if<tickforge::strategy::Place>(&a1_next[1]);
        check(rnd1_next && rnd1_next->order.quantity_atoms != rnd1->order.quantity_atoms);
    }

    // 2. Trap in _initialize propagates cleanly
    {
        WasmBuilder b;
        const auto ty_void = b.add_type({}, {});
        const auto ty_init = b.add_type({}, {WasmBuilder::I32});
        const auto ty_mkt = b.add_type({WasmBuilder::I32}, {WasmBuilder::I32});
        const auto f_initialize = b.add_func(ty_void, {}, {0x00}); // unreachable
        const auto f_init = b.add_func(ty_init, {}, {0x41, 0x00});
        const auto f_mkt = b.add_func(ty_mkt, {}, {0x41, 0x00});
        b.add_export_memory();
        b.add_export_func("_initialize", f_initialize);
        b.add_export_func("tf_init", f_init);
        b.add_export_func("tf_on_market", f_mkt);

        auto mod = tickforge::wasm::WasmEngine::instance().load_bytes("init_trap.wasm", b.build());
        tickforge::wasm::WasmStrategyConfig cfg;
        cfg.instruments = {tickforge::btcusdt_legacy_spec()};
        bool threw = false;
        try {
            tickforge::wasm::WasmStrategy strat(cfg, mod);
        } catch (const std::runtime_error& e) {
            threw = std::string_view(e.what()).find("trapped in _initialize") != std::string_view::npos;
        }
        check(threw);
    }

    // 3. proc_exit traps cleanly without terminating the host process
    {
        WasmBuilder b;
        const auto ty_init = b.add_type({}, {WasmBuilder::I32});
        const auto ty_mkt = b.add_type({WasmBuilder::I32}, {WasmBuilder::I32});
        const auto fn_exit = b.add_import("wasi_snapshot_preview1", "proc_exit", b.add_type({WasmBuilder::I32}, {}));

        std::vector<std::uint8_t> mkt_body;
        WasmBuilder::i32_const(mkt_body, 42);
        WasmBuilder::call(mkt_body, fn_exit);
        WasmBuilder::i32_const(mkt_body, 0);

        const auto f_init = b.add_func(ty_init, {}, {0x41, 0x00});
        const auto f_mkt = b.add_func(ty_mkt, {}, std::move(mkt_body));
        b.add_export_memory();
        b.add_export_func("tf_init", f_init);
        b.add_export_func("tf_on_market", f_mkt);

        auto mod = tickforge::wasm::WasmEngine::instance().load_bytes("proc_exit.wasm", b.build());
        tickforge::wasm::WasmStrategyConfig cfg;
        cfg.instruments = {tickforge::btcusdt_legacy_spec()};
        tickforge::wasm::WasmStrategy strat(cfg, mod);

        bool threw = false;
        try {
            tickforge::strategy::View view{{1, 0, 0, 0}, false, std::nullopt, std::nullopt, {}, {}};
            static_cast<void>(strat.on_market(view));
        } catch (const std::runtime_error& e) {
            threw = std::string_view(e.what()).find("guest called proc_exit(42)") != std::string_view::npos;
        }
        check(threw);
    }
}

void test_cached_module_shutdown()
{
    // Construct this owner before the engine so it releases its module after the engine exits.
    static std::shared_ptr<const tickforge::wasm::WasmModule> uncached_module;
    const auto path = std::filesystem::path("cached_module_shutdown.wasm");
    const auto bytes = WasmBuilder{}.build();
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        out.close();
    }
    auto& engine = tickforge::wasm::WasmEngine::instance();
    uncached_module = engine.load_bytes("uncached_shutdown.wasm", bytes);
    const auto module = engine.load_file(path);
    check(engine.load_file(path) == module);
    std::filesystem::remove(path);
    // Leave the cached module for the engine to unload at process exit.
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--cached-module-shutdown") {
            test_cached_module_shutdown();
            return 0;
        }
        test_magic_detection();
        test_abi_and_orders();
        test_errors_traps_and_memory_limits();
        test_multithread_session_determinism();
        test_runtime_resolver();
        test_instance_ownership_and_step_alignment();
        test_wasi_sandbox_stubs();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "wasm_tests error: %s\n", e.what());
        return 1;
    }
    return 0;
}
