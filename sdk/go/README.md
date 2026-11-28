# TickForge Go Strategy SDK (Zero-Toolchain & Compiled WASM)

`tickforge` supports Go strategies in **two** interchangeable modes using the exact same `tickforge_strategy/tf` API:

1. **Zero-toolchain `.go` scripts (`runtimes/go.wasm` + `runtimes/go.toml`):** drop a plain `.go` file into `[strategy] file = "my_strategy.go"` and run immediately — no Go compiler required.
2. **Compiled Go WebAssembly (`.wasm`):** compile your Go strategy to native WebAssembly (`GOOS=wasip1 GOARCH=wasm`) with standard Go 1.24+ or TinyGo for full Go language & standard library support inside `tickforge`'s deterministic WASI sandbox.

---

## IDE Autocomplete (VS Code / GoLand / `gopls`)

`go.work` at the repository root (and in release archives) wires `sdk/go` automatically, and `sdk/go/tf/abi_stub.go` provides pure-Go build-tag stubs (`//go:build !wasm`). Open the workspace in VS Code with the **Go (`golang.go`)** extension to get full `gopls` autocomplete and type checking for `import "tickforge_strategy/tf"` without changing your host `GOOS`/`GOARCH`.

---

## Option 1: Zero-Toolchain `.go` Script

1. Copy `sdk/go/threshold_template.go` (or write a `.go` file importing `"tickforge_strategy/tf"`):

```go
package main

import (
	"fmt"
	"math"
	"tickforge_strategy/tf"
)

var (
	buyBelow  float64
	sellAbove float64
	qty       float64
	budget    float64
)

//go:wasmexport tf_init
func tf_init() int32 {
	buyBelow = tf.ParamF64("buy_below")
	sellAbove = tf.ParamF64("sell_above")
	qty = tf.ParamF64("quantity")
	budget = tf.ParamF64("buy_budget")
	tf.SetStatus(fmt.Sprintf("waiting: buy <= %.2f, sell >= %.2f", buyBelow, sellAbove))
	return 0
}

//go:wasmexport tf_on_market
func tf_on_market(inst int32) int32 {
	if !tf.BookAvailable(inst) || tf.OpenOrderCount() > 0 {
		return 0
	}
	held := tf.Available("BTC")
	ask := tf.BestAsk(inst)
	bid := tf.BestBid(inst)
	if held == 0.0 && tf.BuysAllowed() && ask > 0.0 && ask <= buyBelow {
		tf.BuyMarket(inst, qty, math.Min(budget, tf.Available("USDT")))
	} else if held > 0.0 && tf.SellsAllowed() && bid >= sellAbove {
		tf.SellMarket(inst, math.Min(qty, held))
	}
	return 0
}

func main() {}
```

2. Point a TOML config at your `.go` file:

```toml
[strategy]
file = "my_strategy.go"
buy_below = "100.00"
sell_above = "102.00"
quantity = "0.002"
buy_budget = "10"
```

3. Run with `tickforge strategy`, `tickforge live`, `tickforge optimize`, or `tickforge compare`:

```sh
tickforge strategy examples/threshold-market.csv --config examples/go-strategy.toml
```

---

## Option 2: Compile Go to `.wasm` (Go 1.24+ or TinyGo)

The exact same `threshold_template.go` compiles directly to a deterministic `.wasm` module:

### Standard Go (1.24+)

```sh
cd sdk/go
GOOS=wasip1 GOARCH=wasm go build -buildmode=c-shared -o my_strategy.wasm .
```

### TinyGo

```sh
cd sdk/go
tinygo build -target=wasip1 -buildmode=c-shared -o my_strategy.wasm .
```

### Run the Compiled `.wasm`

Point `[strategy] file = "my_strategy.wasm"` (or `wasm = "..."`) in your TOML config. Standard Go's runtime allocator typically needs more than the 4096 KiB default linear-memory limit, so set `max_memory_kb` (for example `16384` or `32768`):

