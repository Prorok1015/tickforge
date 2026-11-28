find_package(Boost 1.74 REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)
find_package(nlohmann_json 3.10 REQUIRED)
foreach(_imp_tgt IN ITEMS Boost::headers OpenSSL::SSL OpenSSL::Crypto nlohmann_json::nlohmann_json)
    if(TARGET ${_imp_tgt})
        set_property(TARGET ${_imp_tgt} PROPERTY IMPORTED_GLOBAL TRUE)
    endif()
endforeach()

add_library(tickforge_binance
    include/tickforge/adapters/binance/binance_protocol.hpp
    include/tickforge/adapters/binance/capture.hpp
    include/tickforge/adapters/binance/live_feed.hpp
    src/binance_protocol.cpp
    src/live_feed.cpp
)
target_include_directories(tickforge_binance PUBLIC include)
target_link_libraries(tickforge_binance
    PUBLIC tickforge_core
    PRIVATE tickforge_console Boost::headers OpenSSL::SSL OpenSSL::Crypto
        Threads::Threads nlohmann_json::nlohmann_json
)
if(WIN32)
    target_compile_definitions(tickforge_binance PRIVATE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(tickforge_binance PRIVATE crypt32 ws2_32)
endif()
tickforge_enable_warnings(tickforge_binance)
