#pragma once

#include <memory>
#include <string_view>

namespace tickforge {

class Screen {
public:
    explicit Screen(bool requested, bool needs_input = false);
    ~Screen();
    Screen(const Screen&) = delete;
    Screen& operator=(const Screen&) = delete;

    bool available() const { return state_ != nullptr; }
    bool is_open() const { return open_; }
    void open(bool hide_cursor = false);
    void draw(std::string_view frame) const;
    void close() noexcept;

private:
    struct TerminalState;
    std::unique_ptr<TerminalState> state_;
    bool open_ = false;
};

} // namespace tickforge
