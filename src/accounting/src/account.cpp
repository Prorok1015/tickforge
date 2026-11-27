#include <tickforge/accounting/account.hpp>
#include <tickforge/core/amounts.hpp>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace tickforge::accounting {
namespace {
void validate_bucket(const Balances& b, const Position& p, const char* what)
{
    if (b.quote_total < 0 || b.quote_reserved < 0 || b.quote_reserved > b.quote_total ||
        b.base_total < 0 || b.base_reserved < 0 || b.base_reserved > b.base_total ||
        p.base_cost_quote < 0 || (b.base_total == 0 && p.base_cost_quote != 0))
        throw std::invalid_argument(what);
}
} // namespace

Account::Account(std::int64_t quote_atoms, std::int64_t base_atoms, std::int64_t base_cost_quote_atoms)
{
    if (quote_atoms < 0 || base_atoms < 0 || base_cost_quote_atoms < 0) throw std::invalid_argument("negative initial balance");
    if (base_atoms == 0 && base_cost_quote_atoms != 0) throw std::invalid_argument("cost basis without initial BTC");
    unallocated_.balances.quote_total = quote_atoms;
    unallocated_.balances.base_total = base_atoms;
    unallocated_.position.base_cost_quote = base_cost_quote_atoms;
    recompute_totals();
}

void Account::recompute_totals()
{
    Balances b = unallocated_.balances;
    Position p = unallocated_.position;
    for (const auto& [id, sub] : sub_ledgers_) {
        static_cast<void>(id);
        b.quote_total = amount_add(b.quote_total, sub.balances.quote_total);
        b.quote_reserved = amount_add(b.quote_reserved, sub.balances.quote_reserved);
        b.base_total = amount_add(b.base_total, sub.balances.base_total);
        b.base_reserved = amount_add(b.base_reserved, sub.balances.base_reserved);
        p.base_cost_quote = amount_add(p.base_cost_quote, sub.position.base_cost_quote);
        p.realized_pnl_quote = signed_add(p.realized_pnl_quote, sub.position.realized_pnl_quote);
    }
    balances_ = b;
    position_ = p;
}

void Account::allocate(std::string id, std::int64_t quote_atoms, std::int64_t base_atoms, std::int64_t base_cost_quote_atoms)
{
    if (id.empty()) throw std::invalid_argument("sub-ledger ID must not be empty");
    if (!orders_.empty() || closed_id_floor_ != 0)
        throw std::logic_error("sub-ledgers must be allocated before submitting orders");
    if (sub_ledgers_.contains(id)) throw std::invalid_argument("duplicate sub-ledger ID");
    if (quote_atoms < 0 || base_atoms < 0 || base_cost_quote_atoms < 0)
        throw std::invalid_argument("sub-ledger allocation must not be negative");
    if (base_atoms == 0 && base_cost_quote_atoms != 0)
        throw std::invalid_argument("sub-ledger cost basis without BTC");
    if (quote_atoms > unallocated_.balances.available_quote() ||
        base_atoms > unallocated_.balances.available_base() ||
        base_cost_quote_atoms > unallocated_.position.base_cost_quote)
        throw std::invalid_argument("sub-ledger allocation exceeds unallocated account funds");
    if (unallocated_.balances.base_total == base_atoms && unallocated_.position.base_cost_quote != base_cost_quote_atoms)
        throw std::invalid_argument("allocating all BTC must also allocate its entire cost basis");

    unallocated_.balances.quote_total = amount_subtract(unallocated_.balances.quote_total, quote_atoms);
    unallocated_.balances.base_total = amount_subtract(unallocated_.balances.base_total, base_atoms);
    unallocated_.position.base_cost_quote = amount_subtract(unallocated_.position.base_cost_quote, base_cost_quote_atoms);
    sub_ledgers_.emplace(std::move(id), SubLedger{{quote_atoms, 0, base_atoms, 0}, {base_cost_quote_atoms, 0}});
    recompute_totals();
}

bool Account::has_subledger(std::string_view id) const
{
    return id.empty() || sub_ledgers_.contains(id);
}

const SubLedger& Account::subledger(std::string_view id) const
{
    if (id.empty()) return unallocated_;
    const auto found = sub_ledgers_.find(id);
    if (found == sub_ledgers_.end()) throw std::invalid_argument("unknown sub-ledger");
    return found->second;
}

SubLedger& Account::bucket(std::string_view id)
{
    if (id.empty()) return unallocated_;
    const auto found = sub_ledgers_.find(id);
    if (found == sub_ledgers_.end()) throw std::invalid_argument("unknown sub-ledger");
    return found->second;
}

