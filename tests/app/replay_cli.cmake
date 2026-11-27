set(previous "")
foreach(iteration RANGE 1 2)
    execute_process(COMMAND "${PROGRAM}" replay "${FIXTURE}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL "" OR
       NOT output MATCHES "price=65000.00 USDT" OR
       NOT output MATCHES "quantity=0.00100000 BTC" OR
       NOT output MATCHES "3 events: 3 trades, 0 snapshots, 0 depth updates")
        message(FATAL_ERROR "Replay trace mismatch: result=${result}, stderr=${error}, stdout=${output}")
    endif()
    if(iteration EQUAL 2 AND NOT "${output}" STREQUAL "${previous}")
        message(FATAL_ERROR "Replay console output is not deterministic")
    endif()
    set(previous "${output}")
endforeach()
# v4 trades show their ID and aggressor; a jump in IDs is reported as a trade gap.
set(trades "${CMAKE_CURRENT_BINARY_DIR}/replay-trades.csv")
file(WRITE "${trades}" "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\ntrade,1,0,0,0,6500000,100000,5,buy\ntrade,2,0,0,1,6500001,100000,6,sell\ntrade,3,0,0,2,6500002,100000,9,buy\nend,3\n")
execute_process(COMMAND "${PROGRAM}" replay "${trades}" RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
foreach(expected IN ITEMS "TRADE  | id=5 | BUY aggressor | price=65000.00 USDT" "id=6 | SELL aggressor"
        "STATUS | TRADE GAP | ids 7..8 missing" "Trade feed      | 1 ID gaps or reorders")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "v4 trade replay missing: ${expected}\n${output}\n${error}")
    endif()
endforeach()
file(REMOVE "${trades}")

# v5 non-BTC replay: XRPUSDT with 4 price decimals and 2 quantity decimals.
set(xrp_session "${CMAKE_CURRENT_BINARY_DIR}/replay-xrp.csv")
file(WRITE "${xrp_session}"
    "tickforge,5,instruments=1\n"
    "instrument,0,BINANCE_SPOT,XRPUSDT,base=XRP,quote=USDT,price_decimals=4,quantity_decimals=2,quote_decimals=8,"
    "price_tick=1,quantity_step=1,min_qty=100,max_qty=0,market_step=0,max_market_qty=0,min_notional=500000000,market_min_notional=1\n"
    "snapshot,0,1,0,0,0,10,1,1,5432,1000,5435,2000\n"
    "trade,0,2,0,0,1,5435,250,1,buy\n"
    "end,2\n")
execute_process(COMMAND "${PROGRAM}" replay "${xrp_session}" RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
foreach(expected IN ITEMS "Market    | Binance Spot / XRPUSDT" "Units     | price: USDT | quantity: XRP"
        "BID    | 0.5432 USDT x 10.00 XRP" "SPREAD | 0.0003 USDT"
        "TRADE  | id=1 | BUY aggressor | price=0.5435 USDT | quantity=2.50 XRP")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "v5 XRPUSDT replay missing '${expected}':\n${output}\n${error}")
    endif()
endforeach()
file(REMOVE "${xrp_session}")
execute_process(COMMAND "${PROGRAM}" invalid RESULT_VARIABLE result)
if(NOT "${result}" STREQUAL "2")
    message(FATAL_ERROR "Invalid CLI arguments must return 2")
endif()
execute_process(COMMAND "${PROGRAM}" replay "${FIXTURE}.missing" RESULT_VARIABLE result)
if(NOT "${result}" STREQUAL "1")
    message(FATAL_ERROR "Unreadable session must return 1")
endif()
foreach(duration IN ITEMS 0 -1 3601 1.5 invalid)
    execute_process(COMMAND "${PROGRAM}" capture "${FIXTURE}.unused" "${duration}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "capture duration must be an integer")
        message(FATAL_ERROR "Invalid capture duration was not rejected: ${duration}")
    endif()
endforeach()
foreach(bad_capture IN ITEMS "capture;--symbol;XRPUSDT" "capture;${FIXTURE}.unused;--symbol"
        "capture;${FIXTURE}.unused;--symbol;XRPUSDT;--symbol;SOLUSDT"
        "capture;${FIXTURE}.unused;10;20")
    execute_process(COMMAND "${PROGRAM}" ${bad_capture} RESULT_VARIABLE result OUTPUT_QUIET ERROR_QUIET)
    if(NOT "${result}" STREQUAL "2")
        message(FATAL_ERROR "Malformed capture '${bad_capture}' must return 2, got ${result}")
    endif()
endforeach()
execute_process(COMMAND "${PROGRAM}" capture "${FIXTURE}.unused" --symbol XRPUSDT 0
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "capture duration must be an integer")
    message(FATAL_ERROR "capture --symbol before duration failed: ${result} ${error}")
endif()
