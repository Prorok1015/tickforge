#pragma once

#include <tickforge/core/instrument.hpp>
#include <cstdint>
#include <string>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

namespace tickforge {

struct EventTime {
    std::int64_t ordinal;
    std::int64_t exchange_ns;
    std::int64_t receive_unix_ns;
    std::int64_t receive_elapsed_ns;
};

// Which side crossed the spread: a buy aggressor lifted asks, a sell aggressor hit bids.
// Resting limit orders are filled only by the opposite aggressor. Unknown in v1-v3 files.
enum class Aggressor { unknown, buy, sell };

struct Trade {
    std::int64_t price_atoms;
    std::int64_t quantity_atoms;
    std::int64_t trade_id = 0; // venue trade ID, consecutive per symbol; 0 = unknown
    Aggressor aggressor = Aggressor::unknown;
};

struct Level {
    std::int64_t price_atoms;
    std::int64_t quantity_atoms;
};

struct BookSnapshot {
    std::int64_t last_update_id;
    std::vector<Level> bids;
    std::vector<Level> asks;
    bool requires_bridge = false;
};

// Local lifecycle event: quotes must not survive a broken connection.
struct BookReset {
    std::string reason;
};

struct BookUpdate {
    std::int64_t first_update_id;
    std::int64_t last_update_id;
    std::vector<Level> bids;
    std::vector<Level> asks;
};

struct MarketEvent {
    EventTime time;
    std::variant<Trade, BookSnapshot, BookUpdate, BookReset> data;
    InstrumentId instrument = 0;
};

// A person's command to a running session (manual control). The engine decides
// whether it applies; once applied it is recorded with the market events (format v6)
// after the event the session had processed, so a replay applies it at the same point.
enum class ControlAction {
    pause,   // no new buys; selling and closing stay possible (reduce-only, trigger "manual")
    resume,  // lift a manual pause (not a risk limit)
    cancel,  // cancel one open order
    close,   // sell the whole free position at market
    kill,    // stop all trading for the rest of the session and cancel every open order
};
std::string_view control_name(ControlAction action);           // "pause", ...
std::optional<ControlAction> parse_control_action(std::string_view name);

struct ControlCommand {
    ControlAction action = ControlAction::pause;
    std::int64_t order_id = 0;    // cancel
    InstrumentId instrument = 0;  // close
    bool operator==(const ControlCommand&) const = default;
};

struct ControlEvent {
    std::int64_t after_ordinal = 0;      // the last market event the session had processed
    std::int64_t receive_unix_ns = 0;    // when the command was given
    std::int64_t receive_elapsed_ns = 0;
    ControlCommand command;
    bool operator==(const ControlEvent&) const = default;
};

} // namespace tickforge
