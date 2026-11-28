#pragma once

#include <span>

struct NativeSymbol;

namespace tickforge::wasm::detail {
std::span<NativeSymbol> host_native_symbols();
std::span<NativeSymbol> wasi_native_symbols();
} // namespace tickforge::wasm::detail