Account Account::restore(const AccountSnapshot& state)
{
    validate_bucket(state.balances, state.position, "invalid restored account balances or cost basis");
    if (state.last_order_id < 0 || state.last_fill_id < 0)
        throw std::invalid_argument("invalid restored order or fill ID counter");

    Account account(0, 0, 0);
    account.closed_id_floor_ = state.last_order_id;
    account.fill_id_floor_ = state.last_fill_id;

    Balances sub_sum_b{};
    Position sub_sum_p{};
    for (const auto& sub : state.sub_ledgers) {
        if (sub.id.empty()) throw std::invalid_argument("restored sub-ledger ID must not be empty");
        validate_bucket(sub.balances, sub.position, "invalid restored sub-ledger balances or cost basis");
        if (!account.sub_ledgers_.emplace(sub.id, SubLedger{sub.balances, sub.position}).second)
            throw std::invalid_argument("duplicate restored sub-ledger ID");
        sub_sum_b.quote_total = amount_add(sub_sum_b.quote_total, sub.balances.quote_total);
        sub_sum_b.quote_reserved = amount_add(sub_sum_b.quote_reserved, sub.balances.quote_reserved);
        sub_sum_b.base_total = amount_add(sub_sum_b.base_total, sub.balances.base_total);
        sub_sum_b.base_reserved = amount_add(sub_sum_b.base_reserved, sub.balances.base_reserved);
        sub_sum_p.base_cost_quote = amount_add(sub_sum_p.base_cost_quote, sub.position.base_cost_quote);
        sub_sum_p.realized_pnl_quote = signed_add(sub_sum_p.realized_pnl_quote, sub.position.realized_pnl_quote);
    }
    if (sub_sum_b.quote_total > state.balances.quote_total ||
        sub_sum_b.quote_reserved > state.balances.quote_reserved ||
        sub_sum_b.base_total > state.balances.base_total ||
        sub_sum_b.base_reserved > state.balances.base_reserved ||
        sub_sum_p.base_cost_quote > state.position.base_cost_quote)
        throw std::invalid_argument("restored sub-ledgers exceed total account balances");

    account.unallocated_.balances = {
        amount_subtract(state.balances.quote_total, sub_sum_b.quote_total),
        amount_subtract(state.balances.quote_reserved, sub_sum_b.quote_reserved),
        amount_subtract(state.balances.base_total, sub_sum_b.base_total),
        amount_subtract(state.balances.base_reserved, sub_sum_b.base_reserved),
    };
    account.unallocated_.position = {
        amount_subtract(state.position.base_cost_quote, sub_sum_p.base_cost_quote),
        signed_subtract(state.position.realized_pnl_quote, sub_sum_p.realized_pnl_quote),
    };
    validate_bucket(account.unallocated_.balances, account.unallocated_.position,
                    "restored unallocated remainder has invalid balances or orphan cost basis");

    std::map<std::string, std::pair<std::int64_t, std::int64_t>, std::less<>> reserved_by_sub;
    for (const auto& item : state.open_reservations) {
        if (item.order_id <= 0 || item.order_id > state.last_order_id ||
            (item.side != Side::buy && item.side != Side::sell) || item.quantity_remaining <= 0 ||
            item.quote_remaining < 0 || (item.side == Side::sell && item.quote_remaining != 0) ||
            !account.has_subledger(item.subledger))
            throw std::invalid_argument("invalid restored open reservation");
        if (!account.orders_.emplace(item.order_id,
                Reservation{item.side, item.quantity_remaining, item.quote_remaining, item.subledger, false}).second)
            throw std::invalid_argument("duplicate restored open reservation ID");
        auto& sums = reserved_by_sub[item.subledger];
        if (item.side == Side::buy) sums.first = amount_add(sums.first, item.quote_remaining);
        else sums.second = amount_add(sums.second, item.quantity_remaining);
    }

    const auto check_reserved = [&](std::string_view id, const Balances& expected) {
        const auto found = reserved_by_sub.find(id);
        const std::int64_t q = found == reserved_by_sub.end() ? 0 : found->second.first;
        const std::int64_t b = found == reserved_by_sub.end() ? 0 : found->second.second;
        if (q != expected.quote_reserved || b != expected.base_reserved)
            throw std::invalid_argument("restored open reservations do not reconcile with reserved balances");
    };
    check_reserved("", account.unallocated_.balances);
    for (const auto& [id, sub] : account.sub_ledgers_) check_reserved(id, sub.balances);

    account.recompute_totals();
    return account;
}

AccountSnapshot Account::snapshot() const
{
    AccountSnapshot out{balances_, position_, closed_id_floor_, fill_id_floor_, {}, {}};
    if (!orders_.empty()) out.last_order_id = std::max(out.last_order_id, orders_.rbegin()->first);
    if (!fills_.empty()) out.last_fill_id = std::max(out.last_fill_id, fills_.rbegin()->first);
    for (const auto& [id, res] : orders_)
        if (!res.closed)
            out.open_reservations.push_back({id, res.side, res.quantity_remaining, res.quote_remaining, res.subledger});
    for (const auto& [id, sub] : sub_ledgers_) out.sub_ledgers.push_back({id, sub.balances, sub.position});
    return out;
}

std::int64_t Account::pending_buy_quantity(std::optional<std::string_view> subledger) const
{
    std::int64_t quantity = 0;
    for (const auto& [id, reservation] : orders_) {
        static_cast<void>(id);
        if (!reservation.closed && reservation.side == Side::buy &&
            (!subledger || reservation.subledger == *subledger))
            quantity = amount_add(quantity, reservation.quantity_remaining);
    }
    return quantity;
}

