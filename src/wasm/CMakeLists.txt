add_library(tickforge_wasm
    include/tickforge/wasm/wasm_runtime.hpp
    include/tickforge/wasm/wasm_strategy.hpp
    src/wasm_runtime.cpp
    src/wasm_strategy.cpp
)
target_include_directories(tickforge_wasm PUBLIC include)
target_link_libraries(tickforge_wasm
    PUBLIC tickforge_core tickforge_strategy
    PRIVATE wamr_vmlib
)
tickforge_enable_warnings(tickforge_wasm)
