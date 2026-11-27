#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <stdexcept>

namespace tickforge::accounting {

Valuation value_at(const Balances& balances, const Position& position, std::int64_t mark_price_atoms,
                   const InstrumentSpec& spec)
{
    if (mark_price_atoms <= 0) throw std::invalid_argument("mark price must be positive");
    const auto value = spec.notional_atoms(mark_price_atoms, balances.base_total, false);
    const auto unrealized = signed_subtract(value, position.base_cost_quote);
    return {mark_price_atoms, value, unrealized, signed_add(position.realized_pnl_quote, unrealized),
            amount_add(balances.quote_total, value)};
}

Valuation value_at(const Account& account, std::int64_t mark_price_atoms, const InstrumentSpec& spec)
{
    return value_at(account.balances(), account.position(), mark_price_atoms, spec);
}

std::optional<std::int64_t> average_cost_price(const Balances& balances, const Position& position,
                                               const InstrumentSpec& spec)
{
    if (balances.base_total == 0) return std::nullopt;
    return spec.implied_price_atoms(position.base_cost_quote, balances.base_total, true);
}

namespace {
std::optional<std::int64_t> mark_asset_to_home(std::string_view asset, std::int64_t qty_atoms,
                                               std::string_view home_asset,
                                               const std::vector<InstrumentSpec>& instruments,
                                               const std::vector<std::optional<std::int64_t>>& mark_bids)
{
    if (qty_atoms == 0) return std::int64_t{0};
    // 1. Direct pair (asset / home_asset), e.g. BTCUSDT or ETHUSDT.
    for (std::size_t i = 0; i < instruments.size() && i < mark_bids.size(); ++i) {
        if (instruments[i].base_asset == asset && instruments[i].quote_asset == home_asset &&
            mark_bids[i] && *mark_bids[i] > 0) {
            return instruments[i].notional_atoms(*mark_bids[i], qty_atoms, false);
        }
    }
    // 2. Two-hop cross path (asset / bridge -> bridge / home_asset), e.g. DOGEBTC -> BTCUSDT.
    for (std::size_t i = 0; i < instruments.size() && i < mark_bids.size(); ++i) {
        if (instruments[i].base_asset != asset || !mark_bids[i] || *mark_bids[i] <= 0) continue;
        const auto bridge_atoms = instruments[i].notional_atoms(*mark_bids[i], qty_atoms, false);
        const auto& bridge = instruments[i].quote_asset;
        for (std::size_t j = 0; j < instruments.size() && j < mark_bids.size(); ++j) {
            if (instruments[j].base_asset == bridge && instruments[j].quote_asset == home_asset &&
                mark_bids[j] && *mark_bids[j] > 0) {
                return instruments[j].notional_atoms(*mark_bids[j], bridge_atoms, false);
            }
        }
    }
    return std::nullopt;
}
} // namespace

std::optional<Valuation> value_portfolio(const std::map<std::string, AssetHolding, std::less<>>& assets,
                                         std::int64_t realized_pnl_home, std::string_view home_asset,
                                         const std::vector<InstrumentSpec>& instruments,
                                         const std::vector<std::optional<std::int64_t>>& mark_bids)
{
    const auto home_it = assets.find(home_asset);
    const std::int64_t home_cash = home_it == assets.end() ? 0 : home_it->second.total;
    std::int64_t market_value = 0, cost_sum = 0;
    for (const auto& [name, h] : assets) {
        if (name == home_asset) continue;
        cost_sum = amount_add(cost_sum, h.cost_basis_home);
        if (h.total == 0) continue;
        const auto val = mark_asset_to_home(name, h.total, home_asset, instruments, mark_bids);
        if (!val) return std::nullopt;
        market_value = amount_add(market_value, *val);
    }
    const auto unrealized = signed_subtract(market_value, cost_sum);
    const std::int64_t mark0 = (!mark_bids.empty() && mark_bids[0]) ? *mark_bids[0] : 0;
    return Valuation{mark0, market_value, unrealized, signed_add(realized_pnl_home, unrealized),
                     amount_add(home_cash, market_value)};
}

std::optional<Valuation> value_portfolio(const Account& account,
                                         const std::vector<std::optional<std::int64_t>>& mark_bids,
                                         std::string_view subledger)
{
    if (!account.multi_asset()) {
        const auto& b = subledger.empty() ? account.balances() : account.subledger(subledger).balances;
        const auto& p = subledger.empty() ? account.position() : account.subledger(subledger).position;
        if (b.base_total == 0)
            return Valuation{(!mark_bids.empty() && mark_bids[0]) ? *mark_bids[0] : 0,
                             0, 0, p.realized_pnl_quote, b.quote_total};
        if (mark_bids.empty() || !mark_bids[0] || *mark_bids[0] <= 0) return std::nullopt;
        return value_at(b, p, *mark_bids[0]);
    }
    const auto& map = subledger.empty() ? account.assets() : account.subledger(subledger).assets;
    const auto realized = subledger.empty() ? account.position().realized_pnl_quote
                                            : account.subledger(subledger).position.realized_pnl_quote;
    return value_portfolio(map, realized, account.home_asset(), account.instruments(), mark_bids);
}

} // namespace tickforge::accounting
