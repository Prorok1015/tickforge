add_executable(tickforge_web src/replay.cpp src/experiments.cpp)
target_link_libraries(tickforge_web PRIVATE tickforge_scenario tickforge_research tomlplusplus)
tickforge_enable_warnings(tickforge_web)

if(EMSCRIPTEN)
    set(web_output "${PROJECT_BINARY_DIR}/web")
    set_target_properties(tickforge_web PROPERTIES
        OUTPUT_NAME "tickforge-research"
        SUFFIX ".mjs"
        RUNTIME_OUTPUT_DIRECTORY "${web_output}")
    target_link_options(tickforge_web PRIVATE
        --no-entry
        -fexceptions
        -sALLOW_MEMORY_GROWTH=1
        -sFORCE_FILESYSTEM=1
        -sENVIRONMENT=worker
        -sMODULARIZE=1
        -sEXPORT_ES6=1
        -sEXPORTED_FUNCTIONS=_tickforge_replay,_tickforge_compare,_tickforge_optimize
        -sEXPORTED_RUNTIME_METHODS=ccall,FS)
    set(web_assets index.html app.mjs worker.mjs styles.css)
    list(TRANSFORM web_assets PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
    add_custom_target(tickforge_web_assets ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory "${web_output}/examples"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${web_assets} "${web_output}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PROJECT_SOURCE_DIR}/examples/threshold-market.csv"
            "${PROJECT_SOURCE_DIR}/examples/threshold.toml"
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/threshold-compare.toml"
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/threshold-search.toml"
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/threshold-holdout.csv"
            "${web_output}/examples"
        VERBATIM)
    add_dependencies(tickforge_web tickforge_web_assets)
elseif(BUILD_TESTING)
    add_test(NAME web_replay_cli_parity COMMAND ${CMAKE_COMMAND}
        -DCLI=$<TARGET_FILE:tickforge>
        -DWEB=$<TARGET_FILE:tickforge_web>
        -DEXAMPLES=${PROJECT_SOURCE_DIR}/examples
        -P ${PROJECT_SOURCE_DIR}/tests/web/replay_parity.cmake)
    add_test(NAME web_research_workflows COMMAND ${CMAKE_COMMAND}
        -DWEB=$<TARGET_FILE:tickforge_web>
        -DEXAMPLES=${PROJECT_SOURCE_DIR}/examples
        -DWEB_EXAMPLES=${CMAKE_CURRENT_SOURCE_DIR}/examples
        -P ${PROJECT_SOURCE_DIR}/tests/web/research_workflows.cmake)
endif()
