#pragma once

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
// so realized PnL is net of all commissions. Amounts are 1e-8 USDT.
struct Position {
    std::int64_t base_cost_quote = 0;    // cost of the BTC still held
    std::int64_t realized_pnl_quote = 0; // signed; changes only on sells
    bool operator==(const Position&) const = default;
};

struct SubLedger {
    Balances balances;
    Position position;
    bool operator==(const SubLedger&) const = default;
};

struct SubLedgerSnapshot {
    std::string id;
    Balances balances;
    Position position;
    bool operator==(const SubLedgerSnapshot&) const = default;
};

struct OpenReservation {
    std::int64_t order_id = 0;
    Side side = Side::buy;
    std::int64_t quantity_remaining = 0;
    std::int64_t quote_remaining = 0;
    std::string subledger = {};
    bool operator==(const OpenReservation&) const = default;
};

struct AccountSnapshot {
    Balances balances;
    Position position;
    std::int64_t last_order_id = 0;
    std::int64_t last_fill_id = 0;
    std::vector<OpenReservation> open_reservations;
    std::vector<SubLedgerSnapshot> sub_ledgers = {};
    bool operator==(const AccountSnapshot&) const = default;
};

class Account {
public:
    // Initial BTC needs an explicit cost basis; it must be zero without BTC.
    Account(std::int64_t quote_atoms, std::int64_t base_atoms, std::int64_t base_cost_quote_atoms);
    static Account restore(const AccountSnapshot& state);
    AccountSnapshot snapshot() const;

    // Carves out an isolated strategy sub-ledger from unallocated account funds before
    // any order is placed. Account totals always equal unallocated + sum(sub-ledgers).
    void allocate(std::string id, std::int64_t quote_atoms, std::int64_t base_atoms = 0,
                  std::int64_t base_cost_quote_atoms = 0);
    bool has_subledger(std::string_view id) const;
    const SubLedger& subledger(std::string_view id) const;
    const SubLedger& unallocated() const { return unallocated_; }
    const std::map<std::string, SubLedger, std::less<>>& subledgers() const { return sub_ledgers_; }

    const Balances& balances() const { return balances_; }
    const Position& position() const { return position_; }
    // Total pending buy quantity across the account, or for one sub-ledger when named.
    std::int64_t pending_buy_quantity(std::optional<std::string_view> subledger = std::nullopt) const;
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
    };
    SubLedger& bucket(std::string_view id);
    void recompute_totals();

    Balances balances_;
    Position position_;
    SubLedger unallocated_;
    std::map<std::string, SubLedger, std::less<>> sub_ledgers_;
    std::int64_t closed_id_floor_ = 0;
    std::int64_t fill_id_floor_ = 0;
    std::map<std::int64_t, Reservation> orders_;
    std::map<std::int64_t, Fill> fills_;
};

} // namespace tickforge::accounting
