#include <tickforge/console/screen.hpp>
#include <tickforge/console/console.hpp>
#include <cstdlib>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace tickforge {

struct Screen::TerminalState {
#ifdef _WIN32
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    UINT code_page = GetConsoleOutputCP();
    bool configured = false;

    ~TerminalState()
    {
        if (!configured) return;
        SetConsoleMode(output, mode);
        SetConsoleOutputCP(code_page);
    }

    bool configure(bool needs_input)
    {
        if ((needs_input && !_isatty(_fileno(stdin))) || !GetConsoleMode(output, &mode)
            || !code_page || !SetConsoleOutputCP(CP_UTF8))
            return false;
        configured = SetConsoleMode(output, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
        if (!configured) SetConsoleOutputCP(code_page);
        return configured;
    }
#else
    bool configure(bool needs_input)
    {
        const auto* term = std::getenv("TERM");
        return isatty(fileno(stdout)) && (!needs_input || isatty(fileno(stdin)))
            && term && *term && std::string_view(term) != "dumb";
    }
#endif
};

Screen::Screen(bool requested, bool needs_input)
{
    if (!requested) return;
    auto state = std::make_unique<TerminalState>();
    if (state->configure(needs_input)) state_ = std::move(state);
}

Screen::~Screen() { close(); }

void Screen::open(bool hide_cursor)
{
    if (!available() || open_) return;
    open_ = true;
    write_console(hide_cursor ? "\x1b[?1049h\x1b[?25l\x1b[2J" : "\x1b[?1049h\x1b[2J");
}

void Screen::draw(std::string_view frame) const
{
    if (!open_) return;
    std::string output = "\x1b[H";
    for (auto end = frame.find('\n'); end != std::string_view::npos; end = frame.find('\n')) {
        output.append(frame.substr(0, end));
        output += "\x1b[K\n";
        frame.remove_prefix(end + 1);
    }
    output.append(frame);
    output += "\x1b[J";
    write_console(output);
    if (std::fflush(stdout) != 0) throw std::runtime_error("console flush failed");
}

void Screen::close() noexcept
{
    if (!open_) return;
    std::fputs("\x1b[?25h\x1b[?1049l", stdout);
    std::fflush(stdout);
    open_ = false;
}

} // namespace tickforge
