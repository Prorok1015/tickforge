#pragma once

#include <tickforge/core/instrument.hpp>
#include <tickforge/core/orders.hpp>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::accounting {

struct Balances {
    std::int64_t quote_total = 0;
    std::int64_t quote_reserved = 0;
    std::int64_t base_total = 0;
    std::int64_t base_reserved = 0;
    std::int64_t available_quote() const { return quote_total - quote_reserved; }
    std::int64_t available_base() const { return base_total - base_reserved; }
    bool operator==(const Balances&) const = default;
};

// Average-cost position. Buy fees are part of the cost; sell fees reduce proceeds,
// so realized PnL is net of all commissions. Amounts are in home-quote atoms.
struct Position {
    std::int64_t base_cost_quote = 0;    // cost of the base asset(s) still held
    std::int64_t realized_pnl_quote = 0; // signed; changes when closing into home quote
    bool operator==(const Position&) const = default;
};

// Per-asset spot wallet holding used in multi-instrument / cross-currency sessions.
struct AssetHolding {
    std::int64_t total = 0;
    std::int64_t reserved = 0;
    std::int64_t cost_basis_home = 0; // 0 for the account's home valuation asset
    int decimals = 8;
    std::int64_t available() const { return total - reserved; }
    bool operator==(const AssetHolding&) const = default;
};

struct InitialAsset {
    std::int64_t total = 0;
    std::int64_t cost_basis_home = 0;
};

struct SubLedger {
    Balances balances;
    Position position;
    std::map<std::string, AssetHolding, std::less<>> assets = {};
    bool operator==(const SubLedger&) const = default;
};

struct SubLedgerSnapshot {
    std::string id;
    Balances balances;
    Position position;
    std::map<std::string, AssetHolding, std::less<>> assets = {};
    bool operator==(const SubLedgerSnapshot&) const = default;
};

struct OpenReservation {
    std::int64_t order_id = 0;
    Side side = Side::buy;
    std::int64_t quantity_remaining = 0;
    std::int64_t quote_remaining = 0;
    std::string subledger = {};
    InstrumentId instrument = 0;
    bool operator==(const OpenReservation&) const = default;
};

struct AccountSnapshot {
    Balances balances;
    Position position;
    std::int64_t last_order_id = 0;
    std::int64_t last_fill_id = 0;
    std::vector<OpenReservation> open_reservations;
    std::vector<SubLedgerSnapshot> sub_ledgers = {};
    std::string home_asset = {};
    int home_decimals = 8;
    std::map<std::string, AssetHolding, std::less<>> assets = {};
    bool operator==(const AccountSnapshot&) const = default;
};

class Account {
public:
    // Single-pair account: initial inventory needs an explicit cost basis (zero when flat).
    Account(std::int64_t quote_atoms, std::int64_t base_atoms, std::int64_t base_cost_quote_atoms);
    // Multi-instrument / multi-asset spot wallet valued in `home_asset` (e.g. "USDT").
    // Cross-pair trades (e.g. ETHBTC) transfer average `cost_basis_home` between non-home
    // assets so `home_cash + sum(cost_basis_home) - realized_pnl == initial_equity` holds
    // identically at every fill without consulting external mark prices.
    Account(std::vector<InstrumentSpec> instruments, std::string home_asset,
            const std::map<std::string, InitialAsset, std::less<>>& initial_assets);
    static Account restore(const AccountSnapshot& state,
                           std::vector<InstrumentSpec> instruments = {});
    AccountSnapshot snapshot() const;

    // Carves out an isolated strategy sub-ledger from unallocated account funds before
    // any order is placed. Account totals always equal unallocated + sum(sub-ledgers).
    void allocate(std::string id, std::int64_t quote_atoms, std::int64_t base_atoms = 0,
                  std::int64_t base_cost_quote_atoms = 0);
    void allocate_assets(std::string id, const std::map<std::string, InitialAsset, std::less<>>& allocation);
    bool has_subledger(std::string_view id) const;
    const SubLedger& subledger(std::string_view id) const;
    const SubLedger& unallocated() const { return unallocated_; }
    const std::map<std::string, SubLedger, std::less<>>& subledgers() const { return sub_ledgers_; }

    bool multi_asset() const { return !instruments_.empty(); }
    std::string_view home_asset() const { return home_asset_; }
    int home_decimals() const { return home_decimals_; }
    const std::vector<InstrumentSpec>& instruments() const { return instruments_; }
    const std::map<std::string, AssetHolding, std::less<>>& assets() const { return assets_; }
    AssetHolding asset(std::string_view name, std::string_view subledger = {}) const;
    // True when every non-home asset in the account (or named sub-ledger) has zero total balance.
    bool flat_in_home(std::string_view subledger = {}) const;
    // Per-pair balances and position view for one instrument in multi-asset or single-pair mode.
    Balances pair_balances(InstrumentId inst, std::string_view subledger = {}) const;
    Position pair_position(InstrumentId inst, std::string_view subledger = {}) const;

    const Balances& balances() const { return balances_; }
    const Position& position() const { return position_; }
    // Total pending buy quantity across the account, or for one sub-ledger / instrument.
    std::int64_t pending_buy_quantity(std::optional<std::string_view> subledger = std::nullopt) const;
    std::int64_t pending_buy_quantity_for(InstrumentId inst,
                                          std::optional<std::string_view> subledger = std::nullopt) const;
    void reserve(const Order& order, std::string_view subledger = {});
    bool apply_fill(const Fill& fill); // false for an identical already-applied fill
    bool release(std::int64_t order_id); // idempotent terminal release
private:
    struct Reservation {
        Side side;
        std::int64_t quantity_remaining;
        std::int64_t quote_remaining;
        std::string subledger;
        bool closed = false;
        InstrumentId instrument = 0;
    };
    SubLedger& bucket(std::string_view id);
    void recompute_totals();

    std::vector<InstrumentSpec> instruments_;
    std::string home_asset_;
    int home_decimals_ = 8;
    std::map<std::string, int, std::less<>> asset_decimals_;
    Balances balances_;
    Position position_;
    std::map<std::string, AssetHolding, std::less<>> assets_;
    SubLedger unallocated_;
    std::map<std::string, SubLedger, std::less<>> sub_ledgers_;
    std::int64_t closed_id_floor_ = 0;
    std::int64_t fill_id_floor_ = 0;
    std::map<std::int64_t, Reservation> orders_;
    std::map<std::int64_t, Fill> fills_;
};

} // namespace tickforge::accounting
