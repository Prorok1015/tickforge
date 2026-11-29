if(EMSCRIPTEN)
    # Share guest configuration types without building the native interpreter.
    add_library(tickforge_wasm INTERFACE)
    target_include_directories(tickforge_wasm INTERFACE include)
    return()
endif()

add_library(tickforge_wasm
    include/tickforge/wasm/runtime_resolver.hpp
    include/tickforge/wasm/wasm_runtime.hpp
    include/tickforge/wasm/wasm_strategy.hpp
    src/runtime_resolver.cpp
    src/wasm_runtime.cpp
    src/wasm_strategy.cpp
)
target_include_directories(tickforge_wasm PUBLIC include)
target_link_libraries(tickforge_wasm
    PUBLIC tickforge_core tickforge_strategy
    PRIVATE wamr_vmlib tomlplusplus
)
tickforge_enable_warnings(tickforge_wasm)
