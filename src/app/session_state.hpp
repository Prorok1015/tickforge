#pragma once
#include <tickforge/engine/session.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tickforge::app {

// Reads a persisted session state file if `path` is non-empty and exists on disk;
// returns nullopt when `path` is empty or does not exist yet (first run). When
// `expected_symbol` is non-empty, refuses to restore state saved for a different symbol.
std::optional<engine::SessionState> load_session_state_if_exists(std::string_view path,
                                                                 std::string_view expected_symbol = {});
std::optional<engine::SessionState> load_session_state_if_exists(std::string_view path,
                                                                 const std::vector<std::string>& expected_symbols);

// Atomically writes `state` to `path` via `<path>.tmp` + flush/sync + rename so an
// interrupted write cannot corrupt the previous checkpoint.
void save_session_state(std::string_view path, const engine::SessionState& state,
                        std::string_view symbol = "BTCUSDT");
void save_session_state(std::string_view path, const engine::SessionState& state,
                        const std::vector<std::string>& symbols);

} // namespace tickforge::app
