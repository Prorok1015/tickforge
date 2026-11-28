execute_process(
    COMMAND "${PROGRAM}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
)
if(NOT "${result}" STREQUAL "0")
    message(FATAL_ERROR "CLI failed (${result}): ${error}")
endif()
if(NOT output MATCHES "tickforge [|] Market research engine" OR
   NOT output MATCHES "SIMULATION ONLY" OR NOT output MATCHES "replay SESSION")
    message(FATAL_ERROR "Unexpected CLI output: ${output}")
endif()
if(NOT "${error}" STREQUAL "")
    message(FATAL_ERROR "Unexpected CLI stderr: ${error}")
endif()
if(NOT output MATCHES "live --config FILE.toml" OR NOT output MATCHES "compare --config FILE.toml --assumptions FILE.toml"
        OR NOT output MATCHES "--version")
    message(FATAL_ERROR "Usage must list live, compare, and --version: ${output}")
endif()

foreach(vflag IN ITEMS "--version" "-V" "-v" "version")
    execute_process(COMMAND "${PROGRAM}" "${vflag}" RESULT_VARIABLE vres OUTPUT_VARIABLE vout ERROR_VARIABLE verr)
    if(NOT "${vres}" STREQUAL "0" OR NOT "${verr}" STREQUAL ""
            OR NOT vout MATCHES "^tickforge [0-9]+\\.[0-9]+\\.[0-9]+[^ \r\n]* \\((live|offline), wasm\\)\r?\n$")
        message(FATAL_ERROR "tickforge ${vflag} failed (${vres}): out='${vout}' err='${verr}'")
    endif()
endforeach()
# live argument errors are found before any network access.
foreach(case IN ITEMS "2|live" "2|live;--duration;5" "2|live;--config;a.toml;--plain;--plain"
        "2|live;--config;a.toml;--state;s1;--state;s2"
        "2|live;--config;a.toml;--symbol;BTCUSDT;--symbol;XRPUSDT"
        "2|live;--config;a.toml;--symbol"
        "1|live;--config;a.toml;--duration;0" "1|live;--config;a.toml;--duration;86401")
    string(FIND "${case}" "|" bar)
    string(SUBSTRING "${case}" 0 ${bar} expected)
    math(EXPR start "${bar} + 1")
    string(SUBSTRING "${case}" ${start} -1 arguments)
    execute_process(COMMAND "${PROGRAM}" ${arguments} RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
    if(NOT "${result}" STREQUAL "${expected}")
        message(FATAL_ERROR "live ${arguments} must exit ${expected}, got ${result}: ${error}")
    endif()
endforeach()
