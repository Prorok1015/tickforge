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
if(NOT header STREQUAL "tickforge,6,instruments=1" OR NOT footer STREQUAL "end,13")
    message(FATAL_ERROR "The browser recording must be a complete v6 session: '${header}' ... '${footer}'")
endif()
execute_process(COMMAND "${WEB}" "${recorded}" "${EXAMPLES}/threshold.toml"
                OUTPUT_VARIABLE replay_report COMMAND_ERROR_IS_FATAL ANY)
string(JSON live_body REMOVE "${live_report}" kind)
string(JSON live_body REMOVE "${live_body}" config) # the run's settings, not its result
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
list(FILTER reloaded_lines INCLUDE REGEX "^tickforge,6|page_reload|^end,")
list(LENGTH reloaded_lines marks)
if(NOT marks EQUAL 3)
    message(FATAL_ERROR "A continued recording has one header, one page_reload reset, and one footer: ${reloaded_lines}")
endif()
execute_process(COMMAND "${WEB}" "${reloaded}" "${EXAMPLES}/threshold.toml"
                OUTPUT_VARIABLE replay_report COMMAND_ERROR_IS_FATAL ANY)
string(JSON live_body REMOVE "${continued_report}" kind)
string(JSON live_body REMOVE "${live_body}" config) # the run's settings, not its result
string(JSON replay_body REMOVE "${replay_report}" kind)
string(JSON same EQUAL "${live_body}" "${replay_body}")
if(NOT same)
    message(FATAL_ERROR "Replaying a continued recording must reproduce the continued run")
