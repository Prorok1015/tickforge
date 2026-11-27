#include <tickforge/accounting/account.hpp>
#include <tickforge/core/amounts.hpp>
#include <algorithm>
#include <format>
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

void validate_asset_map(const std::map<std::string, AssetHolding, std::less<>>& assets,
                        std::string_view home_asset, const char* what)
{
    for (const auto& [name, h] : assets) {
        if (h.total < 0 || h.reserved < 0 || h.reserved > h.total || h.cost_basis_home < 0 ||
            (name == home_asset && h.cost_basis_home != 0) ||
            (h.total == 0 && h.cost_basis_home != 0))
            throw std::invalid_argument(what);
    }
}

std::map<std::string, int, std::less<>> collect_asset_decimals(const std::vector<InstrumentSpec>& instruments)
{
    std::map<std::string, int, std::less<>> out;
    for (const auto& spec : instruments) {
        validate_instrument(spec);
        const auto check_or_set = [&](const std::string& asset, int decimals) {
            const auto [it, inserted] = out.emplace(asset, decimals);
            if (!inserted && it->second != decimals)
                throw std::invalid_argument("conflicting decimal scale for shared asset across instruments");
        };
        check_or_set(spec.base_asset, spec.quantity_decimals);
        check_or_set(spec.quote_asset, spec.quote_decimals);
    }
    return out;
}

