find_package(nlohmann_json 3.10 REQUIRED)
if(TARGET nlohmann_json::nlohmann_json)
    set_property(TARGET nlohmann_json::nlohmann_json PROPERTY IMPORTED_GLOBAL TRUE)
endif()

# No network and no file system: the same code runs under every transport driver.
add_library(tickforge_binance_protocol
    include/tickforge/adapters/binance/binance_protocol.hpp
    include/tickforge/adapters/binance/feed_core.hpp
    src/binance_protocol.cpp
    src/feed_core.cpp
)
target_include_directories(tickforge_binance_protocol PUBLIC include)
target_link_libraries(tickforge_binance_protocol
    PUBLIC tickforge_core
    PRIVATE nlohmann_json::nlohmann_json
)
tickforge_enable_warnings(tickforge_binance_protocol)