endif()
execute_process(COMMAND "${WEB}" summary "${reloaded}" OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
check(page_reload gaps 0 reason)
check(2500000000 gaps 0 from_ns)
check(3200000000 gaps 0 to_ns)

# Manual control: the engine decides, the recording keeps the accepted commands after the
# event they were given after, and a replay (web or CLI) applies them at the same point.
set(controlled "${CMAKE_CURRENT_BINARY_DIR}/live-controlled.csv")
file(REMOVE "${controlled}")
execute_process(COMMAND "${WEB}" live "${CONTROL}" "${EXAMPLES}/threshold.toml" BTCUSDT "${controlled}"
                OUTPUT_VARIABLE controlled_report COMMAND_ERROR_IS_FATAL ANY)
set(report "${controlled_report}")
check(buy fills 0 side)
check(sell fills 1 side)
check(99.50 fills 1 price)
check(manual_close orders 1 signal)
check("-0.00139900" pnl)
file(STRINGS "${controlled}" control_rows REGEX "^control,")
if(NOT control_rows STREQUAL "control,5,1700000000300000000,300000000,pause;control,5,1700000000500000000,500000000,close,0;control,5,1700000000600000000,600000000,resume;control,5,1700000000700000000,700000000,kill")
    message(FATAL_ERROR "Only accepted commands are recorded, after the event they followed: ${control_rows}")
endif()
execute_process(COMMAND "${WEB}" "${controlled}" "${EXAMPLES}/threshold.toml"
                OUTPUT_VARIABLE replay_report COMMAND_ERROR_IS_FATAL ANY)
string(JSON live_body REMOVE "${controlled_report}" kind)
string(JSON live_body REMOVE "${live_body}" config) # the run's settings, not its result
string(JSON replay_body REMOVE "${replay_report}" kind)
string(JSON same EQUAL "${live_body}" "${replay_body}")
if(NOT same)
    message(FATAL_ERROR "Replaying a recording with manual commands must reproduce the run")
endif()
# The pause, the kill switch, and the stop surviving a reload, as the page is told.
execute_process(COMMAND "${WEB}" live-states "${CONTROL}" "${EXAMPLES}/threshold.toml" BTCUSDT
                "${CMAKE_CURRENT_BINARY_DIR}/live-controlled-states.csv"
                OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
check("Paused by you: no new buys; selling and closing still work" 0 view bot banner text)
string(JSON resume_refused ERROR_VARIABLE resume_open GET "${report}" 0 controls_refused resume)
if(NOT resume_open)
    message(FATAL_ERROR "A manual pause must be one the engine would resume")
endif()
check("Stopped by you (kill switch): no more orders this session" 1 view bot banner text)
check("trading is already stopped" 1 controls_refused kill)
check("Stopped by you (kill switch): no more orders this session" 2 view bot banner text)

# The native CLI applies a recording's manual commands too: same engine, same report.
set(cli_json "${CMAKE_CURRENT_BINARY_DIR}/live-controlled-cli.json")
file(REMOVE "${cli_json}")
execute_process(COMMAND "${CLI}" strategy "${controlled}" --config "${EXAMPLES}/threshold.toml" --summary-only
                --report-json "${cli_json}" RESULT_VARIABLE status ERROR_VARIABLE cli_error)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "The CLI must replay a recording with manual commands: ${cli_error}")
endif()
file(READ "${cli_json}" cli_report)
string(JSON cli_body REMOVE "${cli_report}" inputs)
string(JSON same EQUAL "${cli_body}" "${replay_report}")
if(NOT same)
    message(FATAL_ERROR "CLI and web replays of a controlled recording differ")
endif()

# Cancelling a resting order by hand: threshold_maker's post-only bid #1 rests until the
# person cancels it; the cancel is recorded and replays the same.
file(READ "${EXAMPLES}/threshold.toml" maker)
string(REPLACE "type = \"threshold\"" "type = \"threshold_maker\"" maker "${maker}")
set(maker_config "${CMAKE_CURRENT_BINARY_DIR}/live-maker.toml")
file(WRITE "${maker_config}" "${maker}")
set(cancelled "${CMAKE_CURRENT_BINARY_DIR}/live-cancelled.csv")
file(REMOVE "${cancelled}")
execute_process(COMMAND "${WEB}" live-states "${CANCEL}" "${maker_config}" BTCUSDT "${cancelled}"
                OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
check(1 0 open_orders 0 id)
string(JSON left LENGTH "${report}" 1 open_orders)
if(NOT left EQUAL 0)
    message(FATAL_ERROR "The cancelled order must no longer be open")
endif()
file(STRINGS "${cancelled}" cancel_rows REGEX "^control,")
if(NOT cancel_rows STREQUAL "control,3,1700000000100000000,100000000,cancel,1")
    message(FATAL_ERROR "The cancel must be recorded after event 3: ${cancel_rows}")
endif()
file(REMOVE "${cancelled}")
execute_process(COMMAND "${WEB}" live "${CANCEL}" "${maker_config}" BTCUSDT "${cancelled}"
                OUTPUT_VARIABLE live_report COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${WEB}" "${cancelled}" "${maker_config}" OUTPUT_VARIABLE replay_report COMMAND_ERROR_IS_FATAL ANY)
string(JSON live_body REMOVE "${live_report}" kind)
string(JSON live_body REMOVE "${live_body}" config) # the run's settings, not its result
string(JSON replay_body REMOVE "${replay_report}" kind)
string(JSON same EQUAL "${live_body}" "${replay_body}")
if(NOT same)
    message(FATAL_ERROR "Replaying a recorded cancel must reproduce the run")
endif()
set(report "${live_report}")
check(open orders 0 status)
check(cancelled orders 1 status)

# Variants side by side: the scenarios of a comparison file on one stream. Without manual
# commands the live comparison is Research's comparison of its recording, row for row.
set(compared "${CMAKE_CURRENT_BINARY_DIR}/live-compared.csv")
file(REMOVE "${compared}")
execute_process(COMMAND "${WEB}" live "${TRANSCRIPT}" "${EXAMPLES}/threshold.toml" BTCUSDT "${compared}" "${VARIANTS}"
                OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
check(compare kind)
check(ON live)
check("standard fees" rows 0 name)
check("+0.00459500" rows 0 pnl)
check("+0.00040500" rows 1 delta)
string(JSON live_rows GET "${report}" rows)
execute_process(COMMAND "${WEB}" compare "${compared}" "${EXAMPLES}/threshold.toml" "${VARIANTS}"
                OUTPUT_VARIABLE research_report COMMAND_ERROR_IS_FATAL ANY)
string(JSON research_rows GET "${research_report}" rows)
string(JSON same EQUAL "${live_rows}" "${research_rows}")
if(NOT same)
    message(FATAL_ERROR "A live comparison without manual commands must equal Research's comparison of its recording")
endif()

# With manual commands: each goes to every variant, a cancel of one order is refused, the
# stop survives a reload, and the page can switch the variant it shows. Each variant's
# row is what the CLI gives for that variant's settings on the recording.
set(steered "${CMAKE_CURRENT_BINARY_DIR}/live-steered.csv")
file(REMOVE "${steered}")
execute_process(COMMAND "${WEB}" live "${STEERED}" "${EXAMPLES}/threshold.toml" BTCUSDT "${steered}" "${VARIANTS}"
                OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
check("-0.00100000" rows 1 pnl)
file(STRINGS "${steered}" steered_controls REGEX "^control,")
list(LENGTH steered_controls count)
if(NOT count EQUAL 4)
    message(FATAL_ERROR "Four accepted commands, recorded once each: ${steered_controls}")
endif()
set(zero_json "${CMAKE_CURRENT_BINARY_DIR}/live-steered-zero.json")
file(REMOVE "${zero_json}")
execute_process(COMMAND "${CLI}" strategy "${steered}" --config "${EXAMPLES}/threshold.toml" --set "execution.fee=0%"
                --summary-only --report-json "${zero_json}" COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
file(READ "${zero_json}" report)
check("-0.00100000" pnl)
file(REMOVE "${steered}")
execute_process(COMMAND "${WEB}" live-states "${STEERED}" "${EXAMPLES}/threshold.toml" BTCUSDT "${steered}" "${VARIANTS}"
                OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
check("Paused by you: no new buys; selling and closing still work" 0 variants 2 state text)
check(0 1 shown)
check(1 2 shown)
check("Stopped by you (kill switch): no more orders this session" 3 variants 1 state text)

# Sensitivity: a live run's recording replayed with its own settings ("as run") and other
# execution assumptions. "as run" is the live run when nobody steered it; when someone
# did, the comparison says how many commands it did not replay.
execute_process(COMMAND "${WEB}" compare "${recorded}" "${EXAMPLES}/threshold.toml" "${SENSITIVITY}"
                OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
check("as run" rows 0 name)
check("+0.00459500" rows 0 pnl)
check("-0.00040500" rows 4 delta)
string(JSON absent ERROR_VARIABLE no_skipped GET "${report}" skipped_controls)
if(NOT no_skipped)
    message(FATAL_ERROR "A run nobody steered has no skipped commands")
endif()
execute_process(COMMAND "${WEB}" compare "${controlled}" "${EXAMPLES}/threshold.toml" "${SENSITIVITY}"
                OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
check(4 skipped_controls)

# Closing a position that our resting sell holds: the sell is withdrawn first, then the
# position is sold at market. Without latencies at once; with them, once the cancel is
# confirmed on a later event. Either way the replay is the run, and the strategy's next
# order does not reuse the manual order's ID.
file(READ "${EXAMPLES}/threshold.toml" slow_maker)
string(REPLACE "type = \"threshold\"" "type = \"threshold_maker\"" slow_maker "${slow_maker}")
string(REGEX REPLACE "(stale_after = [^\n]*)" "\\1\norder_latency = \"50ms\"\nreport_latency = \"50ms\"" slow_maker "${slow_maker}")
set(slow_config "${CMAKE_CURRENT_BINARY_DIR}/live-maker-slow.toml")
file(WRITE "${slow_config}" "${slow_maker}")
foreach(case IN ITEMS fast slow)
    set(config_file "${maker_config}")
    if(case STREQUAL "slow")
        set(config_file "${slow_config}")
    endif()
    set(closed "${CMAKE_CURRENT_BINARY_DIR}/live-closed-${case}.csv")
    file(REMOVE "${closed}")
    execute_process(COMMAND "${WEB}" live-states "${CLOSE}" "${config_file}" BTCUSDT "${closed}"
                    OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
    check(sell 0 open_orders 0 side)
    if(case STREQUAL "fast")
        string(JSON open LENGTH "${report}" 1 open_orders)
        string(JSON sold GET "${report}" 1 view activity)
    else()
        check(sell 1 open_orders 0 side) # still waiting for the cancel to be confirmed
        string(JSON sold GET "${report}" 3 view activity)
    endif()
    if(NOT sold MATCHES "Sold 0.00200 BTC at 99.00")
        message(FATAL_ERROR "${case}: the closed position must be sold at market: ${sold}")
    endif()
    file(REMOVE "${closed}")
    execute_process(COMMAND "${WEB}" live "${CLOSE}" "${config_file}" BTCUSDT "${closed}"
                    OUTPUT_VARIABLE live_report COMMAND_ERROR_IS_FATAL ANY)
    if(live_report MATCHES "duplicate order ID")
        message(FATAL_ERROR "${case}: the strategy reused the manual order's ID")
    endif()
    set(report "${live_report}")
    check(cancelled orders 3 status)
    check(manual_close orders 4 signal)
    execute_process(COMMAND "${WEB}" "${closed}" "${config_file}" OUTPUT_VARIABLE replay_report COMMAND_ERROR_IS_FATAL ANY)
    string(JSON live_body REMOVE "${live_report}" kind)
    string(JSON live_body REMOVE "${live_body}" config)
    string(JSON replay_body REMOVE "${replay_report}" kind)
    string(JSON same EQUAL "${live_body}" "${replay_body}")
    if(NOT same)
        message(FATAL_ERROR "${case}: replaying a close must reproduce the run")
    endif()
endforeach()