void sync_subledger_summary(SubLedger& sub, std::string_view home_asset, const std::vector<InstrumentSpec>& instruments)
{
    const auto home_it = sub.assets.find(home_asset);
    const std::int64_t q_tot = home_it == sub.assets.end() ? 0 : home_it->second.total;
    const std::int64_t q_res = home_it == sub.assets.end() ? 0 : home_it->second.reserved;
    std::int64_t b_tot = 0, b_res = 0, cost_sum = 0;
    if (!instruments.empty() && instruments[0].base_asset != home_asset) {
        if (const auto b_it = sub.assets.find(instruments[0].base_asset); b_it != sub.assets.end()) {
            b_tot = b_it->second.total;
            b_res = b_it->second.reserved;
        }
    }
    for (const auto& [name, h] : sub.assets)
        if (name != home_asset) cost_sum = amount_add(cost_sum, h.cost_basis_home);
    sub.balances = {q_tot, q_res, b_tot, b_res};
    sub.position.base_cost_quote = cost_sum;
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

Account::Account(std::vector<InstrumentSpec> instruments, std::string home_asset,
                 const std::map<std::string, InitialAsset, std::less<>>& initial_assets)
    : instruments_(std::move(instruments)), home_asset_(std::move(home_asset))
{
    if (instruments_.empty()) throw std::invalid_argument("multi-asset account requires at least one instrument");
    asset_decimals_ = collect_asset_decimals(instruments_);
    const auto home_it = asset_decimals_.find(home_asset_);
    if (home_it == asset_decimals_.end())
        throw std::invalid_argument("home asset must appear in at least one session instrument");
    home_decimals_ = home_it->second;

    for (const auto& [name, dec] : asset_decimals_)
        unallocated_.assets.emplace(name, AssetHolding{0, 0, 0, dec});
    for (const auto& [name, init] : initial_assets) {
        const auto found = unallocated_.assets.find(name);
        if (found == unallocated_.assets.end())
            throw std::invalid_argument("initial balance specified for an asset not traded in this session");
        if (init.total < 0 || init.cost_basis_home < 0)
            throw std::invalid_argument("negative initial asset balance");
        if (name == home_asset_ && init.cost_basis_home != 0)
            throw std::invalid_argument("home asset must not carry a separate cost basis");
        if (init.total == 0 && init.cost_basis_home != 0)
            throw std::invalid_argument("cost basis without initial asset balance");
        found->second.total = init.total;
        found->second.cost_basis_home = init.cost_basis_home;
    }
    recompute_totals();
}

void Account::recompute_totals()
{
    if (!multi_asset()) {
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
        return;
    }

    sync_subledger_summary(unallocated_, home_asset_, instruments_);
    std::map<std::string, AssetHolding, std::less<>> sum_assets = unallocated_.assets;
    std::int64_t realized = unallocated_.position.realized_pnl_quote;
    for (auto& [id, sub] : sub_ledgers_) {
        static_cast<void>(id);
        sync_subledger_summary(sub, home_asset_, instruments_);
        realized = signed_add(realized, sub.position.realized_pnl_quote);
        for (const auto& [name, h] : sub.assets) {
            auto& dst = sum_assets[name];
            dst.decimals = h.decimals;
            dst.total = amount_add(dst.total, h.total);
            dst.reserved = amount_add(dst.reserved, h.reserved);
            dst.cost_basis_home = amount_add(dst.cost_basis_home, h.cost_basis_home);
        }
    }
    assets_ = std::move(sum_assets);
    SubLedger total_view{{}, {0, realized}, assets_};
    sync_subledger_summary(total_view, home_asset_, instruments_);
    balances_ = total_view.balances;
    position_ = total_view.position;
}

void Account::allocate(std::string id, std::int64_t quote_atoms, std::int64_t base_atoms, std::int64_t base_cost_quote_atoms)
{
    if (multi_asset()) {
        std::map<std::string, InitialAsset, std::less<>> alloc;
        alloc[home_asset_] = {quote_atoms, 0};
        if (base_atoms > 0 || base_cost_quote_atoms > 0)
            alloc[instruments_.front().base_asset] = {base_atoms, base_cost_quote_atoms};
        allocate_assets(std::move(id), alloc);
        return;
    }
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

void Account::allocate_assets(std::string id, const std::map<std::string, InitialAsset, std::less<>>& allocation)
{
    if (!multi_asset()) throw std::logic_error("allocate_assets requires a multi-asset account");
    if (id.empty()) throw std::invalid_argument("sub-ledger ID must not be empty");
    if (!orders_.empty() || closed_id_floor_ != 0)
        throw std::logic_error("sub-ledgers must be allocated before submitting orders");
    if (sub_ledgers_.contains(id)) throw std::invalid_argument("duplicate sub-ledger ID");

    SubLedger sub{};
    for (const auto& [name, dec] : asset_decimals_)
        sub.assets.emplace(name, AssetHolding{0, 0, 0, dec});

    auto candidate_unalloc = unallocated_.assets;
    for (const auto& [name, req] : allocation) {
        const auto u_it = candidate_unalloc.find(name);
        if (u_it == candidate_unalloc.end())
            throw std::invalid_argument("sub-ledger allocates an asset not traded in this session");
        if (req.total < 0 || req.cost_basis_home < 0)
            throw std::invalid_argument("sub-ledger allocation must not be negative");
        if (name == home_asset_ && req.cost_basis_home != 0)
            throw std::invalid_argument("home asset allocation must not specify cost basis");
        if (req.total == 0 && req.cost_basis_home != 0)
            throw std::invalid_argument("sub-ledger cost basis without asset balance");
        if (req.total > u_it->second.available() || req.cost_basis_home > u_it->second.cost_basis_home)
            throw std::invalid_argument("sub-ledger allocation exceeds unallocated account funds");
        if (name != home_asset_ && req.total == u_it->second.total && req.cost_basis_home != u_it->second.cost_basis_home)
            throw std::invalid_argument("allocating all of an asset must also allocate its entire cost basis");
        u_it->second.total = amount_subtract(u_it->second.total, req.total);
        u_it->second.cost_basis_home = amount_subtract(u_it->second.cost_basis_home, req.cost_basis_home);
        if (u_it->second.total == 0 && u_it->second.cost_basis_home != 0)
            throw std::invalid_argument("unallocated remainder left with orphan cost basis");
        sub.assets[name].total = req.total;
        sub.assets[name].cost_basis_home = req.cost_basis_home;
    }
    unallocated_.assets = std::move(candidate_unalloc);
    sync_subledger_summary(sub, home_asset_, instruments_);
    sub_ledgers_.emplace(std::move(id), std::move(sub));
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

AssetHolding Account::asset(std::string_view name, std::string_view subledger) const
{
    const auto& map = subledger.empty() ? assets_ : this->subledger(subledger).assets;
    const auto found = map.find(name);
    return found == map.end() ? AssetHolding{} : found->second;
}

bool Account::flat_in_home(std::string_view subledger) const
{
    if (!multi_asset())
        return (subledger.empty() ? balances_ : this->subledger(subledger).balances).base_total == 0;
    const auto& map = subledger.empty() ? assets_ : this->subledger(subledger).assets;
    for (const auto& [name, h] : map)
        if (name != home_asset_ && h.total != 0) return false;
    return true;
}

Balances Account::pair_balances(InstrumentId inst, std::string_view subledger) const
{
    if (!multi_asset()) return subledger.empty() ? balances_ : this->subledger(subledger).balances;
    const auto& spec = instruments_.at(inst);
    const auto q = asset(spec.quote_asset, subledger);
    const auto b = asset(spec.base_asset, subledger);
    return {q.total, q.reserved, b.total, b.reserved};
}

Position Account::pair_position(InstrumentId inst, std::string_view subledger) const
{
    if (!multi_asset()) return subledger.empty() ? position_ : this->subledger(subledger).position;
    const auto& spec = instruments_.at(inst);
    const auto b = asset(spec.base_asset, subledger);
    const auto realized = subledger.empty() ? position_.realized_pnl_quote
                                            : this->subledger(subledger).position.realized_pnl_quote;
    return {b.cost_basis_home, realized};
}

Account Account::restore(const AccountSnapshot& state, std::vector<InstrumentSpec> instruments)
{
    if (!instruments.empty() && !state.assets.empty()) {
        const std::string home = state.home_asset.empty() ? instruments.front().quote_asset : state.home_asset;
        Account account(std::move(instruments), home, {});
        if (state.last_order_id < 0 || state.last_fill_id < 0)
            throw std::invalid_argument("invalid restored order or fill ID counter");
        validate_asset_map(state.assets, account.home_asset_, "invalid restored account asset balances");
        account.closed_id_floor_ = state.last_order_id;
        account.fill_id_floor_ = state.last_fill_id;

        std::map<std::string, AssetHolding, std::less<>> sub_sum = account.unallocated_.assets;
        std::int64_t sub_realized = 0;
        for (const auto& sub : state.sub_ledgers) {
            if (sub.id.empty()) throw std::invalid_argument("restored sub-ledger ID must not be empty");
            validate_asset_map(sub.assets, account.home_asset_, "invalid restored sub-ledger asset balances");
            SubLedger sl{{}, {0, sub.position.realized_pnl_quote}, account.unallocated_.assets};
            for (const auto& [name, h] : sub.assets) {
                if (!sl.assets.contains(name))
                    throw std::invalid_argument("restored sub-ledger holds an unknown asset");
                sl.assets[name] = h;
                auto& sum_h = sub_sum[name];
                sum_h.total = amount_add(sum_h.total, h.total);
                sum_h.reserved = amount_add(sum_h.reserved, h.reserved);
                sum_h.cost_basis_home = amount_add(sum_h.cost_basis_home, h.cost_basis_home);
            }
            sync_subledger_summary(sl, account.home_asset_, account.instruments_);
            if (!account.sub_ledgers_.emplace(sub.id, std::move(sl)).second)
                throw std::invalid_argument("duplicate restored sub-ledger ID");
            sub_realized = signed_add(sub_realized, sub.position.realized_pnl_quote);
        }
        for (const auto& [name, dec] : account.asset_decimals_) {
            const auto tot_it = state.assets.find(name);
            const AssetHolding tot = tot_it == state.assets.end() ? AssetHolding{0, 0, 0, dec} : tot_it->second;
            const auto& used = sub_sum[name];
            if (used.total > tot.total || used.reserved > tot.reserved || used.cost_basis_home > tot.cost_basis_home)
                throw std::invalid_argument("restored sub-ledgers exceed total account asset balances");
            account.unallocated_.assets[name] = {
                amount_subtract(tot.total, used.total),
                amount_subtract(tot.reserved, used.reserved),
                amount_subtract(tot.cost_basis_home, used.cost_basis_home),
                dec,
            };
        }
        account.unallocated_.position.realized_pnl_quote = signed_subtract(state.position.realized_pnl_quote, sub_realized);
        validate_asset_map(account.unallocated_.assets, account.home_asset_,
                           "restored unallocated remainder has invalid asset balances");

        std::map<std::string, std::map<std::string, std::int64_t, std::less<>>, std::less<>> reserved_by_sub;
        for (const auto& item : state.open_reservations) {
            if (item.order_id <= 0 || item.order_id > state.last_order_id ||
                item.instrument >= account.instruments_.size() ||
                (item.side != Side::buy && item.side != Side::sell) || item.quantity_remaining <= 0 ||
                item.quote_remaining < 0 || (item.side == Side::sell && item.quote_remaining != 0) ||
                !account.has_subledger(item.subledger))
                throw std::invalid_argument("invalid restored open reservation");
            if (!account.orders_.emplace(item.order_id,
                    Reservation{item.side, item.quantity_remaining, item.quote_remaining,
                                item.subledger, false, item.instrument}).second)
                throw std::invalid_argument("duplicate restored open reservation ID");
            const auto& spec = account.instruments_[item.instrument];
            auto& bucket_res = reserved_by_sub[item.subledger];
            if (item.side == Side::buy)
                bucket_res[spec.quote_asset] = amount_add(bucket_res[spec.quote_asset], item.quote_remaining);
            else
                bucket_res[spec.base_asset] = amount_add(bucket_res[spec.base_asset], item.quantity_remaining);
        }
        const auto check_sub = [&](std::string_view id, const std::map<std::string, AssetHolding, std::less<>>& expected) {
            const auto sub_it = reserved_by_sub.find(id);
            for (const auto& [name, h] : expected) {
                const std::int64_t r = (sub_it == reserved_by_sub.end() || !sub_it->second.contains(name))
                    ? 0 : sub_it->second.at(name);
                if (r != h.reserved)
                    throw std::invalid_argument("restored open reservations do not reconcile with reserved asset balances");
            }
        };
        check_sub("", account.unallocated_.assets);
        for (const auto& [id, sub] : account.sub_ledgers_) check_sub(id, sub.assets);

        account.recompute_totals();
        return account;
    }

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
                Reservation{item.side, item.quantity_remaining, item.quote_remaining,
                            item.subledger, false, item.instrument}).second)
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
    AccountSnapshot out{balances_, position_, closed_id_floor_, fill_id_floor_, {}, {},
                        home_asset_, home_decimals_, assets_};
    if (!orders_.empty()) out.last_order_id = std::max(out.last_order_id, orders_.rbegin()->first);
    if (!fills_.empty()) out.last_fill_id = std::max(out.last_fill_id, fills_.rbegin()->first);
    for (const auto& [id, res] : orders_)
        if (!res.closed)
            out.open_reservations.push_back(
                {id, res.side, res.quantity_remaining, res.quote_remaining, res.subledger, res.instrument});
    for (const auto& [id, sub] : sub_ledgers_)
        out.sub_ledgers.push_back({id, sub.balances, sub.position, sub.assets});
    return out;
}

std::int64_t Account::pending_buy_quantity(std::optional<std::string_view> subledger) const
{
    return pending_buy_quantity_for(0, subledger);
}

std::int64_t Account::pending_buy_quantity_for(InstrumentId inst, std::optional<std::string_view> subledger) const
{
    std::int64_t quantity = 0;
    for (const auto& [id, reservation] : orders_) {
        static_cast<void>(id);
        if (!reservation.closed && reservation.side == Side::buy &&
            (!multi_asset() || reservation.instrument == inst) &&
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
    if (multi_asset()) {
        if (order.instrument >= instruments_.size()) throw std::invalid_argument("unknown order instrument");
        const auto& spec = instruments_[order.instrument];
        auto assets = target.assets;
        if (order.side == Side::buy) {
            auto& q = assets.at(spec.quote_asset);
            if (order.max_spend_quote_atoms > q.available())
                throw std::runtime_error(std::format("insufficient available {}", spec.quote_asset));
            q.reserved = amount_add(q.reserved, order.max_spend_quote_atoms);
        } else {
            auto& b = assets.at(spec.base_asset);
            if (order.quantity_atoms > b.available())
                throw std::runtime_error(std::format("insufficient available {}", spec.base_asset));
            b.reserved = amount_add(b.reserved, order.quantity_atoms);
        }
        orders_.emplace(order.id, Reservation{order.side, order.quantity_atoms, order.max_spend_quote_atoms,
                                              std::string(subledger), false, order.instrument});
        target.assets = std::move(assets);
        recompute_totals();
        return;
    }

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
    orders_.emplace(order.id, Reservation{order.side, order.quantity_atoms, order.max_spend_quote_atoms,
                                          std::string(subledger), false, order.instrument});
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
    if (reservation.closed || reservation.side != fill.side || fill.quantity_atoms > reservation.quantity_remaining ||
        (multi_asset() && fill.instrument != reservation.instrument))
        throw std::runtime_error("fill does not match an open order");
    auto& target = bucket(reservation.subledger);

    if (multi_asset()) {
        const auto& spec = instruments_.at(fill.instrument);
        auto assets = target.assets;
        auto position = target.position;
        auto& base_h = assets.at(spec.base_asset);
        auto& quote_h = assets.at(spec.quote_asset);
        if (fill.side == Side::buy) {
            const auto spent_q = amount_add(fill.quote_atoms, fill.fee_quote_atoms);
            reservation.quote_remaining = amount_subtract(reservation.quote_remaining, spent_q);
            std::int64_t cost_home = spent_q;
            if (spec.quote_asset != home_asset_) {
                cost_home = spent_q == quote_h.total ? quote_h.cost_basis_home
                    : amount_fraction(quote_h.cost_basis_home, spent_q, quote_h.total, true);
                quote_h.cost_basis_home = amount_subtract(quote_h.cost_basis_home, cost_home);
            }
            quote_h.reserved = amount_subtract(quote_h.reserved, spent_q);
            quote_h.total = amount_subtract(quote_h.total, spent_q);
            base_h.total = amount_add(base_h.total, fill.quantity_atoms);
            if (spec.base_asset == home_asset_)
                position.realized_pnl_quote = signed_add(position.realized_pnl_quote,
                                                         signed_subtract(fill.quantity_atoms, cost_home));
            else
                base_h.cost_basis_home = amount_add(base_h.cost_basis_home, cost_home);
        } else {
            const auto proceeds_q = amount_subtract(fill.quote_atoms, fill.fee_quote_atoms);
            std::int64_t sold_cost_home = fill.quantity_atoms;
            if (spec.base_asset != home_asset_) {
                sold_cost_home = fill.quantity_atoms == base_h.total ? base_h.cost_basis_home
                    : amount_fraction(base_h.cost_basis_home, fill.quantity_atoms, base_h.total, true);
                base_h.cost_basis_home = amount_subtract(base_h.cost_basis_home, sold_cost_home);
            }
            base_h.reserved = amount_subtract(base_h.reserved, fill.quantity_atoms);
            base_h.total = amount_subtract(base_h.total, fill.quantity_atoms);
            quote_h.total = amount_add(quote_h.total, proceeds_q);
            if (spec.quote_asset == home_asset_)
                position.realized_pnl_quote = signed_add(position.realized_pnl_quote,
                                                         signed_subtract(proceeds_q, sold_cost_home));
            else if (proceeds_q > 0)
                quote_h.cost_basis_home = amount_add(quote_h.cost_basis_home, sold_cost_home);
            else
                position.realized_pnl_quote = signed_subtract(position.realized_pnl_quote, sold_cost_home);
        }
        reservation.quantity_remaining = amount_subtract(reservation.quantity_remaining, fill.quantity_atoms);
        auto prev_assets = target.assets;
        auto prev_pos = target.position;
        target.assets = std::move(assets);
        target.position = position;
        try {
            recompute_totals();
            fills_.emplace(fill.id, fill);
        } catch (...) {
            target.assets = std::move(prev_assets);
            target.position = prev_pos;
            recompute_totals();
            throw;
        }
        found->second = std::move(reservation);
        return true;
    }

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
    if (multi_asset()) {
        const auto& spec = instruments_.at(found->second.instrument);
        if (found->second.side == Side::buy)
            target.assets.at(spec.quote_asset).reserved =
                amount_subtract(target.assets.at(spec.quote_asset).reserved, found->second.quote_remaining);
        else
            target.assets.at(spec.base_asset).reserved =
                amount_subtract(target.assets.at(spec.base_asset).reserved, found->second.quantity_remaining);
        found->second.quote_remaining = 0;
        found->second.closed = true;
        recompute_totals();
        return true;
    }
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
