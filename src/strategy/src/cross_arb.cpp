#include <tickforge/strategy/cross_arb.hpp>
#include <tickforge/core/amounts.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <stdexcept>

namespace tickforge::strategy {
namespace {
double real_price(std::int64_t price_atoms, const InstrumentSpec& spec)
{
    return static_cast<double>(price_atoms) / static_cast<double>(spec.price_scale());
}

const InstrumentQuote* find_market(const View& view, InstrumentId id)
{
    for (const auto& m : view.markets)
        if (m.id == id) return &m;
    return nullptr;
}

std::int64_t available_asset(const View& view, std::string_view asset)
{
    const auto it = view.assets.find(asset);
    return it == view.assets.end() ? 0 : it->second.available();
}

// Rounds quantity down to `spec.quantity_step_atoms` and checks venue minimums at `price`.
std::int64_t align_and_check_qty(std::int64_t raw_qty, std::int64_t price_atoms, const InstrumentSpec& spec)
{
    if (raw_qty <= 0 || price_atoms <= 0 || spec.quantity_step_atoms <= 0) return 0;
    const std::int64_t step = spec.market_step_atoms > 0
        ? std::max(spec.quantity_step_atoms, spec.market_step_atoms)
        : spec.quantity_step_atoms;
    const auto qty = (raw_qty / step) * step;
    if (!meets_venue_minimums(price_atoms, qty, true, spec)) return 0;
    return qty;
}

// Maximum base quantity buyable at `ask_price` within `budget_quote` including `fee_ppm`.
std::int64_t max_buyable_qty(std::int64_t budget_quote, std::int64_t ask_price,
                             std::int64_t top_ask_qty, std::int64_t fee_ppm, const InstrumentSpec& spec)
{
    if (budget_quote <= 0 || ask_price <= 0 || top_ask_qty <= 0) return 0;
    const std::int64_t step = spec.market_step_atoms > 0
        ? std::max(spec.quantity_step_atoms, spec.market_step_atoms)
        : spec.quantity_step_atoms;
    // Net quote available before fee ~ budget * 1e6 / (1e6 + fee_ppm).
    const auto net_quote = amount_multiply_divide(budget_quote, 1000000, 1000000 + fee_ppm, false);
    const auto est_qty = amount_multiply_divide(net_quote, spec.price_scale(), ask_price, false);
    // Convert quote scale -> base quantity scale if quote_decimals != quantity_decimals.
    std::int64_t raw_qty = est_qty;
    if (spec.quantity_decimals > spec.quote_decimals) {
        for (int i = 0; i < spec.quantity_decimals - spec.quote_decimals; ++i)
            raw_qty = std::min(top_ask_qty, raw_qty <= INT64_MAX / 10 ? raw_qty * 10 : top_ask_qty);
    } else if (spec.quote_decimals > spec.quantity_decimals) {
        for (int i = 0; i < spec.quote_decimals - spec.quantity_decimals; ++i) raw_qty /= 10;
    }
    auto lots = std::min(raw_qty, top_ask_qty) / step;
    while (lots > 0) {
        const auto q = lots * step;
        const auto notional = spec.notional_atoms(ask_price, q, true);
        const auto fee = amount_multiply_divide(notional, fee_ppm, 1000000, true);
        if (amount_add(notional, fee) <= budget_quote)
            return meets_venue_minimums(ask_price, q, true, spec) ? q : 0;
        --lots;
    }
    return 0;
}

// What the previous leg added to an asset; zero when it did not fill.
std::int64_t produced(const View& view, std::string_view asset, std::int64_t baseline)
{
    const auto now = available_asset(view, asset);
    return now > baseline ? now - baseline : 0;
}

std::string signed_pct_ppm(std::int64_t ppm)
{
    const auto mag = ppm < 0 ? -ppm : ppm;
    return std::format("{}{}.{:03}%", ppm < 0 ? "-" : "+", mag / 10000, (mag % 10000) / 10);
}
} // namespace

void validate_config(const CrossArbConfig& config)
{
    validate_instrument(config.anchor_spec);
    validate_instrument(config.target_spec);
    validate_instrument(config.cross_spec);
    if (config.anchor_id == config.target_id || config.anchor_id == config.cross_id ||
        config.target_id == config.cross_id)
        throw std::runtime_error("cross_arb requires three distinct instruments");
    if (config.anchor_spec.quote_asset != config.target_spec.quote_asset ||
        config.cross_spec.quote_asset != config.anchor_spec.base_asset ||
        config.cross_spec.base_asset != config.target_spec.base_asset) {
        throw std::runtime_error(std::format(
            "cross_arb triangle mismatch: anchor={} ({}/{}), target={} ({}/{}), cross={} ({}/{}); "
            "expected anchor=A/Q, target=B/Q, cross=B/A",
            config.anchor_spec.symbol, config.anchor_spec.base_asset, config.anchor_spec.quote_asset,
            config.target_spec.symbol, config.target_spec.base_asset, config.target_spec.quote_asset,
            config.cross_spec.symbol, config.cross_spec.base_asset, config.cross_spec.quote_asset));
    }
    if (config.trade_quote_atoms <= 0 || config.fee_ppm < 0 || config.fee_ppm >= 1000000 ||
        config.min_edge_ppm <= -1000000 || config.min_edge_ppm >= 1000000 || config.cooldown_ns < 0)
        throw std::runtime_error("invalid cross_arb configuration");
}

CrossArb::CrossArb(CrossArbConfig config) : config_(std::move(config)) { validate_config(config_); }

Order CrossArb::next_order(InstrumentId inst, Side side, std::int64_t qty, std::int64_t max_spend)
{
    const auto id = next_id_;
    next_id_ = amount_add(next_id_, 1);
    return {id, side, qty, side == Side::buy ? max_spend : 0, OrderType::market, 0, false, inst};
}

std::string CrossArb::status() const
{
    if (phase_ == Phase::fwd_leg2_buy_cross)
        return std::format("cycle forward leg 2/3: buying {} on {}", config_.cross_spec.base_asset, config_.cross_spec.symbol);
    if (phase_ == Phase::fwd_leg3_sell_target)
        return std::format("cycle forward leg 3/3: selling {} on {}", config_.target_spec.base_asset, config_.target_spec.symbol);
    if (phase_ == Phase::rev_leg2_sell_cross)
        return std::format("cycle reverse leg 2/3: selling {} on {}", config_.cross_spec.base_asset, config_.cross_spec.symbol);
    if (phase_ == Phase::rev_leg3_sell_anchor)
        return std::format("cycle reverse leg 3/3: selling {} on {}", config_.anchor_spec.base_asset, config_.anchor_spec.symbol);
    if (!fwd_edge_ppm_ || !rev_edge_ppm_ || !last_target_mid_ || !last_implied_mid_)
        return "waiting for synchronized books on all 3 pairs";
    return std::format("{} {:.{}f} vs implied {:.{}f} {} | net edge fwd {} / rev {} (min {}) | {} cycle(s)",
        config_.target_spec.symbol, *last_target_mid_, config_.target_spec.price_decimals,
        *last_implied_mid_, config_.target_spec.price_decimals, config_.target_spec.quote_asset,
        signed_pct_ppm(*fwd_edge_ppm_), signed_pct_ppm(*rev_edge_ppm_),
        signed_pct_ppm(config_.min_edge_ppm), cycles_);
}

std::vector<Action> CrossArb::on_market(const View& view)
{
    if (view.time.ordinal <= last_ordinal_) throw std::runtime_error("strategy events must advance in order");
    last_ordinal_ = view.time.ordinal;
    if (!view.open_orders.empty()) return {};

    const auto* m_anchor = find_market(view, config_.anchor_id);
    const auto* m_target = find_market(view, config_.target_id);
    const auto* m_cross = find_market(view, config_.cross_id);
    const bool all_ready = m_anchor && m_target && m_cross &&
        m_anchor->available && m_target->available && m_cross->available &&
        m_anchor->bid && m_anchor->ask && m_target->bid && m_target->ask && m_cross->bid && m_cross->ask;

    if (all_ready) {
        const double ask_aq = real_price(m_anchor->ask->price_atoms, config_.anchor_spec);
        const double bid_aq = real_price(m_anchor->bid->price_atoms, config_.anchor_spec);
        const double ask_bq = real_price(m_target->ask->price_atoms, config_.target_spec);
        const double bid_bq = real_price(m_target->bid->price_atoms, config_.target_spec);
        const double ask_ba = real_price(m_cross->ask->price_atoms, config_.cross_spec);
        const double bid_ba = real_price(m_cross->bid->price_atoms, config_.cross_spec);
        last_target_mid_ = 0.5 * (bid_bq + ask_bq);
        last_implied_mid_ = 0.5 * (bid_aq + ask_aq) * 0.5 * (bid_ba + ask_ba);
        const double keep = 1.0 - static_cast<double>(config_.fee_ppm) / 1000000.0;
        const double keep3 = keep * keep * keep;
        fwd_edge_ppm_ = static_cast<std::int64_t>(std::llround(((bid_bq * keep3) / (ask_aq * ask_ba) - 1.0) * 1000000.0));
        rev_edge_ppm_ = static_cast<std::int64_t>(std::llround(((bid_ba * bid_aq * keep3) / ask_bq - 1.0) * 1000000.0));
    }

    std::vector<Action> actions;
    const auto& asset_q = config_.anchor_spec.quote_asset;
    const auto& asset_a = config_.anchor_spec.base_asset;
    const auto& asset_b = config_.target_spec.base_asset;

    // Complete any in-progress 3-leg cycle using confirmed spot balances. Each leg spends
    // only what the previous leg added, so holdings of A or B outside the cycle stay put,
    // and a leg 1 that never filled ends the cycle instead of converting old holdings.
    if (phase_ == Phase::fwd_leg2_buy_cross) {
        if (!m_cross || !m_cross->available || !m_cross->ask) return {};
        const auto avail_a = produced(view, asset_a, leg_baseline_);
        if (avail_a == 0) {
            phase_ = Phase::idle;
            actions.push_back(Notice{std::format("cross_arb: leg 1 produced no {}; cycle aborted", asset_a)});
            return actions;
        }
        if (!view.buys_allowed) { phase_ = Phase::idle; return {}; }
        const auto qty_b = max_buyable_qty(avail_a, m_cross->ask->price_atoms, m_cross->ask->quantity_atoms,
                                           config_.fee_ppm, config_.cross_spec);
        if (qty_b == 0) {
            phase_ = Phase::idle;
            actions.push_back(Notice{std::format("cross_arb: {} remainder below {} minimum; cycle aborted",
                                                 asset_a, config_.cross_spec.symbol)});
            return actions;
        }
        phase_ = Phase::fwd_leg3_sell_target;
        leg_baseline_ = available_asset(view, asset_b);
        actions.push_back(Place{next_order(config_.cross_id, Side::buy, qty_b, avail_a), Signal::arb_leg});
        return actions;
    }

    if (phase_ == Phase::fwd_leg3_sell_target) {
        if (!m_target || !m_target->available || !m_target->bid) return {};
        const auto avail_b = produced(view, asset_b, leg_baseline_);
        if (avail_b == 0 || !view.sells_allowed) { phase_ = Phase::idle; return {}; }
        const auto qty_b = align_and_check_qty(std::min(avail_b, m_target->bid->quantity_atoms),
                                               m_target->bid->price_atoms, config_.target_spec);
        if (qty_b == 0) {
            phase_ = Phase::idle;
            actions.push_back(Notice{std::format("cross_arb: {} remainder below {} minimum; cycle ended",
                                                 asset_b, config_.target_spec.symbol)});
            return actions;
        }
        phase_ = Phase::idle;
        ++cycles_;
        if (config_.cooldown_ns > 0) cooldown_until_ = amount_add(view.time.receive_elapsed_ns, config_.cooldown_ns);
        actions.push_back(Place{next_order(config_.target_id, Side::sell, qty_b, 0), Signal::arb_leg});
        return actions;
    }

    if (phase_ == Phase::rev_leg2_sell_cross) {
        if (!m_cross || !m_cross->available || !m_cross->bid) return {};
        const auto avail_b = produced(view, asset_b, leg_baseline_);
        if (avail_b == 0) {
            phase_ = Phase::idle;
            actions.push_back(Notice{std::format("cross_arb: leg 1 produced no {}; cycle aborted", asset_b)});
            return actions;
        }
        if (!view.sells_allowed) { phase_ = Phase::idle; return {}; }
        const auto qty_b = align_and_check_qty(std::min(avail_b, m_cross->bid->quantity_atoms),
                                               m_cross->bid->price_atoms, config_.cross_spec);
        if (qty_b == 0) {
            phase_ = Phase::idle;
            actions.push_back(Notice{std::format("cross_arb: {} remainder below {} minimum; cycle aborted",
                                                 asset_b, config_.cross_spec.symbol)});
            return actions;
        }
        phase_ = Phase::rev_leg3_sell_anchor;
        leg_baseline_ = available_asset(view, asset_a);
        actions.push_back(Place{next_order(config_.cross_id, Side::sell, qty_b, 0), Signal::arb_leg});
        return actions;
    }

    if (phase_ == Phase::rev_leg3_sell_anchor) {
        if (!m_anchor || !m_anchor->available || !m_anchor->bid) return {};
        const auto avail_a = produced(view, asset_a, leg_baseline_);
        if (avail_a == 0 || !view.sells_allowed) { phase_ = Phase::idle; return {}; }
        const auto qty_a = align_and_check_qty(std::min(avail_a, m_anchor->bid->quantity_atoms),
                                               m_anchor->bid->price_atoms, config_.anchor_spec);
        if (qty_a == 0) {
            phase_ = Phase::idle;
            actions.push_back(Notice{std::format("cross_arb: {} remainder below {} minimum; cycle ended",
                                                 asset_a, config_.anchor_spec.symbol)});
            return actions;
        }
        phase_ = Phase::idle;
        ++cycles_;
        if (config_.cooldown_ns > 0) cooldown_until_ = amount_add(view.time.receive_elapsed_ns, config_.cooldown_ns);
        actions.push_back(Place{next_order(config_.anchor_id, Side::sell, qty_a, 0), Signal::arb_leg});
        return actions;
    }

    // Phase::idle: check whether a new forward or reverse cross-currency cycle qualifies.
    if (!all_ready || !view.buys_allowed || !view.sells_allowed) return {};
    if (cooldown_until_ && view.time.receive_elapsed_ns < *cooldown_until_) return {};
    const auto budget_q = std::min(config_.trade_quote_atoms, available_asset(view, asset_q));
    if (budget_q <= 0) return {};

    const bool try_fwd = *fwd_edge_ppm_ >= config_.min_edge_ppm && *fwd_edge_ppm_ >= *rev_edge_ppm_;
    const bool try_rev = *rev_edge_ppm_ >= config_.min_edge_ppm && !try_fwd;
    if (try_fwd) {
        const auto qty_a = max_buyable_qty(budget_q, m_anchor->ask->price_atoms, m_anchor->ask->quantity_atoms,
                                           config_.fee_ppm, config_.anchor_spec);
        // Verify Leg 2 and Leg 3 will also clear venue minimums at current top-of-book prices.
        const auto qty_b = qty_a == 0 ? 0 : max_buyable_qty(qty_a, m_cross->ask->price_atoms, m_cross->ask->quantity_atoms,
                                                            config_.fee_ppm, config_.cross_spec);
        const auto sell_b = qty_b == 0 ? 0 : align_and_check_qty(std::min(qty_b, m_target->bid->quantity_atoms),
                                                                 m_target->bid->price_atoms, config_.target_spec);
        if (qty_a > 0 && qty_b > 0 && sell_b > 0) {
            phase_ = Phase::fwd_leg2_buy_cross;
            leg_baseline_ = available_asset(view, asset_a);
            actions.push_back(Notice{std::format("cross_arb forward cycle ({} -> {} -> {} -> {}): net edge {}",
                asset_q, asset_a, asset_b, asset_q, signed_pct_ppm(*fwd_edge_ppm_))});
            actions.push_back(Place{next_order(config_.anchor_id, Side::buy, qty_a, budget_q), Signal::arb_leg});
            return actions;
        }
    }
    if (try_rev) {
        const auto qty_b = max_buyable_qty(budget_q, m_target->ask->price_atoms, m_target->ask->quantity_atoms,
                                           config_.fee_ppm, config_.target_spec);
        const auto sell_b = qty_b == 0 ? 0 : align_and_check_qty(std::min(qty_b, m_cross->bid->quantity_atoms),
                                                                 m_cross->bid->price_atoms, config_.cross_spec);
        const auto proceeds_a = sell_b == 0 ? 0
            : amount_subtract(config_.cross_spec.notional_atoms(m_cross->bid->price_atoms, sell_b, false),
                              amount_multiply_divide(config_.cross_spec.notional_atoms(m_cross->bid->price_atoms, sell_b, false),
                                                     config_.fee_ppm, 1000000, true));
        const auto sell_a = proceeds_a == 0 ? 0 : align_and_check_qty(std::min(proceeds_a, m_anchor->bid->quantity_atoms),
                                                                      m_anchor->bid->price_atoms, config_.anchor_spec);
        if (qty_b > 0 && sell_b > 0 && sell_a > 0) {
            phase_ = Phase::rev_leg2_sell_cross;
            leg_baseline_ = available_asset(view, asset_b);
            actions.push_back(Notice{std::format("cross_arb reverse cycle ({} -> {} -> {} -> {}): net edge {}",
                asset_q, asset_b, asset_a, asset_q, signed_pct_ppm(*rev_edge_ppm_))});
            actions.push_back(Place{next_order(config_.target_id, Side::buy, qty_b, budget_q), Signal::arb_leg});
            return actions;
        }
    }
    return {};
}

} // namespace tickforge::strategy