void Account::reserve(const Order& order, std::string_view subledger)
{
    if (order.id <= 0 || order.quantity_atoms <= 0 ||
        (order.side != Side::buy && order.side != Side::sell) ||
        (order.side == Side::buy && order.max_spend_quote_atoms <= 0) ||
        (order.side == Side::sell && order.max_spend_quote_atoms != 0))
        throw std::invalid_argument("invalid reservation request");
    if (order.id <= closed_id_floor_ || orders_.contains(order.id)) throw std::runtime_error("order ID already exists");
    auto& target = bucket(subledger);
    auto balances = target.balances;
    if (order.side == Side::buy) {
        if (order.max_spend_quote_atoms > balances.available_quote())
            throw std::runtime_error("insufficient available USDT");
        balances.quote_reserved = amount_add(balances.quote_reserved, order.max_spend_quote_atoms);
    } else {
        if (order.quantity_atoms > balances.available_base())
            throw std::runtime_error("insufficient available BTC");
        balances.base_reserved = amount_add(balances.base_reserved, order.quantity_atoms);
    }
    orders_.emplace(order.id, Reservation{order.side, order.quantity_atoms, order.max_spend_quote_atoms, std::string(subledger)});
    target.balances = balances;
    recompute_totals();
}

bool Account::apply_fill(const Fill& fill)
{
    if (const auto existing = fills_.find(fill.id); existing != fills_.end()) {
        if (existing->second == fill) return false;
        throw std::runtime_error("conflicting duplicate fill ID");
    }
    const auto found = orders_.find(fill.order_id);
    if (fill.id <= fill_id_floor_ || fill.price_atoms <= 0 || fill.quantity_atoms <= 0 ||
        fill.quote_atoms < 0 || (fill.side == Side::buy && fill.quote_atoms == 0) ||
        fill.fee_quote_atoms < 0 || found == orders_.end())
        throw std::runtime_error("invalid or unknown execution fill");
    auto reservation = found->second;
    if (reservation.closed || reservation.side != fill.side || fill.quantity_atoms > reservation.quantity_remaining)
        throw std::runtime_error("fill does not match an open order");
    auto& target = bucket(reservation.subledger);
    auto balances = target.balances;
    auto position = target.position;
    if (fill.side == Side::buy) {
        const auto cost = amount_add(fill.quote_atoms, fill.fee_quote_atoms);
        reservation.quote_remaining = amount_subtract(reservation.quote_remaining, cost);
        balances.quote_reserved = amount_subtract(balances.quote_reserved, cost);
        balances.quote_total = amount_subtract(balances.quote_total, cost);
        balances.base_total = amount_add(balances.base_total, fill.quantity_atoms);
        position.base_cost_quote = amount_add(position.base_cost_quote, cost);
    } else {
        const auto proceeds = amount_subtract(fill.quote_atoms, fill.fee_quote_atoms);
        // The sold share of THIS sub-ledger's average cost is rounded up: strategies never
        // contaminate each other's cost basis or realized PnL.
        const auto sold_cost = fill.quantity_atoms == balances.base_total ? position.base_cost_quote
            : amount_fraction(position.base_cost_quote, fill.quantity_atoms, balances.base_total, true);
        balances.base_reserved = amount_subtract(balances.base_reserved, fill.quantity_atoms);
        balances.base_total = amount_subtract(balances.base_total, fill.quantity_atoms);
        balances.quote_total = amount_add(balances.quote_total, proceeds);
        position.base_cost_quote = amount_subtract(position.base_cost_quote, sold_cost);
        position.realized_pnl_quote = signed_add(position.realized_pnl_quote, signed_subtract(proceeds, sold_cost));
    }
    reservation.quantity_remaining = amount_subtract(reservation.quantity_remaining, fill.quantity_atoms);
    // Check that overall account totals will not overflow before committing.
    auto previous_balances = target.balances;
    auto previous_position = target.position;
    target.balances = balances;
    target.position = position;
    try {
        recompute_totals();
        fills_.emplace(fill.id, fill);
    } catch (...) {
        target.balances = previous_balances;
        target.position = previous_position;
        recompute_totals();
        throw;
    }
    found->second = std::move(reservation);
    return true;
}

bool Account::release(std::int64_t order_id)
{
    const auto found = orders_.find(order_id);
    if (found == orders_.end()) throw std::runtime_error("cannot release unknown order");
    if (found->second.closed) return false;
    auto& target = bucket(found->second.subledger);
    auto balances = target.balances;
    if (found->second.side == Side::buy)
        balances.quote_reserved = amount_subtract(balances.quote_reserved, found->second.quote_remaining);
    else balances.base_reserved = amount_subtract(balances.base_reserved, found->second.quantity_remaining);
    found->second.quote_remaining = 0;
    found->second.closed = true;
    target.balances = balances;
    recompute_totals();
    return true;
}
} // namespace tickforge::accounting
