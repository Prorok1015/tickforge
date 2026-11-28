"""Type stubs for the embedded TickForge Python host module (`import tf`).

Provided at runtime by `runtimes/python.wasm` inside the TickForge WebAssembly sandbox.
"""

from typing import TypeVar, overload

_T = TypeVar("_T")

# Order sides
BUY: int
SELL: int

# Strategy decision signals
SIGNAL_NONE: int
SIGNAL_BUY: int
SIGNAL_TAKE_PROFIT: int
SIGNAL_STOP_LOSS: int
SIGNAL_ARB_LEG: int

# --- Session Metadata & Fees ---
def instrument_count() -> int:
    """Number of instruments in the current session (`1..N`)."""
    ...

def target_instrument() -> int:
    """Pinned target instrument index (`0..N-1`), or `0` in single-pair sessions."""
    ...

def find_instrument(symbol: str) -> int:
    """Return the instrument index (`0..N-1`) for `symbol` (e.g. `'BTCUSDT'`), or `-1` if absent."""
    ...

def instrument_price_scale(inst: int = 0) -> int:
    """Price atoms per `1.0` quote unit (`10 ** price_decimals`)."""
    ...

def instrument_qty_scale(inst: int = 0) -> int:
    """Quantity atoms per `1.0` base unit (`10 ** quantity_decimals`)."""
    ...

def instrument_quote_scale(inst: int = 0) -> int:
    """Quote atoms per `1.0` quote unit (`10 ** quote_decimals`)."""
    ...

def instrument_price_tick_atoms(inst: int = 0) -> int:
    """Minimum price tick size in price atoms."""
    ...

def instrument_qty_step_atoms(inst: int = 0) -> int:
    """Effective minimum quantity step size in quantity atoms."""
    ...

def fee_ppm() -> int:
    """Configured taker fee in parts per million (`1000` ppm = `0.10%`)."""
    ...

def maker_fee_ppm() -> int:
    """Configured maker fee in parts per million (`200` ppm = `0.02%`)."""
    ...

# --- Strategy Config Parameters (read during `init()`) ---
@overload
def param(key: str) -> str: ...
@overload
def param(key: str, default: _T) -> str | _T: ...

@overload
def param_str(key: str) -> str: ...
@overload
def param_str(key: str, default: _T) -> str | _T: ...

@overload
def param_raw(key: str) -> str: ...
@overload
def param_raw(key: str, default: _T) -> str | _T: ...

def param_int(key: str, default: int = ...) -> int:
    """Read an integer strategy parameter from `[strategy]` / `[[strategies]]`."""
    ...

def param_i64(key: str, default: int = ...) -> int:
    """Read a 64-bit integer strategy parameter from `[strategy]` / `[[strategies]]`."""
    ...

def param_float(key: str, default: float = ...) -> float:
    """Read a decimal strategy parameter as `float`."""
    ...

def param_f64(key: str, default: float = ...) -> float:
    """Read a decimal strategy parameter as `float`."""
    ...

def param_duration_ns(key: str, default: int = ...) -> int:
    """Read a duration parameter (`'500ms'`, `'10s'`, `'5min'`) as nanoseconds."""
    ...

def param_ppm(key: str, default: int = ...) -> int:
    """Read a percentage parameter (`'0.15%'` -> `1500` ppm) as parts per million."""
    ...

# --- Market State ---
def now_ns() -> int:
    """Monotonic elapsed session time in nanoseconds (deterministic across replays)."""
    ...

def ordinal() -> int:
    """1-based ordinal number of the current market event."""
    ...

def book_available(inst: int = 0) -> bool:
    """`True` when the order book for `inst` is synchronized and not stale."""
    ...

def best_bid(inst: int = 0) -> float:
    """Best executable bid price in decimal quote units (`0.0` if unavailable)."""
    ...

def best_ask(inst: int = 0) -> float:
    """Best executable ask price in decimal quote units (`0.0` if unavailable)."""
    ...

def best_bid_qty(inst: int = 0) -> float:
    """Available quantity at best bid in decimal base units."""
    ...

