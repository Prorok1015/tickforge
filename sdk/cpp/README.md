# TickForge C / C++ WebAssembly Strategy SDK

Build zero-dependency `.wasm` strategies using Clang targeting `wasm32-unknown-unknown` and the single-header `include/tickforge_wasm_api.h`.

## Build (`clang++` + `lld`)

```sh
clang++ --target=wasm32-unknown-unknown -std=c++20 -O2 -nostdlib \
    -Wl,--no-entry -Wl,--export=tf_init -Wl,--export=tf_on_market \
    -o my_strategy.wasm example_threshold.cpp
```

> Note: When using `-nostdlib`, avoid standard library allocations/globals or link a `wasm32` freestanding allocator / WASI-free libc. For richer stateful strategies with collections and formatting, prefer the [Rust SDK](../rust/README.md) or [Python SDK](../python/README.md).

## Run

```sh
tickforge strategy examples/threshold-market.csv --config my-cpp-wasm.toml
```
