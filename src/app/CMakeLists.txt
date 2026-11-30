add_executable(tickforge main.cpp cli.hpp cli.cpp commands.hpp replay_command.cpp capture_command.cpp
    paper_command.cpp paper_reporter.hpp paper_reporter.cpp
    paper_export.hpp paper_export.cpp paper_diagnostics.hpp paper_diagnostics.cpp
    paper_journal.hpp paper_journal.cpp session_state.hpp session_state.cpp
    paper_tui.hpp paper_tui.cpp
    live_command.cpp live_dashboard.hpp live_dashboard.cpp
    optimize_command.cpp compare_command.cpp)
target_link_libraries(tickforge PRIVATE tickforge_core tickforge_console tickforge_execution tickforge_accounting tickforge_strategy
    tickforge_engine tickforge_research tickforge_scenario tickforge_report tickforge_live_view
    tomlplusplus)
if(TICKFORGE_ENABLE_LIVE)
    target_compile_definitions(tickforge PRIVATE TICKFORGE_ENABLE_LIVE=1)
    target_link_libraries(tickforge PRIVATE tickforge_binance tickforge_binance_protocol)
endif()
# Keep existing ./build/tickforge commands and VS launch targets working.
set_target_properties(tickforge PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
tickforge_enable_warnings(tickforge)
if(MSVC)
    target_compile_options(tickforge PRIVATE /utf-8)
endif()
file(GLOB TICKFORGE_RUNTIME_ASSETS CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/runtimes/*.wasm"
    "${PROJECT_SOURCE_DIR}/runtimes/*.toml"
)
if(TICKFORGE_RUNTIME_ASSETS)
    add_custom_command(TARGET tickforge POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:tickforge>/runtimes"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${TICKFORGE_RUNTIME_ASSETS}
            "$<TARGET_FILE_DIR:tickforge>/runtimes"
        COMMENT "Copying guest WASM runtimes next to tickforge executable"
    )
endif()

include("${PROJECT_SOURCE_DIR}/cmake/CollectLicenses.cmake")

option(TICKFORGE_FLAT_INSTALL "Install portable release bundle layout at prefix root" OFF)
if(TICKFORGE_FLAT_INSTALL)
    install(TARGETS tickforge RUNTIME DESTINATION .)
    if(TICKFORGE_RUNTIME_ASSETS)
        install(FILES ${TICKFORGE_RUNTIME_ASSETS} DESTINATION runtimes)
    endif()
    install(DIRECTORY "${PROJECT_SOURCE_DIR}/examples" DESTINATION .)
    install(DIRECTORY "${PROJECT_SOURCE_DIR}/sdk" DESTINATION .
        PATTERN "target" EXCLUDE
        PATTERN "Cargo.lock" EXCLUDE)
    install(FILES
        "${PROJECT_SOURCE_DIR}/README.md"
        "${PROJECT_SOURCE_DIR}/go.work"
        "${PROJECT_SOURCE_DIR}/pyrightconfig.json"
        "${PROJECT_SOURCE_DIR}/.luarc.json"
        DESTINATION .)
    install(FILES "${PROJECT_SOURCE_DIR}/.vscode/settings.json" DESTINATION .vscode)
    install(FILES
        "${PROJECT_SOURCE_DIR}/docs/user-guide.md"
        "${PROJECT_SOURCE_DIR}/docs/strategies.md"
        DESTINATION docs)
    tickforge_install_licenses(tickforge .)
else()
    include(GNUInstallDirs)
    install(TARGETS tickforge RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    if(TICKFORGE_RUNTIME_ASSETS)
        install(FILES ${TICKFORGE_RUNTIME_ASSETS}
            DESTINATION "${CMAKE_INSTALL_DATADIR}/tickforge/runtimes")
    endif()
    tickforge_install_licenses(tickforge "${CMAKE_INSTALL_DATADIR}/tickforge")
endif()
