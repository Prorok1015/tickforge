# TickForge Rust Strategy SDK (`wasm32-unknown-unknown`)

Write high-performance deterministic strategies in Rust compiled to `.wasm` with zero WASI/OS dependencies.

## Build

```sh
rustup target add wasm32-unknown-unknown
cargo build --release --target wasm32-unknown-unknown
```

The compiled module will be at:
`target/wasm32-unknown-unknown/release/tickforge_rust_strategy_example.wasm`

## Run

Point `[strategy] file = "..."` or `wasm = "..."` in your TOML config at the compiled `.wasm` file:

```sh
tickforge strategy examples/threshold-market.csv --config examples/wasm-strategy.toml
```

See `src/tickforge.rs` for the full Host ABI wrapper and `src/lib.rs` for a complete threshold strategy example.
