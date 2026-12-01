cmake_minimum_required(VERSION 3.20)
# The browser live API driven natively by a synthetic transcript (web/engine/live.hpp):
# the same FeedCore and engine session a browser Worker drives over WebSocket.

function(run_live transcript symbols)
    execute_process(COMMAND "${WEB}" live "${transcript}" "${EXAMPLES}/threshold.toml" "${symbols}"
                    OUTPUT_VARIABLE payload COMMAND_ERROR_IS_FATAL ANY)
    set(report "${payload}" PARENT_SCOPE)
endfunction()

function(check expected)
    string(JSON value GET "${report}" ${ARGN})
    if(NOT value STREQUAL expected)
        message(FATAL_ERROR "${ARGN}: expected '${expected}', got '${value}'")
    endif()
endfunction()

run_live("${TRANSCRIPT}" BTCUSDT)
check(live kind)
check(tickforge-report format)
check(13 events)
check(buy fills 0 side)
check(100.00 fills 0 price)
check(20000000 fills 0 executed_ns)
check(sell fills 1 side)
check(102.50 fills 1 price)
check("+0.00459500" pnl)
check(1700000000000000000 series start_unix_ns)
# Gap 0 is the bootstrap. The disconnect leaves the book untrusted from second 2 until the new snapshot at 3.
check(2 series prices 0 gaps 1 from)
check(3 series prices 0 gaps 1 to)

# A feed failure is an error, not a report.
set(broken "${CMAKE_CURRENT_BINARY_DIR}/live-broken.txt")
file(STRINGS "${TRANSCRIPT}" lines)
list(GET lines 2 metadata)
file(WRITE "${broken}" "${metadata}\nconnecting 1 1\nmessage 2 2 not json\n")
run_live("${broken}" BTCUSDT)
string(JSON error GET "${report}" error)
string(JSON missing ERROR_VARIABLE absent GET "${report}" kind)
if(NOT absent)
    message(FATAL_ERROR "A failed live run must not produce a report")
endif()

# The config is checked against the venue's instruments once they arrive.
run_live("${TRANSCRIPT}" ETHUSDT)
string(JSON error GET "${report}" error)

