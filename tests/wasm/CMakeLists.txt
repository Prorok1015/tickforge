add_executable(wasm_tests wasm_tests.cpp)
target_link_libraries(wasm_tests PRIVATE tickforge_wasm tickforge_engine)
tickforge_enable_warnings(wasm_tests)
add_test(NAME wasm_contract COMMAND wasm_tests)
add_test(NAME wasm_cached_module_shutdown
         COMMAND wasm_tests --cached-module-shutdown)
