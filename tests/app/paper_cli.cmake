set(previous "")
foreach(iteration RANGE 1 2)
    execute_process(COMMAND "${PROGRAM}" paper "${SESSION}" --config "${SCENARIO}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL "")
        message(FATAL_ERROR "Paper scenario failed: ${result}, ${error}")
    endif()
    foreach(expected IN ITEMS "Paper complete | 8 requests | 1 rejected | 8 fills | fees=0.78001350 USDT"
            "total=609.20148650 | reserved=0.00000000 | available=609.20148650"
            "total=0.00600000 | reserved=0.00000000 | available=0.00600000"
            "quantity=0.00153000 BTC" "quantity=0.00047000 BTC"
            "PARTIAL (remainder cancelled)" "book unavailable or stale" "price=64998.00 USDT"
            "cost basis=390.40093949 USDT | average cost=65066.83 USDT | realized=-0.39757401 USDT"
            "MARK    | bid 65000.00 USDT at event #8"
            "equity=999.20148650 USDT"
            "realized=-0.39757401 USDT | unrealized=-0.40093949 USDT | total=-0.79851350 USDT"
            "Overrides | none")
        string(FIND "${output}" "${expected}" position)
        if(position EQUAL -1)
            message(FATAL_ERROR "Paper output missing: ${expected}\n${output}")
        endif()
    endforeach()
    if(iteration EQUAL 2 AND NOT "${previous}" STREQUAL "${output}")
        message(FATAL_ERROR "Paper results must be deterministic")
    endif()
    set(previous "${output}")
endforeach()

# Command-line shape: a missing config, an unknown flag, or a flag without a value is a
# usage error (exit 2), distinct from a failed experiment (exit 1).
foreach(arguments IN ITEMS "paper;${SESSION}" "paper;${SESSION};--config" "paper;${SESSION};--config;${SCENARIO};--bogus;1"
        "paper;--config;${SCENARIO}" "paper;${SESSION};--config;${SCENARIO};--config;${SCENARIO}")
    execute_process(COMMAND "${PROGRAM}" ${arguments} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT "${result}" STREQUAL "2" OR NOT error MATCHES "Usage")
        message(FATAL_ERROR "Malformed command line must print usage: ${arguments}")
    endif()
endforeach()

set(base "version = 1\n[account]\nusdt = \"1000\"\n[execution]\nfee = \"0.1%\"\nquantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n")
set(buy "[[orders]]\nafter_event = 1\nid = 1\nside = \"buy\"\nquantity = \"0.00001\"\nmax_spend = \"1\"\n")
set(scratch "${CMAKE_CURRENT_BINARY_DIR}/paper-invalid-config.toml")
# Each invalid config fails with a message naming the offending key.
foreach(case IN ITEMS
        "orders[0].after_event|[[orders]]\nafter_event = 0\nid = 1\nside = \"buy\"\nquantity = \"0.00001\"\nmax_spend = \"1\"\n"
        "orders[1].after_event|${buy}[[orders]]\nafter_event = 0\nid = 2\nside = \"sell\"\nquantity = \"0.00001\"\n"
        "orders[1].id|${buy}${buy}"
        "orders[0].side|[[orders]]\nafter_event = 1\nid = 1\nside = \"hold\"\nquantity = \"0.00001\"\n"
        "orders[0].quantity: write decimal values as strings|[[orders]]\nafter_event = 1\nid = 1\nside = \"sell\"\nquantity = 0.5\n"
        "orders[0].quantity: '0.000000001' has more than 8|[[orders]]\nafter_event = 1\nid = 1\nside = \"sell\"\nquantity = \"0.000000001\"\n"
        "orders[0].quantity: '92233720368.54775808' is too large|[[orders]]\nafter_event = 1\nid = 1\nside = \"sell\"\nquantity = \"92233720368.54775808\"\n"
        "orders[0].prise: unknown key|[[orders]]\nafter_event = 1\nid = 1\nside = \"sell\"\nquantity = \"0.00001\"\nprise = \"1\"\n"
        "orders[0].max_spend: applies to market buys only|[[orders]]\nafter_event = 1\nid = 1\nside = \"sell\"\nquantity = \"0.00001\"\nmax_spend = \"1\"\n"
        "orders[0].max_spend: is required|[[orders]]\nafter_event = 1\nid = 1\nside = \"buy\"\nquantity = \"0.00001\"\n"
        "use either|[strategy]\ntype = \"threshold\"\n${buy}"
        "line 10|usdt = \n")
    string(FIND "${case}" "|" bar)
    string(SUBSTRING "${case}" 0 ${bar} expected)
    math(EXPR start "${bar} + 1")
    string(SUBSTRING "${case}" ${start} -1 rows)
    file(WRITE "${scratch}" "${base}${rows}")
    execute_process(COMMAND "${PROGRAM}" paper "${SESSION}" --config "${scratch}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    string(FIND "${error}" "${expected}" position)
    if(NOT "${result}" STREQUAL "1" OR position EQUAL -1 OR output MATCHES "Paper complete")
        message(FATAL_ERROR "Invalid config must fail naming '${expected}':\n${rows}\n${error}")
    endif()
endforeach()
file(WRITE "${scratch}" "${base}[[orders]]\nafter_event = 999\nid = 1\nside = \"sell\"\nquantity = \"0.00001\"\n")
execute_process(COMMAND "${PROGRAM}" paper "${SESSION}" --config "${scratch}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR output MATCHES "Paper complete")
    message(FATAL_ERROR "An order after the last event must fail the experiment")
endif()

# Overrides are validated like file values; only scalars inside tables can be replaced.
file(WRITE "${scratch}" "${base}")
foreach(case IN ITEMS "account.btc_cost: is required with initial BTC|account.btc=0.001"
        "account.btc_cost: requires initial BTC|account.btc_cost=1"
        "execution.fee: '0.1' must end with %|execution.fee=0.1"
        "execution.stale_after: '5' needs a unit|execution.stale_after=5"
        "execution: fee must be at most 100%|execution.fee=101%"
        "execution.queue_model: must be|execution.queue_model=front"
        "execution.stp: must be|execution.stp=ignore"
        "execution.fees: unknown key|execution.fees=0.1%"
        "only single values|execution=1" "lowercase names|Execution.fee=0.1%" "key=value|execution.fee")
    string(FIND "${case}" "|" bar)
    string(SUBSTRING "${case}" 0 ${bar} expected)
    math(EXPR start "${bar} + 1")
    string(SUBSTRING "${case}" ${start} -1 assignment)
    execute_process(COMMAND "${PROGRAM}" paper "${SESSION}" --config "${scratch}" --set "${assignment}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    string(FIND "${error}" "${expected}" position)
    if(NOT "${result}" STREQUAL "1" OR position EQUAL -1)
        message(FATAL_ERROR "Override '${assignment}' must fail naming '${expected}': ${error}")
    endif()
endforeach()
# Later overrides win; inherited BTC is marked against its declared cost.
execute_process(COMMAND "${PROGRAM}" paper "${SESSION}" --config "${scratch}" --set account.usdt=5
    --set account.usdt=0 --set account.btc=0.001 --set account.btc_cost=65.001
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "unrealized=-0.00100000 USDT"
        OR NOT output MATCHES "Initial   \\| 0.00000000 USDT \\| 0.00100000 BTC \\| BTC cost basis=65.00100000 USDT")
    message(FATAL_ERROR "Inherited BTC must be marked against its declared cost: ${output} ${error}")
endif()

file(READ "${SCENARIO}" scenario_text)
string(REPLACE "\r\n" "\n" scenario_text "${scenario_text}")
# file(WRITE) already translates newlines on Windows; request CRLF explicitly instead.
file(CONFIGURE OUTPUT "${scratch}" CONTENT "${scenario_text}" @ONLY NEWLINE_STYLE CRLF)
file(READ "${scratch}" written HEX)
if(NOT written MATCHES "0d0a" OR written MATCHES "0d0d")
    message(FATAL_ERROR "CRLF fixture was not written as single CRLF line endings")
endif()
execute_process(COMMAND "${PROGRAM}" paper "${SESSION}" --config "${scratch}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "fees=0.78001350 USDT")
    message(FATAL_ERROR "CRLF config must be supported")
endif()

set(incomplete "${CMAKE_CURRENT_BINARY_DIR}/paper-incomplete-market.csv")
file(WRITE "${scratch}" "${base}")
file(WRITE "${incomplete}" "tickforge,3,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\nreset,1,0,0,0,connecting\n")
execute_process(COMMAND "${PROGRAM}" paper "${incomplete}" --config "${scratch}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR output MATCHES "Paper complete")
    message(FATAL_ERROR "Incomplete market session must not produce a completed experiment")
endif()

# Machine-readable reports. A comma in the config path checks CSV quoting.
set(reports "${CMAKE_CURRENT_BINARY_DIR}/paper-reports")
file(REMOVE_RECURSE "${reports}")
file(MAKE_DIRECTORY "${reports}")
set(comma_config "${reports}/paper,config.toml")
file(COPY_FILE "${SCENARIO}" "${comma_config}")
execute_process(COMMAND "${PROGRAM}" paper "${SESSION}" --config "${comma_config}" --report "${reports}/run"
    --set execution.stale_after=5s
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/run-orders.csv" orders)
file(READ "${reports}/run-summary.csv" summary)
foreach(expected IN ITEMS
        "4,300,6,script,script,buy,market,,0,100000,10000000000,0,rejected,0,100000,0,0,60933448950,600000,39039975974,-26575076,,,none,book unavailable or stale\n"
        "8,700,8,script,script,sell,market,,0,100000,0,1,filled,100000,0,1,6500000,60920148650,600000,39040093949,-39757401,700,700,none,filled\n")
    string(FIND "${orders}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "Order journal missing: ${expected}\n${orders}\n${error}")
    endif()
endforeach()
foreach(expected IN ITEMS "version,7\n" "command,paper\n" "config,\"${comma_config}\"\n"
        "overrides,execution.stale_after=5s\n" "fee_ppm,1000\n" "stp,cancel_taker\n" "stale_after_ns,5000000000\n"
        "strategy,script\n" "script_orders,8\n" "cancelled_self_trade,0\n"
        "requests,8\nrejected,1\nfills,8\nfees_quote_atoms,78001350\n" "realized_pnl_quote_atoms,-39757401\n"
        "mark_price_atoms,6500000\n" "unrealized_pnl_quote_atoms,-40093949\n" "total_pnl_quote_atoms,-79851350\n"
        "equity_quote_atoms,99920148650\n")
    string(FIND "${summary}" "${expected}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "Summary missing: ${expected}\n${summary}")
    endif()
endforeach()
file(STRINGS "${reports}/run-fills.csv" fill_rows)
list(LENGTH fill_rows fill_count)
if(NOT fill_count EQUAL 9 OR NOT summary MATCHES "status,complete\n$")
    message(FATAL_ERROR "Fill journal needs a header plus eight fills; summary must end complete")
endif()
# Never overwrite an experiment.
execute_process(COMMAND "${PROGRAM}" paper "${SESSION}" --config "${SCENARIO}" --report "${reports}/run"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/run-summary.csv" unchanged)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "already exists" OR NOT "${unchanged}" STREQUAL "${summary}")
    message(FATAL_ERROR "Existing reports must be preserved: ${error}")
endif()
# A failed experiment leaves journals but no summary.
execute_process(COMMAND "${PROGRAM}" paper "${incomplete}" --config "${scratch}" --report "${reports}/failed"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT EXISTS "${reports}/failed-orders.csv" OR EXISTS "${reports}/failed-summary.csv")
    message(FATAL_ERROR "A failed run must not write a summary")
endif()
# Order-rate kill switch: three requests arrive at event #1, the limit is two per minute,
# so the third halts trading; every later request is refused, sells included.
execute_process(COMMAND "${PROGRAM}" paper "${SESSION}" --config "${SCENARIO}" --report "${reports}/halt"
    --set risk.max_orders_per_minute=2
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/halt-summary.csv" summary)
foreach(expected IN ITEMS "Risk      | event #1 | HALTED: no orders after order_rate"
        "risk: trading halted (order_rate)" "Paper complete | 8 requests | 6 rejected | 2 fills")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "Order-rate halt missing: ${expected}\n${output}\n${error}")
    endif()
endforeach()
if(NOT summary MATCHES "max_orders_per_minute,2\n" OR NOT summary MATCHES "risk_state,halted\nrisk_trigger,order_rate\nrisk_event_ordinal,1\n")
    message(FATAL_ERROR "Halt must be recorded in the summary: ${summary}")
endif()
# Scripted limit orders on a v4 session: order 1 rests behind 0.004 BTC at 99.00, trades
# consume the queue and reach it (0.0003 BTC), then a sale at 98.00 trades through it.
# Order 2 rests at 97.00 and is cancelled after event 2, before any trade reaches it.
set(limits_session "${reports}/limits-market.csv")
set(limits_config "${reports}/limits.toml")
file(WRITE "${limits_session}" "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\nsnapshot,1,0,0,0,1,1,1,9900,400000,10100,500000\ntrade,2,0,0,1,9900,350000,11,sell\ntrade,3,0,0,2,9900,80000,12,sell\ntrade,4,0,0,3,9800,1000,13,sell\nend,4\n")
file(WRITE "${limits_config}" "version = 1\n[account]\nusdt = \"1000\"\n[execution]\nfee = \"0.1%\"\nmaker_fee = \"0.02%\"\nquantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n[[orders]]\nafter_event = 1\nid = 1\nside = \"buy\"\ntype = \"limit\"\nprice = \"99.00\"\nquantity = \"0.001\"\n[[orders]]\nafter_event = 1\nid = 2\nside = \"buy\"\ntype = \"limit\"\nprice = \"97.00\"\nquantity = \"0.001\"\n[[cancels]]\nafter_event = 2\nid = 2\n")
execute_process(COMMAND "${PROGRAM}" paper "${limits_session}" --config "${limits_config}" --report "${reports}/limits"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/limits-summary.csv" summary)
file(READ "${reports}/limits-orders.csv" orders)
file(READ "${reports}/limits-fills.csv" fills)
foreach(expected IN ITEMS "Fee       | taker 1000 ppm | maker 200 ppm"
        "Order #1 | BUY 0.00100000 BTC | LIMIT 99.00 USDT" "OPEN (resting in the book)"
        "price=99.00 USDT | quantity=0.00030000 BTC | notional=0.02970000 USDT | fee=0.00000594 USDT | maker via queue"
        "price=99.00 USDT | quantity=0.00070000 BTC | notional=0.06930000 USDT | fee=0.00001386 USDT | maker via trade_through"
        "Cancel    | order #2 | requested"
        "FILLS   | take 0 | trade_through 1 | book_cross 0 | queue 1 | within 1 s of a data gap 0 | max level share 20.0000%")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "Limit order journal missing: ${expected}\n${output}\n${error}")
    endif()
endforeach()
foreach(expected IN ITEMS ",1,script,script,buy,limit,9900,0,100000,"
        ",filled,100000,0,2,1980," ",2,script,script,buy,limit,9700,0,100000," ",cancelled,0,100000,0,0,")
    string(FIND "${orders}" "${expected}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "Limit order rows missing: ${expected}\n${orders}")
    endif()
endforeach()
if(NOT summary MATCHES "maker_fee_ppm,200\n" OR NOT summary MATCHES "fees_quote_atoms,1980\nmaker_fills,2\n"
        OR NOT summary MATCHES "script_cancels,1\n"
        OR NOT summary MATCHES "fills_take,0\nfills_trade_through,1\nfills_book_cross,0\nfills_queue,1\n"
        OR NOT summary MATCHES "fills_near_data_gap,0\nmax_level_share_ppm,200000\n"
        OR NOT fills MATCHES ",maker,queue,400000,200000,\n" OR NOT fills MATCHES ",maker,trade_through,400000,148936,\n")
    message(FATAL_ERROR "Limit order summary mismatch:\n${summary}\n${fills}")
endif()
# Fill diagnostics: trade 12 follows 10, so a market buy right after it is flagged as near
# a data gap. Markouts compare the 100.00 fill with the first trusted mid at or after
# +1 s (101.50: +0.0015 USDT for 0.001 BTC) and +10 s (98.50: -0.0015); the session
# ends before +60 s, so that horizon stays empty.
set(markout_session "${reports}/markout-market.csv")
set(markout_config "${reports}/markout.toml")
file(WRITE "${markout_session}" "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\nsnapshot,1,0,0,0,1,1,1,9900,1000000,10000,1000000\ntrade,2,0,0,500000000,9950,100000,10,buy\ntrade,3,0,0,600000000,9950,100000,12,buy\nsnapshot,4,0,0,1700000000,2,1,1,10100,1000000,10200,1000000\nsnapshot,5,0,0,12000000000,3,1,1,9800,1000000,9900,1000000\nend,5\n")
file(WRITE "${markout_config}" "version = 1\n[account]\nusdt = \"1000\"\n[execution]\nfee = \"0.1%\"\nquantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n[[orders]]\nafter_event = 3\nid = 1\nside = \"buy\"\nquantity = \"0.001\"\nmax_spend = \"1\"\n")
execute_process(COMMAND "${PROGRAM}" paper "${markout_session}" --config "${markout_config}" --report "${reports}/markout"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/markout-summary.csv" summary)
file(READ "${reports}/markout-fills.csv" fills)
file(READ "${reports}/markout-markouts.csv" markouts)
foreach(expected IN ITEMS "FILLS   | take 1 | trade_through 0 | book_cross 0 | queue 0 | within 1 s of a data gap 1"
        "MARKOUT | maker | 1s +0.00000000 USDT over 0 fills | 10s +0.00000000 USDT over 0 fills | 60s +0.00000000 USDT over 0 fills\n"
        "MARKOUT | taker | 1s +0.00150000 USDT over 1 fills (+1.50 USDT/BTC) | 10s -0.00150000 USDT over 1 fills (-1.50 USDT/BTC) | 60s +0.00000000 USDT over 0 fills\n")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "Fill diagnostics missing: ${expected}\n${output}\n${error}")
    endif()
endforeach()
if(NOT fills MATCHES ",taker,take,,,0\n" OR NOT markouts MATCHES "\n1,1,script,buy,taker,10000,100000,600000000,150000,-150000,\n$"
        OR NOT summary MATCHES "fills_take,1\n" OR NOT summary MATCHES "fills_near_data_gap,1\n"
        OR NOT summary MATCHES "taker_markout_1s_fills,1\ntaker_markout_1s_quantity_atoms,100000\ntaker_markout_1s_quote_atoms,150000\n"
        OR NOT summary MATCHES "taker_markout_10s_quote_atoms,-150000\ntaker_markout_60s_fills,0\n"
        OR NOT summary MATCHES "markouts_file,markout-markouts.csv\n")
    message(FATAL_ERROR "Fill diagnostics reports mismatch:\n${fills}\n${markouts}\n${summary}")
endif()
foreach(case IN ITEMS "orders[0].price: is required|[[orders]]\nafter_event = 1\nid = 1\nside = \"buy\"\ntype = \"limit\"\nquantity = \"0.001\"\n"
        "orders[0].max_spend: applies to market buys only|[[orders]]\nafter_event = 1\nid = 1\nside = \"buy\"\ntype = \"limit\"\nprice = \"1\"\nquantity = \"0.001\"\nmax_spend = \"1\"\n"
        "orders[0].post_only: applies to limit orders only|[[orders]]\nafter_event = 1\nid = 1\nside = \"sell\"\nquantity = \"0.001\"\npost_only = true\n"
        "orders[0].post_only: must be true or false|[[orders]]\nafter_event = 1\nid = 1\nside = \"sell\"\ntype = \"limit\"\nprice = \"1\"\nquantity = \"0.001\"\npost_only = \"yes\"\n"
        "cancels[0].id: must name an order|[[cancels]]\nafter_event = 1\nid = 9\n")
    string(FIND "${case}" "|" bar)
    string(SUBSTRING "${case}" 0 ${bar} expected)
    math(EXPR start "${bar} + 1")
    string(SUBSTRING "${case}" ${start} -1 rows)
    file(WRITE "${scratch}" "${base}${rows}")
    execute_process(COMMAND "${PROGRAM}" paper "${SESSION}" --config "${scratch}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    string(FIND "${error}" "${expected}" position)
    if(NOT "${result}" STREQUAL "1" OR position EQUAL -1)
        message(FATAL_ERROR "Invalid limit config must fail naming '${expected}':\n${rows}\n${error}")
    endif()
endforeach()

# v5 non-BTC paper session (XRPUSDT: 4 price decimals, 2 quantity decimals, 0.10 XRP step,
# 5 USDT min_notional): checks generic quote/base keys, default venue quantity_step,
# min_notional rejection, 4-decimal price formatting, markouts, and summary metadata.
set(xrp_paper_session "${reports}/xrp-market.csv")
set(xrp_paper_cfg "${reports}/xrp-paper.toml")
file(WRITE "${xrp_paper_session}"
    "tickforge,5,instruments=1\n"
    "instrument,0,BINANCE_SPOT,XRPUSDT,base=XRP,quote=USDT,price_decimals=4,quantity_decimals=2,quote_decimals=8,"
    "price_tick=1,quantity_step=10,min_qty=100,max_qty=0,market_step=0,max_market_qty=0,min_notional=500000000,market_min_notional=1\n"
    "snapshot,0,1,0,0,0,1,1,1,5490,5000,5500,5000\n"
    "snapshot,0,2,0,0,500000000,2,1,1,5580,5000,5610,5000\n"
    "trade,0,3,0,0,600000000,5600,2500,1,buy\n"
    "snapshot,0,4,0,0,2000000000,3,1,1,5540,5000,5560,5000\n"
    "end,4\n")
file(WRITE "${xrp_paper_cfg}"
    "version = 1\n"
    "instrument = \"XRPUSDT\"\n"
    "[account]\nquote = \"100\"\n"
    "[execution]\nfee = \"0.1%\"\nmaker_fee = \"0.02%\"\nmax_order = \"100\"\nmax_position = \"100\"\nstale_after = \"5s\"\n"
    "[[orders]]\nafter_event = 1\nid = 1\nside = \"buy\"\ntype = \"limit\"\nprice = \"0.5432\"\nquantity = \"2.00\"\n"
    "[[orders]]\nafter_event = 1\nid = 2\nside = \"buy\"\nquantity = \"20.00\"\nmax_spend = \"20\"\n"
    "[[orders]]\nafter_event = 2\nid = 3\nside = \"sell\"\ntype = \"limit\"\nprice = \"0.5600\"\nquantity = \"20.00\"\npost_only = true\n")
execute_process(COMMAND "${PROGRAM}" paper "${xrp_paper_session}" --config "${xrp_paper_cfg}" --report "${reports}/xrp"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/xrp-summary.csv" xrp_summary)
foreach(expected IN ITEMS
        "Venue     | BINANCE_SPOT / XRPUSDT | tick=0.0001 USDT | min qty=1.00 XRP | min notional=5.00000000 USDT"
        "Limits    | order=100.00 XRP | position=100.00 XRP | quantity step=0.10 XRP"
        "Order #1 | BUY 2.00 XRP | LIMIT 0.5432 USDT"
        "order notional below venue minimum"
        "FILL #1 | price=0.5500 USDT | quantity=20.00 XRP | notional=11.00000000 USDT | fee=0.01100000 USDT"
        "FILL #2 | price=0.5600 USDT | quantity=20.00 XRP | notional=11.20000000 USDT | fee=0.00224000 USDT | maker via queue"
        "Paper complete | 3 requests | 1 rejected | 2 fills | fees=0.01324000 USDT"
        "realized=+0.18676000 USDT"
        "MARKOUT | maker | 1s +0.10000000 USDT over 1 fills (+0.0050 USDT/XRP)")
    string(FIND "${output}" "${expected}" pos)
    if(NOT "${result}" STREQUAL "0" OR pos EQUAL -1)
        message(FATAL_ERROR "XRPUSDT v5 paper missing '${expected}':\n${output}\n${error}")
    endif()
endforeach()
foreach(expected IN ITEMS "instrument,XRPUSDT\n" "base_asset,XRP\n" "quote_asset,USDT\n"
        "price_scale,10000\n" "quantity_scale,100\n" "quote_scale,100000000\n"
        "price_tick_atoms,1\n" "min_quantity_atoms,100\n" "min_notional_quote_atoms,500000000\n"
        "quantity_step_atoms,10\n" "realized_pnl_quote_atoms,18676000\n")
    string(FIND "${xrp_summary}" "${expected}" pos)
    if(pos EQUAL -1)
        message(FATAL_ERROR "XRPUSDT summary missing '${expected}':\n${xrp_summary}")
    endif()
endforeach()
# Config instrument mismatch and off-step execution.quantity_step are rejected before running.
execute_process(COMMAND "${PROGRAM}" paper "${xrp_paper_session}" --config "${xrp_paper_cfg}" --set instrument=SOLUSDT
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "config instrument: 'SOLUSDT' does not match session instrument 'XRPUSDT'")
    message(FATAL_ERROR "Mismatched config instrument must fail: ${result} ${error}")
endif()
execute_process(COMMAND "${PROGRAM}" paper "${xrp_paper_session}" --config "${xrp_paper_cfg}" --set execution.quantity_step=0.15
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "execution.quantity_step: must be a multiple of the venue quantity step")
    message(FATAL_ERROR "Off-step execution.quantity_step must fail: ${result} ${error}")
endif()

file(REMOVE_RECURSE "${reports}")
file(REMOVE "${scratch}" "${incomplete}")