def best_ask_qty(inst: int = 0) -> float:
    """Available quantity at best ask in decimal base units."""
    ...

def best_bid_atoms(inst: int = 0) -> int:
    """Best executable bid price in exact integer price atoms."""
    ...

def best_ask_atoms(inst: int = 0) -> int:
    """Best executable ask price in exact integer price atoms."""
    ...

def best_bid_qty_atoms(inst: int = 0) -> int:
    """Available quantity at best bid in exact integer quantity atoms."""
    ...

def best_ask_qty_atoms(inst: int = 0) -> int:
    """Available quantity at best ask in exact integer quantity atoms."""
    ...

# --- Wallet, Risk & Open Orders ---
def buys_allowed() -> bool:
    """`True` when risk guards allow opening/increasing positions."""
    ...

def sells_allowed() -> bool:
    """`True` when risk guards allow selling/closing positions."""
    ...

def available(asset: str) -> float:
    """Unreserved wallet balance of `asset` (e.g. `'USDT'`, `'BTC'`) in decimal units."""
    ...

def available_atoms(asset: str) -> int:
    """Unreserved wallet balance of `asset` in exact integer atoms."""
    ...

def cost_basis(asset: str) -> float:
    """Total cost basis of held `asset` in the account's home currency."""
    ...

def open_order_count() -> int:
    """Number of currently active (in-flight or resting) orders for this strategy."""
    ...

def open_order_id(index: int = 0) -> int:
    """Order ID of open order at `0 <= index < open_order_count()`."""
    ...

def open_order_side(index: int = 0) -> int:
    """Side (`tf.BUY` or `tf.SELL`) of open order at `index`."""
    ...

def open_order_instrument(index: int = 0) -> int:
    """Instrument index of open order at `index`."""
    ...

def open_order_price(index: int = 0) -> float:
    """Limit price of open order at `index` in decimal quote units."""
    ...

def open_order_qty(index: int = 0) -> float:
    """Remaining unfilled quantity of open order at `index` in decimal base units."""
    ...

# --- Order Submission & Diagnostics ---
def buy_market(inst: int, qty: float, max_spend: float, signal: int = 1) -> int:
    """Queue a market BUY order capped by `qty` (base) and `max_spend` (quote). Returns `order_id` (`-1` if invalid)."""
    ...

def sell_market(inst: int, qty: float, signal: int = 2) -> int:
    """Queue a market SELL order for `qty` base units. Returns `order_id` (`-1` if invalid)."""
    ...

def buy_limit(inst: int, qty: float, price: float, post_only: bool = True, signal: int = 1) -> int:
    """Queue a limit BUY order (aligned down to tick/step). Returns `order_id` (`-1` if invalid)."""
    ...

def sell_limit(inst: int, qty: float, price: float, post_only: bool = True, signal: int = 2) -> int:
    """Queue a limit SELL order (aligned up to tick, down to step). Returns `order_id` (`-1` if invalid)."""
    ...

def place_market(inst: int, side: int, qty: float, max_spend: float, signal: int = 0) -> int:
    """Queue a market order (`side` = `tf.BUY` or `tf.SELL`)."""
    ...

def place_market_atoms(inst: int, side: int, qty_atoms: int, max_spend_atoms: int, signal: int = 0) -> int:
    """Queue a market order in exact integer atoms."""
    ...

def place_limit(inst: int, side: int, qty: float, price: float, post_only: bool = True, signal: int = 0) -> int:
    """Queue a limit order in decimal units."""
    ...

def place_limit_atoms(
    inst: int, side: int, qty_atoms: int, price_atoms: int, post_only: bool = True, signal: int = 0
) -> int:
    """Queue a limit order in exact integer atoms."""
    ...

def cancel(order_id: int) -> bool:
    """Request cancellation of `order_id`."""
    ...

def notice(text: str) -> int:
    """Emit a diagnostic notice line into the session journal."""
    ...

def set_status(text: str) -> int:
    """Update the live dashboard status text for this strategy."""
    ...

def fail(text: str = "strategy failed") -> None:
    """Abort the strategy immediately with an explicit error message."""
    ...