# What the page is sent while the run goes on: the shared LiveView panels and only the
# new chart rows (the last row the page has is repeated; the second may have gone on).
execute_process(COMMAND "${WEB}" live-states "${TRANSCRIPT}" "${EXAMPLES}/threshold.toml" BTCUSDT
                OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
check(accent 0 view bot lines 0 tone)
check("Holding 0.00200 BTC; waiting for a sell price of at least 102.00" 0 view bot lines 0 text)
check("Bought 0.00200 BTC at 100.00  we took the ask" 0 view activity 4 text)
check(good 0 view activity 4 tone)
string(JSON fills_sent LENGTH "${report}" 0 new_fills)
if(NOT fills_sent EQUAL 1)
    message(FATAL_ERROR "The first state must carry the buy fill")
endif()
check("-0.0022" 0 view result total text)
check(-1 0 view result total sign)
check(1 1 view result round_trips)
check("+0.0045" 1 view result closed text)
check(0 1 series equity t 0)
check(1 1 series equity t 1)
check(warn 2 view bot banner tone)
check(1 2 series equity t 0)
string(JSON rows LENGTH "${report}" 2 series equity t)
if(NOT rows EQUAL 1)
    message(FATAL_ERROR "A later state must send only the rows from the last one the page has")
endif()
string(JSON orders LENGTH "${report}" 2 new_orders)
if(NOT orders EQUAL 0)
    message(FATAL_ERROR "Order reports are sent once")
endif()
check(OFF 2 view markets 0 live)

# A recorded live run replays to the same report: the browser records with the native
# SessionRecorder, before each event takes effect, so the recording is what the engine saw.
set(recorded "${CMAKE_CURRENT_BINARY_DIR}/live-recorded.csv")
file(REMOVE "${recorded}")
execute_process(COMMAND "${WEB}" live "${TRANSCRIPT}" "${EXAMPLES}/threshold.toml" BTCUSDT "${recorded}"
                OUTPUT_VARIABLE live_report COMMAND_ERROR_IS_FATAL ANY)
file(STRINGS "${recorded}" recorded_lines)
list(GET recorded_lines 0 header)
list(GET recorded_lines -1 footer)
if(NOT header STREQUAL "tickforge,5,instruments=1" OR NOT footer STREQUAL "end,13")
    message(FATAL_ERROR "The browser recording must be a complete v5 session: '${header}' ... '${footer}'")
endif()
execute_process(COMMAND "${WEB}" "${recorded}" "${EXAMPLES}/threshold.toml"
                OUTPUT_VARIABLE replay_report COMMAND_ERROR_IS_FATAL ANY)
string(JSON live_body REMOVE "${live_report}" kind)
string(JSON replay_body REMOVE "${replay_report}" kind)
string(JSON same EQUAL "${live_body}" "${replay_body}")
if(NOT same)
    message(FATAL_ERROR "Replaying the recording must reproduce the live run")
endif()

# The recordings library's summary: complete, and the same recording without its footer.
execute_process(COMMAND "${WEB}" summary "${recorded}" OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
check(ON complete)
check(13 events)
check(1 interruptions)
check(5000000000 duration_ns)
# The gap: the book was trusted, the link dropped at 2 s, the new snapshot came at 3.2 s.
check(disconnect gaps 0 reason)
check(2000000000 gaps 0 from_ns)
check(3200000000 gaps 0 to_ns)
check(BTCUSDT symbols 0)
list(POP_BACK recorded_lines)
list(JOIN recorded_lines "\n" cut)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/live-cut.csv" "${cut}\n")
execute_process(COMMAND "${WEB}" summary "${CMAKE_CURRENT_BINARY_DIR}/live-cut.csv" OUTPUT_VARIABLE report
                COMMAND_ERROR_IS_FATAL ANY)
check(OFF complete)
check(13 events)
string(JSON problem GET "${report}" problem)

# A live run whose page reloads mid-row continues from its recording: one session, the
# reload a gap ("page_reload"), and the recording replays to the continued run's report.
set(reloaded "${CMAKE_CURRENT_BINARY_DIR}/live-reloaded.csv")
file(REMOVE "${reloaded}")
execute_process(COMMAND "${WEB}" live "${RELOAD}" "${EXAMPLES}/threshold.toml" BTCUSDT "${reloaded}"
                OUTPUT_VARIABLE continued_report COMMAND_ERROR_IS_FATAL ANY)
set(report "${continued_report}")
check(live kind)
check(13 events)
check("+0.00459500" pnl)
file(STRINGS "${reloaded}" reloaded_lines)
list(FILTER reloaded_lines INCLUDE REGEX "^tickforge,5|page_reload|^end,")
list(LENGTH reloaded_lines marks)
if(NOT marks EQUAL 3)
    message(FATAL_ERROR "A continued recording has one header, one page_reload reset, and one footer: ${reloaded_lines}")
endif()
execute_process(COMMAND "${WEB}" "${reloaded}" "${EXAMPLES}/threshold.toml"
                OUTPUT_VARIABLE replay_report COMMAND_ERROR_IS_FATAL ANY)
string(JSON live_body REMOVE "${continued_report}" kind)
string(JSON replay_body REMOVE "${replay_report}" kind)
string(JSON same EQUAL "${live_body}" "${replay_body}")
if(NOT same)
    message(FATAL_ERROR "Replaying a continued recording must reproduce the continued run")
endif()
execute_process(COMMAND "${WEB}" summary "${reloaded}" OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
check(page_reload gaps 0 reason)
check(2500000000 gaps 0 from_ns)
check(3200000000 gaps 0 to_ns)