```toml
[strategy]
file = "my_strategy.wasm"
max_memory_kb = 16384
buy_below = "100.00"
sell_above = "102.00"
quantity = "0.002"
buy_budget = "10"
```

> **Deterministic Sandbox:** `tickforge` provides sealed, deterministic `wasi_snapshot_preview1` stubs (`WAMR_BUILD_LIBC_WASI` remains `0`). `clock_time_get` reads the recorded monotonic `receive_elapsed_ns`, `random_get` uses a seeded per-instance deterministic PRNG, `fd_write` to stdout/stderr is discarded silently, filesystem/socket calls return `EBADF`/`ENOSYS`, and `proc_exit` traps cleanly without terminating the host.

---

## `tf` Package Reference

### Config Parameters (call in `tf_init` — unread TOML keys are rejected!)
- `tf.Param(key, defaultVal...)` / `tf.ParamStr(key, defaultVal...) string`
- `tf.ParamInt(key, defaultVal...) int` / `tf.ParamI64(key, defaultVal...) int64`
- `tf.ParamFloat(key, defaultVal...) float64` / `tf.ParamF64(key, defaultVal...) float64`
- `tf.ParamDurationNs(key, defaultVal...) int64` (parses `"60s"`, `"5min"`, `"100ms"`, `"500ns"`)
- `tf.ParamPpm(key, defaultVal...) int64` (parses `"0.15%"` -> `1500` ppm)

### Instruments & Fees
- `tf.InstrumentCount() int32`, `tf.TargetInstrument() int32`, `tf.FindInstrument(symbol) int32`
- `tf.InstrumentPriceScale(inst)`, `tf.InstrumentQtyScale(inst)`, `tf.InstrumentQuoteScale(inst)` (`int64`)
- `tf.InstrumentPriceTickAtoms(inst)`, `tf.InstrumentQtyStepAtoms(inst)` (`int64`)
- `tf.FeePpm() int64`, `tf.MakerFeePpm() int64`

### Market State & Wallet
- `tf.NowNs() int64` (monotonic elapsed nanoseconds; no system clock)
- `tf.Ordinal() int64`
- `tf.BookAvailable(inst) bool`
- `tf.BestBid(inst)`, `tf.BestAsk(inst)`, `tf.BestBidQty(inst)`, `tf.BestAskQty(inst)` (`float64`)
- `tf.BestBidAtoms(inst)`, `tf.BestAskAtoms(inst)`, `tf.BestBidQtyAtoms(inst)`, `tf.BestAskQtyAtoms(inst)` (`int64`)
- `tf.BuysAllowed() bool`, `tf.SellsAllowed() bool`
- `tf.Available(asset) float64`, `tf.AvailableAtoms(asset) int64`, `tf.CostBasis(asset) float64`
- `tf.OpenOrderCount() int32`, `tf.OpenOrderID(i)`, `tf.OpenOrderSide(i)`, `tf.OpenOrderInstrument(i)`, `tf.OpenOrderPrice(i)`, `tf.OpenOrderQty(i)`

### Orders & Diagnostics
- `tf.BuyMarket(inst, qty, maxSpend, signal...) int64`
- `tf.SellMarket(inst, qty, signal...) int64`
- `tf.BuyLimit(inst, qty, price, postOnly, signal...) int64`
- `tf.SellLimit(inst, qty, price, postOnly, signal...) int64`
- `tf.PlaceMarket(inst, side, qty, maxSpend, signal...) int64` / `tf.PlaceMarketAtoms(...)`
- `tf.PlaceLimit(inst, side, qty, price, postOnly, signal...) int64` / `tf.PlaceLimitAtoms(...)`
- `tf.Cancel(orderID) bool`
- `tf.Notice(text) int32` / `tf.SetStatus(text) int32` / `tf.Fail(text)`
