# The engine module for the browser workspace (web/ui) and its native check driver.
add_executable(tickforge_web engine/replay.cpp engine/experiments.cpp engine/progress.cpp engine/live.cpp engine/recordings.cpp)
target_link_libraries(tickforge_web PRIVATE tickforge_scenario tickforge_research tickforge_report
    tickforge_binance_protocol tickforge_live_view tomlplusplus nlohmann_json::nlohmann_json)
tickforge_enable_warnings(tickforge_web)

if(EMSCRIPTEN)
    set(web_output "${PROJECT_BINARY_DIR}/web/public")
    set_target_properties(tickforge_web PROPERTIES
        OUTPUT_NAME "tickforge-research"
        SUFFIX ".mjs"
        RUNTIME_OUTPUT_DIRECTORY "${web_output}")
    target_link_options(tickforge_web PRIVATE
        --no-entry
        -fexceptions
        -sALLOW_MEMORY_GROWTH=1
        # The most a 32-bit WebAssembly memory can be; past it, runs report out_of_memory.
        -sMAXIMUM_MEMORY=4GB
        -sFORCE_FILESYSTEM=1
        -sENVIRONMENT=worker
        -sMODULARIZE=1
        -sEXPORT_ES6=1
        -sEXPORTED_FUNCTIONS=_tickforge_replay,_tickforge_compare,_tickforge_optimize,_tickforge_optimize_check,_tickforge_optimize_train,_tickforge_optimize_finish,_tickforge_sha256_file,_tickforge_validate,_tickforge_live_open,_tickforge_live_metadata,_tickforge_live_connecting,_tickforge_live_message,_tickforge_live_snapshot,_tickforge_live_stale,_tickforge_live_disconnected,_tickforge_live_state,_tickforge_live_finish,_tickforge_live_close,_tickforge_live_take_recording,_tickforge_live_continue,_tickforge_live_reloaded,_tickforge_live_control,_tickforge_live_show,_tickforge_recording_summary,_malloc,_free
        -sEXPORTED_RUNTIME_METHODS=ccall,FS,stringToNewUTF8
        # WORKERFS reads a File or Blob (an OPFS recording) in place, without a copy.
        -lworkerfs.js)
    # web/ui (Vite) serves this directory as its public assets: the engine module and samples.
    add_custom_target(tickforge_web_assets ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory "${web_output}/examples"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PROJECT_SOURCE_DIR}/examples/threshold-market.csv"
            "${PROJECT_SOURCE_DIR}/examples/threshold.toml"
            "${PROJECT_SOURCE_DIR}/examples/mean-reversion.toml"
            "${PROJECT_SOURCE_DIR}/examples/mean-reversion-maker.toml"
            "${PROJECT_SOURCE_DIR}/examples/multi-strategy.toml"
            "${PROJECT_SOURCE_DIR}/examples/altcoin-maker.toml"
            "${PROJECT_SOURCE_DIR}/examples/lead-lag.toml"
            "${PROJECT_SOURCE_DIR}/examples/triangular-arb.toml"
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/catalog.json"
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/threshold-compare.toml"
            "${CMAKE_CURRENT_SOURCE_DIR}/examples/assumptions-sensitivity.toml"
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
    add_test(NAME web_live_transcript COMMAND ${CMAKE_COMMAND}
        -DWEB=$<TARGET_FILE:tickforge_web>
        -DEXAMPLES=${PROJECT_SOURCE_DIR}/examples
        -DTRANSCRIPT=${PROJECT_SOURCE_DIR}/tests/web/live-transcript.txt
        -DRELOAD=${PROJECT_SOURCE_DIR}/tests/web/live-reload-transcript.txt
        -DCONTROL=${PROJECT_SOURCE_DIR}/tests/web/live-control-transcript.txt
        -DCANCEL=${PROJECT_SOURCE_DIR}/tests/web/live-cancel-transcript.txt
        -DCLOSE=${PROJECT_SOURCE_DIR}/tests/web/live-close-transcript.txt
        -DSTEERED=${PROJECT_SOURCE_DIR}/tests/web/live-variants-transcript.txt
        -DVARIANTS=${CMAKE_CURRENT_SOURCE_DIR}/examples/threshold-compare.toml
        -DSENSITIVITY=${CMAKE_CURRENT_SOURCE_DIR}/examples/assumptions-sensitivity.toml
        -DCLI=$<TARGET_FILE:tickforge>
        -P ${PROJECT_SOURCE_DIR}/tests/web/live_transcript.cmake)
endif()
