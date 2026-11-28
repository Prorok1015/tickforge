#include "paper_tui.hpp"
#include <tickforge/console/console.hpp>
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <format>
#include <iostream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace tickforge::app {
namespace {

class Screen {
public:
    Screen()
    {
#ifdef _WIN32
        output_ = GetStdHandle(STD_OUTPUT_HANDLE);
        active_ = GetConsoleMode(output_, &mode_) &&
            SetConsoleMode(output_, mode_ | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#else
        active_ = true;
#endif
        if (active_) write_console("\x1b[?1049h");
    }

    ~Screen()
    {
        if (!active_) return;
        write_console("\x1b[?1049l");
#ifdef _WIN32
        SetConsoleMode(output_, mode_);
#endif
    }

    bool active() const { return active_; }

private:
    bool active_ = false;
#ifdef _WIN32
    HANDLE output_{};
    DWORD mode_{};
#endif
};

std::string_view status_text(OrderStatus status)
{
    switch (status) {
    case OrderStatus::filled: return "Filled";
    case OrderStatus::partially_filled: return "Partial / remainder cancelled";
    case OrderStatus::cancelled: return "Cancelled";
    case OrderStatus::rejected: return "Rejected";
    case OrderStatus::open: return "Open";
    }
    return "Unknown";
}

std::string_view side_text(Side side) { return side == Side::buy ? "Buy" : "Sell"; }

} // namespace

bool PaperTui::supported()
{
#ifdef _WIN32
    return _isatty(_fileno(stdin)) && _isatty(_fileno(stdout));
#else
    const auto* term = std::getenv("TERM");
    return isatty(fileno(stdin)) && isatty(fileno(stdout)) && term && std::string_view(term) != "dumb";
#endif
}

void PaperTui::record(const execution::OrderReport& report, const EventTime& submitted, std::string_view signal)
{
    const auto [it, inserted] = index_.try_emplace(report.order.id, orders_.size());
    if (inserted) {
        orders_.push_back({report.order, report.result.status, report.filled_quantity_atoms,
            submitted.ordinal, std::string(signal), {}, {}});
    }
    auto& entry = orders_[it->second];
    entry.status = report.result.status;
    entry.filled = report.filled_quantity_atoms;
    entry.reason = report.result.reason;
    entry.fills.insert(entry.fills.end(), report.result.fills.begin(), report.result.fills.end());
}

void PaperTui::show(const engine::Session& session, const PaperScenario& scenario, const PaperTotals& totals,
                    std::string_view recording, std::string_view config) const
{
    const Screen screen;
    if (!screen.active()) return;
    enum class View { summary, orders, detail };
    View view = View::summary;
    constexpr std::size_t page_size = 8;
    std::size_t order_page = 0;
    std::size_t fill_page = 0;
    std::size_t selected = 0;
    const auto home = scenario.home_spec();
    const auto value = session.valuation();

    for (;;) {
        std::string frame = "TICKFORGE / REPLAY REPORT\n" + std::string(recording)
            + "\n" + std::string(config) + "\n\n";
        if (view == View::summary) {
            frame += value ? std::format("Net P&L       {} {}\nEnding equity {} {}\n",
                signed_money_text(value->total_pnl_quote, home), home.quote_asset,
                money_text(value->equity_quote, home), home.quote_asset)
                : "Net P&L and ending equity unavailable (missing trusted bid)\n";
            frame += std::format("Fees          {} {}\n\n{} requests / {} fills / {} rejected\n"
                "{} filled / {} partial / {} cancelled without fills\n",
                money_text(totals.fees, home), home.quote_asset, totals.requests, totals.fills,
                totals.rejected, totals.fully_filled, totals.partially_filled, totals.cancelled);
            if (totals.fill_stats.near_gap)
                frame += std::format("\nData warning: {} of {} fills within 1 s of a data gap.\n",
                    totals.fill_stats.near_gap, totals.fills);
        } else if (view == View::orders) {
            frame += std::format("ORDERS ({})\n", orders_.size());
            frame += "   #  Side  Market     Filled / Requested\n";
            for (std::size_t i = order_page; i < std::min(order_page + page_size, orders_.size()); ++i) {
                const auto& entry = orders_[i];
                const auto& spec = scenario.config.instrument_at(entry.order.instrument);
                frame += std::format("{:>4}  {:<4}  {:<10} {} / {}  {}\n", i + 1,
                    side_text(entry.order.side), spec.symbol, quantity_text(entry.filled, spec),
                    quantity_text(entry.order.quantity_atoms, spec), status_text(entry.status));
            }
            if (orders_.empty()) frame += "No order reports in this replay.\n";
            else frame += "\nEnter a row number for details.\n";
        } else {
            const auto& entry = orders_[selected];
            const auto& spec = scenario.config.instrument_at(entry.order.instrument);
            frame += std::format("ORDER #{} / {} {}\n{}\nFilled {} of {} {}\nSubmitted at event #{}\n",
                entry.order.id, side_text(entry.order.side), spec.symbol, status_text(entry.status),
                quantity_text(entry.filled, spec), quantity_text(entry.order.quantity_atoms, spec),
                spec.base_asset, entry.event);
            if (!entry.signal.empty()) frame += "Signal: " + entry.signal + "\n";
            if (!entry.reason.empty()) frame += "Reason: " + entry.reason + "\n";
            frame += "\nFILLS\n";
            for (std::size_t i = fill_page; i < std::min(fill_page + page_size, entry.fills.size()); ++i) {
                const auto& fill = entry.fills[i];
                frame += std::format("#{}  {} {} at {} {}  {}\n", fill.id,
                    quantity_text(fill.quantity_atoms, spec), spec.base_asset,
                    price_text(fill.price_atoms, spec), spec.quote_asset,
                    fill.liquidity == Liquidity::maker ? "maker" : "taker");
            }
            if (entry.fills.empty()) frame += "No fills.\n";
        }

        std::erase_if(frame, [](unsigned char ch) { return ch < 32 && ch != '\n' && ch != '\t'; });
        write_console("\x1b[2J\x1b[H" + frame + "\n[s] Summary  [o] Orders  [n/p] Next/previous page  [q] Quit\n> ");
        std::fflush(stdout);
        std::string input;
        if (!std::getline(std::cin, input) || input == "q") return;
        if (input == "s") view = View::summary;
        else if (input == "o") view = View::orders;
        else if (view != View::summary) {
            auto& offset = view == View::orders ? order_page : fill_page;
            const auto size = view == View::orders ? orders_.size() : orders_[selected].fills.size();
            if (input == "n" && offset + page_size < size) offset += page_size;
            if (input == "p" && offset >= page_size) offset -= page_size;
            if (view == View::orders) {
                std::size_t row{};
                const auto end = input.data() + input.size();
                const auto [ptr, error] = std::from_chars(input.data(), end, row);
                if (error == std::errc{} && ptr == end && row > 0 && row <= orders_.size()) {
                    selected = row - 1;
                    fill_page = 0;
                    view = View::detail;
                }
            }
        }
    }
}

} // namespace tickforge::app
