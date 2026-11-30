# nlohmann/json v3.11.3, vendored single header (MIT, see LICENSE.MIT). Do not edit
# nlohmann/json.hpp: replace it with a newer release from https://github.com/nlohmann/json.
# One parser version for the native and the WebAssembly builds, so both read Binance
# messages the same way.
add_library(nlohmann_json INTERFACE)
add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_json)
# SYSTEM keeps the project's warning flags from applying to third-party code.
target_include_directories(nlohmann_json SYSTEM INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(nlohmann_json INTERFACE cxx_std_11)
