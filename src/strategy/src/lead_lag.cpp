#include <tickforge/strategy/lead_lag.hpp>
#include <tickforge/accounting/valuation.hpp>
#include <tickforge/core/amounts.hpp>
#include <algorithm>
#include <format>
#include <stdexcept>

namespace tickforge::strategy {
namespace {
const InstrumentQuote* find_market(const View& view, InstrumentId id)
{
    for (const auto& m : view.markets)
        if (m.id == id) return &m;
    return nullptr;
}

bool valid_book(const InstrumentQuote* m)
{
    return m && m->available && m->bid && m->ask &&
           m->bid->price_atoms > 0 && m->ask->price_atoms > m->bid->price_atoms &&
           m->bid->quantity_atoms > 0 && m->ask->quantity_atoms > 0;
}

std::string signed_pct_ppm(std::int64_t ppm)
{
    const auto mag = ppm < 0 ? -ppm : ppm;
    return std::format("{}{}.{:02}%", ppm < 0 ? "-" : "+", mag / 10000, (mag % 10000) / 100);
}
} // namespace

void validate_config(const LeadLagConfig& config)
{
    validate_instrument(config.leader_spec);
    validate_instrument(config.follower_spec);
    if (config.leader_id == config.follower_id)
        throw std::runtime_error("lead_lag requires distinct leader and follower instruments");
    const auto step = config.follower_spec.quantity_step_atoms;
    if (config.window_ns < LeadLag::sample_ns || config.window_ns % LeadLag::sample_ns != 0 ||
        config.window_ns > 86400LL * LeadLag::sample_ns ||
        config.signal_ppm <= 0 || config.signal_ppm >= 1000000 ||
        config.lag_ppm < 0 || config.lag_ppm >= 1000000 ||
        config.take_profit_ppm <= 0 || config.take_profit_ppm >= 1000000 ||
        config.quantity_atoms <= 0 || config.quantity_atoms % step != 0 ||
        config.quantity_atoms < config.follower_spec.min_quantity_atoms ||
        config.buy_budget_quote_atoms <= 0 ||
        config.fee_ppm < 0 || config.fee_ppm >= 1000000 ||
        config.stop_loss_ppm < 0 || config.stop_loss_ppm >= 1000000 ||
        config.cooldown_ns < 0 || (config.cooldown_ns != 0 && config.stop_loss_ppm == 0) ||
        config.max_hold_ns < 0 || config.max_gap_ns < LeadLag::sample_ns)
        throw std::runtime_error("invalid lead_lag configuration");
}

LeadLag::LeadLag(LeadLagConfig config)
    : config_(std::move(config)),
      window_samples_(static_cast<std::size_t>(config_.window_ns / sample_ns) + 1),
      cooldown_(config_.cooldown_ns)
{
    validate_config(config_);
}

std::optional<std::int64_t> LeadLag::leader_return_ppm() const
{
    if (!warm() || leader_mid2_.front() <= 0) return std::nullopt;
    return signed_subtract(leader_mid2_.back(), leader_mid2_.front()) * 1000000 / leader_mid2_.front();
}

std::optional<std::int64_t> LeadLag::follower_return_ppm() const
{
    if (!warm() || follower_mid2_.front() <= 0) return std::nullopt;
    return signed_subtract(follower_mid2_.back(), follower_mid2_.front()) * 1000000 / follower_mid2_.front();
}

std::string LeadLag::status() const
{
    if (!warm()) {
        const auto have = leader_mid2_.empty() ? 0LL : static_cast<std::int64_t>(leader_mid2_.size() - 1);
        const auto need = config_.window_ns / sample_ns;
        return std::format("warming up {} & {}: {}s of {}s",
                           config_.leader_spec.symbol, config_.follower_spec.symbol, have, need);
    }
    const auto lr = *leader_return_ppm();
    const auto fr = *follower_return_ppm();
    return std::format("{} {} vs {} {} | lag {} (need leader >= {}, lag >= {})",
                       config_.leader_spec.symbol, signed_pct_ppm(lr),
                       config_.follower_spec.symbol, signed_pct_ppm(fr),
                       signed_pct_ppm(lr - fr), signed_pct_ppm(config_.signal_ppm), signed_pct_ppm(config_.lag_ppm));
}

void LeadLag::push_sample(std::int64_t now_ns, std::int64_t l_mid2, std::int64_t f_mid2)
{
    const auto slot = now_ns / sample_ns;
    if (!last_slot_) {
        leader_mid2_.push_back(l_mid2);
        follower_mid2_.push_back(f_mid2);
        last_slot_ = slot;
        last_l_mid2_ = l_mid2;
        last_f_mid2_ = f_mid2;
        return;
    }
    while (*last_slot_ + 1 < slot) {
        leader_mid2_.push_back(*last_l_mid2_);
        follower_mid2_.push_back(*last_f_mid2_);
        if (leader_mid2_.size() > window_samples_) { leader_mid2_.pop_front(); follower_mid2_.pop_front(); }
        ++*last_slot_;
    }
    if (*last_slot_ < slot) {
        leader_mid2_.push_back(l_mid2);
        follower_mid2_.push_back(f_mid2);
        if (leader_mid2_.size() > window_samples_) { leader_mid2_.pop_front(); follower_mid2_.pop_front(); }
        last_slot_ = slot;
    } else {
        leader_mid2_.back() = l_mid2;
        follower_mid2_.back() = f_mid2;
    }
    last_l_mid2_ = l_mid2;
    last_f_mid2_ = f_mid2;
}

std::vector<Action> LeadLag::on_market(const View& view)
{
    if (view.time.ordinal <= last_ordinal_) throw std::runtime_error("strategy events must advance in order");
    last_ordinal_ = view.time.ordinal;
    const auto now_ns = view.time.receive_elapsed_ns;

    const auto* m_leader = find_market(view, config_.leader_id);
    const auto* m_follower = find_market(view, config_.follower_id);
    if (!m_follower) return {};

    // Follower balances/position: pull from view.assets when populated, else view.balances/position.
    std::int64_t held_base = view.balances.base_total, avail_base = view.balances.available_base();
    std::int64_t avail_quote = view.balances.available_quote();
    std::int64_t cost_quote = view.position.base_cost_quote;
    if (!view.assets.empty()) {
        if (const auto b_it = view.assets.find(config_.follower_spec.base_asset); b_it != view.assets.end()) {
            held_base = b_it->second.total;
            avail_base = b_it->second.available();
            cost_quote = b_it->second.cost_basis_home;
        }
        if (const auto q_it = view.assets.find(config_.follower_spec.quote_asset); q_it != view.assets.end())
            avail_quote = q_it->second.available();
    }
    const accounting::Balances pair_bal{avail_quote, 0, held_base, held_base - avail_base};
    const accounting::Position pair_pos{cost_quote, view.position.realized_pnl_quote};
    View follower_view = view;
    follower_view.balances = pair_bal;
    follower_view.position = pair_pos;

    std::vector<Action> actions;
    if (const auto until = cooldown_.observe(follower_view))
        actions.push_back(Notice{std::format("stop-loss closed the position; no buys until elapsed={} ns", *until)});
    if (held_base == 0) entry_ns_.reset();
    else if (!entry_ns_) entry_ns_ = now_ns;

    const bool both_usable = valid_book(m_leader) && valid_book(m_follower);
    if (both_usable) {
        if (last_usable_ns_ && now_ns - *last_usable_ns_ > config_.max_gap_ns) {
            leader_mid2_.clear();
            follower_mid2_.clear();
            last_slot_.reset();
            announced_warm_ = false;
            actions.push_back(Notice{std::format("no usable cross quotes for {} s; warming up again",
                                                 (now_ns - *last_usable_ns_) / sample_ns)});
        }
        last_usable_ns_ = now_ns;
        push_sample(now_ns, amount_add(m_leader->bid->price_atoms, m_leader->ask->price_atoms),
                    amount_add(m_follower->bid->price_atoms, m_follower->ask->price_atoms));
        if (warm() && !announced_warm_) {
            announced_warm_ = true;
            actions.push_back(Notice{std::format("lead_lag warm-up complete ({} -> {})",
                                                 config_.leader_spec.symbol, config_.follower_spec.symbol)});
        }
    }

    if (!view.open_orders.empty() || !valid_book(m_follower)) return actions;

    const auto& f_spec = config_.follower_spec;
    const auto step = f_spec.quantity_step_atoms;

    // Exit rules on held follower inventory do not require the leader book to be fresh.
    if (held_base > 0) {
        if (!view.sells_allowed) return actions;
        const auto lot = (std::min(avail_base, config_.quantity_atoms) / step) * step;
        if (config_.stop_loss_ppm > 0 &&
            stop_triggered(m_follower->bid->price_atoms, pair_bal, pair_pos, config_.stop_loss_ppm, f_spec) &&
            meets_venue_minimums(m_follower->bid->price_atoms, lot, true, f_spec)) {
            cooldown_.sent(Signal::stop_loss);
            const auto id = next_id_;
            next_id_ = amount_add(next_id_, 1);
            actions.push_back(Place{{id, Side::sell, lot, 0, OrderType::market, 0, false, config_.follower_id},
                                    Signal::stop_loss});
            return actions;
        }
        // Optional time-stop if follower failed to catch up within max_hold_ns.
        if (config_.max_hold_ns > 0 && entry_ns_ && now_ns - *entry_ns_ >= config_.max_hold_ns) {
            const auto capped = (std::min({avail_base, config_.quantity_atoms, m_follower->bid->quantity_atoms}) / step) * step;
            if (meets_venue_minimums(m_follower->bid->price_atoms, capped, true, f_spec)) {
                cooldown_.sent(Signal::take_profit);
                const auto id = next_id_;
                next_id_ = amount_add(next_id_, 1);
                actions.push_back(Notice{std::format("lead_lag max_hold ({} s) reached; closing {}",
                                                     config_.max_hold_ns / sample_ns, f_spec.symbol)});
                actions.push_back(Place{{id, Side::sell, capped, 0, OrderType::market, 0, false, config_.follower_id},
                                        Signal::take_profit});
                return actions;
            }
        }
        const auto avg = accounting::average_cost_price(pair_bal, pair_pos, f_spec);
        const auto target = avg ? amount_multiply_divide(*avg, 1000000 + config_.take_profit_ppm, 1000000, true) : 0;
        const auto sell_qty = (std::min({avail_base, config_.quantity_atoms, m_follower->bid->quantity_atoms}) / step) * step;
        if (avg && m_follower->bid->price_atoms >= target &&
            meets_venue_minimums(m_follower->bid->price_atoms, sell_qty, true, f_spec) &&
            sale_covers_cost(m_follower->bid->price_atoms, sell_qty, pair_bal, pair_pos, config_.fee_ppm, f_spec)) {
            cooldown_.sent(Signal::take_profit);
            const auto id = next_id_;
            next_id_ = amount_add(next_id_, 1);
            actions.push_back(Place{{id, Side::sell, sell_qty, 0, OrderType::market, 0, false, config_.follower_id},
                                    Signal::take_profit});
        }
        return actions;
    }

    // Flat: enter follower when leader rallied and follower lags behind.
    if (!both_usable || !warm() || !view.buys_allowed || cooldown_.blocks_buys(now_ns)) return actions;
    const auto lr = *leader_return_ppm();
    const auto fr = *follower_return_ppm();
    if (lr < config_.signal_ppm || lr - fr < config_.lag_ppm) return actions;

    const auto budget = std::min(config_.buy_budget_quote_atoms, avail_quote);
    if (budget <= 0 || (f_spec.market_min_notional && budget < f_spec.min_notional_quote_atoms) ||
        !meets_venue_minimums(m_follower->ask->price_atoms, config_.quantity_atoms, true, f_spec))
        return actions;

    cooldown_.sent(Signal::buy);
    const auto id = next_id_;
    next_id_ = amount_add(next_id_, 1);
    actions.push_back(Notice{std::format("lead_lag signal: {} {} leads {} {} (lag {})",
        config_.leader_spec.symbol, signed_pct_ppm(lr), f_spec.symbol, signed_pct_ppm(fr), signed_pct_ppm(lr - fr))});
    actions.push_back(Place{{id, Side::buy, config_.quantity_atoms, budget, OrderType::market, 0, false, config_.follower_id},
                            Signal::buy});
    return actions;
}

} // namespace tickforge::strategy
