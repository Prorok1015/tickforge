foreach(iteration RANGE 1 2)
    execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${SCENARIO}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL "")
        message(FATAL_ERROR "Strategy failed: ${result}, ${error}\n${output}")
    endif()
    foreach(expected IN ITEMS "Signal    | event #1 | BUY ask" "Signal    | event #3 | SELL bid"
            "Paper complete | 2 requests | 0 rejected | 2 fills | fees=0.000202 USDT"
            "total=100.00179800" "quantity=0.00100000 BTC"
            "Market #2 | elapsed=100 ns | execution BLOCKED"
            "cost basis=0.10010000 USDT | average cost=100.10 USDT | realized=+0.00000000 USDT"
            "Net P&L        +0.001798 USDT" "1 fully filled | 1 partially filled (remainder cancelled)" "1 of 2 fills within 1 s of a data gap")
        string(FIND "${output}" "${expected}" position)
        if(position EQUAL -1)
            message(FATAL_ERROR "Missing strategy result: ${expected}\n${output}")
        endif()
    endforeach()
    if(iteration EQUAL 2 AND NOT "${output}" STREQUAL "${previous}")
        message(FATAL_ERROR "Strategy replay is not deterministic")
    endif()
    set(previous "${output}")
endforeach()
foreach(mode IN ITEMS --summary-only --tui)
    execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${SCENARIO}" "${mode}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "Net P&L"
            OR NOT output MATCHES "Data warning" OR output MATCHES "Market #|Order #|Markout|TICKFORGE / REPLAY REPORT")
        message(FATAL_ERROR "${mode} redirected output failed: ${output} ${error}")
    endif()
endforeach()
file(STRINGS "${SESSION}" market_rows)
list(GET market_rows 0 market_header)
list(GET market_rows 1 first_snapshot)
set(prefix "${CMAKE_CURRENT_BINARY_DIR}/strategy-prefix.csv")
file(WRITE "${prefix}" "${market_header}\n${first_snapshot}\nend,1\n")
execute_process(COMMAND "${PROGRAM}" strategy "${prefix}" --config "${SCENARIO}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "1 requests"
        OR output MATCHES "SELL bid" OR NOT output MATCHES "total=0.00100000"
        OR NOT output MATCHES "Unrealized     -0.0011 USDT")
    message(FATAL_ERROR "Prefix replay must hold the partial buy without a future sell: ${output} ${error}")
endif()
execute_process(COMMAND "${PROGRAM}" paper "${SESSION}" --config "${SCENARIO}" RESULT_VARIABLE result)
if(NOT "${result}" STREQUAL "1")
    message(FATAL_ERROR "Script command must reject strategy configuration")
endif()
# Stop-loss: buy at 100.00, the bid drops to 98.00, the position is sold at a loss.
# The policy is flat again, so the next event rebuys while ask <= 100.00 (no cooldown).
set(falling "${CMAKE_CURRENT_BINARY_DIR}/strategy-falling.csv")
file(WRITE "${falling}" "tickforge,3,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\nsnapshot,1,0,1000000100,0,1,1,1,9900,1000000,10000,100000\nsnapshot,2,0,1000000200,100,2,1,1,9800,1000000,9900,1000000\ntrade,3,1000000350,1000000400,200,9900,1000\nend,3\n")
execute_process(COMMAND "${PROGRAM}" strategy "${falling}" --config "${SCENARIO}" --set strategy.stop_loss=1%
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
foreach(expected IN ITEMS "Stop-loss | sell at market when position value is 10000 ppm below cost"
        "Signal    | event #2 | STOP-LOSS" "price=98.00 USDT | quantity=0.00100000 BTC"
        "realized=-0.00219800 USDT" "Signal    | event #3 | BUY ask")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "Missing stop-loss result: ${expected}\n${output} ${error}")
    endif()
endforeach()
# The same session with a 1000 ns cooldown: event #3 (elapsed 200) confirms the exit
# and starts the pause, so the immediate rebuy disappears.
execute_process(COMMAND "${PROGRAM}" strategy "${falling}" --config "${SCENARIO}"
    --set strategy.stop_loss=1% --set strategy.cooldown=1000ns
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
string(FIND "${output}" "Notice    | event #3 | stop-loss closed the position; no buys until elapsed=1200 ns" cooldown)
if(NOT "${result}" STREQUAL "0" OR cooldown EQUAL -1 OR output MATCHES "event #3 \\| BUY"
        OR NOT output MATCHES "Paper complete \\| 2 requests")
    message(FATAL_ERROR "Cooldown must block the rebuy after a stop-loss: ${output} ${error}")
endif()
# Loss limit: at event #2 equity is 99.8999 USDT + 0.001 BTC at 98.00 = 99.9979 USDT,
# 0.0021 below the start, so reduce-only begins. The stop-loss sell is still allowed,
# and the immediate rebuy at event #3 is blocked by the account, not by a cooldown.
execute_process(COMMAND "${PROGRAM}" strategy "${falling}" --config "${SCENARIO}"
    --set strategy.stop_loss=1% --set risk.max_loss=0.002
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
foreach(expected IN ITEMS "Risk      | max loss=0.00200000 USDT | max drawdown=off"
        "Risk      | event #2 | REDUCE-ONLY: sells only after max_loss | equity=99.99790000 USDT | start=100.00000000 USDT"
        "Signal    | event #2 | STOP-LOSS" "Paper complete | 2 requests | 0 rejected | 2 fills")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1 OR output MATCHES "event #3 \\| BUY")
        message(FATAL_ERROR "Loss limit behaviour missing: ${expected}\n${output}\n${error}")
    endif()
endforeach()
# Multi-day UTC reset: event #2 hits max_loss on day 1 (86399 s Unix), event #3 is still
# on day 1 so rebuy is blocked; event #4 crosses 00:00 UTC (86400 s Unix), resets
# day_start_equity to 99.99780200 USDT, lifts reduce-only, and buys again.
set(multiday "${CMAKE_CURRENT_BINARY_DIR}/strategy-multiday.csv")
file(WRITE "${multiday}"
    "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\n"
    "snapshot,1,0,86398000000000,0,1,1,1,9900,1000000,10000,100000\n"
    "snapshot,2,0,86399000000000,1000000000,2,1,1,9800,1000000,9900,1000000\n"
    "trade,3,0,86399500000000,1500000000,9900,1000,1,buy\n"
    "snapshot,4,0,86400000000000,2000000000,3,1,1,9800,1000000,9900,100000\n"
    "end,4\n")
execute_process(COMMAND "${PROGRAM}" strategy "${multiday}" --config "${SCENARIO}"
    --set strategy.stop_loss=1% --set risk.max_loss=0.002
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
foreach(expected IN ITEMS
        "Risk      | event #2 | REDUCE-ONLY: sells only after max_loss"
        "Risk      | event #4 | NORMAL: new UTC day resets max_loss | start=99.99780200 USDT"
        "Signal    | event #4 | BUY ask"
        "Paper complete | 3 requests | 0 rejected | 3 fills")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1 OR output MATCHES "event #3 \\| BUY")
        message(FATAL_ERROR "Multi-day max_loss reset missing '${expected}':\n${output}\n${error}")
    endif()
endforeach()
file(REMOVE "${multiday}")
file(REMOVE "${falling}")

# Invalid strategy values are rejected naming the key.
foreach(case IN ITEMS "strategy: invalid threshold|strategy.sell_above=99"
        "strategy: invalid threshold|strategy.quantity=0.000001"
        "strategy: invalid threshold|strategy.buy_budget=0"
        "strategy: invalid threshold|strategy.stop_loss=100%"
        "strategy: invalid threshold|strategy.cooldown=5ns"
        "strategy.type: must be|strategy.type=grid"
        "strategy.buy_below: '100.001' has more than 2|strategy.buy_below=100.001")
    string(FIND "${case}" "|" bar)
    string(SUBSTRING "${case}" 0 ${bar} expected)
    math(EXPR start "${bar} + 1")
    string(SUBSTRING "${case}" ${start} -1 assignment)
    execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${SCENARIO}" --set "${assignment}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    string(FIND "${error}" "${expected}" position)
    if(NOT "${result}" STREQUAL "1" OR position EQUAL -1 OR output MATCHES "Paper complete")
        message(FATAL_ERROR "Invalid strategy override '${assignment}' must fail naming '${expected}': ${error}")
    endif()
endforeach()

# Strategy reports carry signals and parameters, and are identical across runs.
set(reports "${CMAKE_CURRENT_BINARY_DIR}/strategy-reports")
file(REMOVE_RECURSE "${reports}")
file(MAKE_DIRECTORY "${reports}")
foreach(run IN ITEMS first second)
    execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${SCENARIO}" --report "${reports}/${run}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "Report    \\| ")
        message(FATAL_ERROR "Strategy report failed: ${error}")
    endif()
endforeach()
file(READ "${reports}/first-orders.csv" orders)
file(READ "${reports}/first-summary.csv" summary)
foreach(expected IN ITEMS "1,0,1,threshold,buy,buy,market,,0,200000,1000000000,1,partially_filled,100000,100000,1,10000,"
        "3,200,2,threshold,take_profit,sell,market,,0,100000,0,1,filled,100000,0,1,10200,10000179800,0,0,179800,200,200,none,filled\n")
    string(FIND "${orders}" "${expected}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "Strategy order journal missing: ${expected}\n${orders}")
    endif()
endforeach()
foreach(expected IN ITEMS "command,strategy\n" "strategy,threshold\nbuy_price_atoms,10000\nsell_price_atoms,10200\n"
        "stop_loss_ppm,0\ncooldown_ns,0\n" "events,4\n" "realized_pnl_quote_atoms,179800\n"
        "total_pnl_quote_atoms,179800\n" "status,complete\n")
    string(FIND "${summary}" "${expected}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "Strategy summary missing: ${expected}\n${summary}")
    endif()
endforeach()
foreach(kind IN ITEMS orders fills)
    file(READ "${reports}/first-${kind}.csv" first)
    file(READ "${reports}/second-${kind}.csv" second)
    if(NOT "${first}" STREQUAL "${second}")
        message(FATAL_ERROR "Strategy ${kind} journal must be deterministic")
    endif()
endforeach()
file(READ "${reports}/second-summary.csv" second)
string(REPLACE "second-" "first-" second "${second}")
if(NOT "${summary}" STREQUAL "${second}")
    message(FATAL_ERROR "Strategy summary must be deterministic")
endif()
# Latency: the buy decided at event #1 (t=0) executes at t=150, after the reset at t=100,
# so it is cancelled for lack of a trusted book and counted, not silently dropped.
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${SCENARIO}" --report "${reports}/delayed"
    --set execution.order_latency=150ns
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/delayed-summary.csv" summary)
file(READ "${reports}/delayed-orders.csv" orders)
foreach(expected IN ITEMS "order_latency_ns,150\nreport_latency_ns,0\n" "requests,1\nrejected,0\nfills,0\n"
        "cancelled_no_trusted_book,1\ncancelled_session_ended,0\n" "realized_pnl_quote_atoms,0\n")
    string(FIND "${summary}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "Delayed summary missing: ${expected}\n${summary}\n${output}\n${error}")
    endif()
endforeach()
if(NOT orders MATCHES ",150,150,no_trusted_book,no trusted book at execution time; order cancelled\n"
        OR NOT output MATCHES "Sent      \\| order #1 \\| elapsed=0 ns")
    message(FATAL_ERROR "Cancelled in-flight order must be journaled: ${orders}\n${output}")
endif()
# Holding BTC without any trusted bid: unrealized PnL is unavailable, not guessed.
set(no_quotes "${reports}/no-quotes.csv")
file(WRITE "${no_quotes}" "tickforge,3,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\nreset,1,0,0,0,connecting\nend,1\n")
execute_process(COMMAND "${PROGRAM}" strategy "${no_quotes}" --config "${SCENARIO}" --report "${reports}/held"
    --set account.usdt=0 --set account.btc=0.001 --set account.btc_cost=0.1
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/held-summary.csv" summary)
if(NOT "${result}" STREQUAL "0" OR NOT summary MATCHES "mark_price_atoms,\nmark_event_ordinal,\nmarket_value_quote_atoms,\nunrealized_pnl_quote_atoms,\ntotal_pnl_quote_atoms,\nequity_quote_atoms,\n")
    message(FATAL_ERROR "Unavailable valuation must be empty fields: ${summary} ${error}")
endif()

# threshold_maker on a v4 session: the bid joins 99.00 behind 0.01 BTC, a 0.012 BTC sale
# fills it as maker; the ask then rests at 102.00 and a buyer lifts it.
set(maker_market "${reports}/maker-market.csv")
file(WRITE "${maker_market}" "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\nsnapshot,1,0,0,0,1,1,1,9900,1000000,10000,100000\ntrade,2,0,0,1,9900,1200000,11,sell\nsnapshot,3,0,0,2,2,1,1,10100,1000000,10250,1000000\ntrade,4,0,0,3,10200,200000,12,buy\nend,4\n")
execute_process(COMMAND "${PROGRAM}" strategy "${maker_market}" --config "${SCENARIO}" --report "${reports}/maker"
    --set strategy.type=threshold_maker --set execution.maker_fee=0.02%
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/maker-summary.csv" summary)
foreach(expected IN ITEMS "Strategy  | threshold_maker | post-only bid at <= 100.00 USDT"
        "Signal    | event #1 | BUY limit bid placed" "LIMIT 99.00 USDT post-only"
        "price=99.00 USDT | quantity=0.00200000 BTC | notional=0.19800000 USDT | fee=0.00003960 USDT | maker"
        "Signal    | event #2 | SELL limit ask placed" "LIMIT 102.00 USDT post-only"
        "price=102.00 USDT | quantity=0.00200000 BTC | notional=0.20400000 USDT | fee=0.00004080 USDT | maker"
        "realized=+0.00591960 USDT")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "Maker strategy missing: ${expected}\n${output}\n${error}")
    endif()
endforeach()
if(NOT summary MATCHES "strategy,threshold_maker\n" OR NOT summary MATCHES "maker_fills,2\n"
        OR NOT summary MATCHES "fills_queue,2\n" OR NOT output MATCHES "maker via queue")
    message(FATAL_ERROR "Maker summary mismatch: ${summary}")
endif()
# mean_reversion on prices only it has seen: a 3 s warm-up, then a dip 1% below the
# average buys at 95.00 and the bounce sells at 97.00 (above cost + 1%). Its config holds
# no absolute price, so threshold keys are rejected.
set(relative_market "${reports}/relative-market.csv")
set(relative_config "${reports}/relative.toml")
file(WRITE "${relative_market}" "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\nsnapshot,1,0,0,0,1,1,1,9999,100000000,10001,100000000\nsnapshot,2,0,0,1000000000,2,1,1,9999,100000000,10001,100000000\nsnapshot,3,0,0,2500000000,3,1,1,9999,100000000,10001,100000000\nsnapshot,4,0,0,3000000000,4,1,1,9498,100000000,9500,100000000\nsnapshot,5,0,0,3500000000,5,1,1,9700,100000000,9702,100000000\nend,5\n")
file(WRITE "${relative_config}" "version = 1\n[account]\nusdt = \"1000\"\n[execution]\nfee = \"0.1%\"\nquantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n[strategy]\ntype = \"mean_reversion\"\nwindow = \"3s\"\nentry_below = \"1%\"\ntake_profit = \"1%\"\nquantity = \"0.001\"\nbuy_budget = \"1\"\n")
execute_process(COMMAND "${PROGRAM}" strategy "${relative_market}" --config "${relative_config}" --report "${reports}/relative"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/relative-summary.csv" summary)
foreach(expected IN ITEMS "Strategy  | mean_reversion | buy when the ask is 1.00% below the 3 s average"
        "Notice    | event #3 | warm-up complete: average 100.00, buying at <= 99.00"
        "Signal    | event #4 | BUY ask threshold reached" "price=95.00 USDT | quantity=0.00100000 BTC"
        "Signal    | event #5 | SELL bid threshold reached" "price=97.00 USDT | quantity=0.00100000 BTC"
        "realized=+0.00180800 USDT")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "Mean reversion missing: ${expected}\n${output}\n${error}")
    endif()
endforeach()
if(NOT summary MATCHES "strategy,mean_reversion\nwindow_ns,3000000000\nentry_below_ppm,10000\ntake_profit_ppm,10000\n"
        OR NOT summary MATCHES "max_gap_ns,10000000000\n")
    message(FATAL_ERROR "Mean reversion summary mismatch: ${summary}")
endif()
execute_process(COMMAND "${PROGRAM}" strategy "${relative_market}" --config "${relative_config}"
    --set strategy.buy_below=100 RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "strategy.buy_below: unknown key")
    message(FATAL_ERROR "mean_reversion must reject absolute thresholds: ${result} ${error}")
endif()
execute_process(COMMAND "${PROGRAM}" strategy "${relative_market}" --config "${relative_config}"
    --set strategy.reprice=0.05% RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "strategy.reprice: unknown key")
    message(FATAL_ERROR "taker mean_reversion must reject maker-only reprice: ${result} ${error}")
endif()

# mean_reversion_maker on the same relative config: warms up over 3 s (average 100.00 ->
# post-only bid at 99.00), fills via book_cross when event #4 drops asks to 95.00, then
# rests a post-only ask 1% above 99.00 (at 100.00) with maker fee 0.02%.
set(mrm_market "${reports}/mrm-market.csv")
file(WRITE "${mrm_market}"
    "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\n"
    "snapshot,1,0,0,0,1,1,1,9999,100000000,10001,100000000\n"
    "snapshot,2,0,0,2500000000,2,1,1,9999,100000000,10001,100000000\n"
    "trade,3,0,0,2600000000,9850,100000,1,sell\n"
    "snapshot,4,0,0,3000000000,3,1,1,9950,100000000,9960,100000000\n"
    "trade,5,0,0,3100000000,10050,100000,2,buy\n"
    "end,5\n")
execute_process(COMMAND "${PROGRAM}" strategy "${mrm_market}" --config "${relative_config}"
    --set strategy.type=mean_reversion_maker --set execution.maker_fee=0.02% --set strategy.reprice=0.1%
    --report "${reports}/mrm"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/mrm-summary.csv" mrm_summary)
foreach(expected IN ITEMS "Strategy  | mean_reversion_maker | post-only bid 1.00% below the 3 s average (reprice 0.10%)"
        "LIMIT 99.00 USDT post-only"
        "LIMIT 100.02 USDT post-only"
        "maker via trade_through"
        "Paper complete | 3 requests | 0 rejected | 2 fills"
        "realized=+0.00098019 USDT")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "mean_reversion_maker missing '${expected}':\n${output}\n${error}")
    endif()
endforeach()
if(NOT mrm_summary MATCHES "strategy,mean_reversion_maker\n" OR NOT mrm_summary MATCHES "reprice_ppm,1000\n"
        OR NOT mrm_summary MATCHES "maker_fills,2\n")
    message(FATAL_ERROR "mean_reversion_maker summary mismatch:\n${mrm_summary}")
endif()

# Persisting ledger, resting limit orders, and risk state across restarts (--state):
# Part 1 places resting post-only buy #1 at 99.00 and exits with 1 open order saved.
# Part 2 restores from state.toml, fills buy #1, places ask #2 at 102.00, lifts it, and
# finishes flat with the exact two-part maker profit (+0.00591960 USDT).
set(part1 "${reports}/persist-part1.csv")
set(part2 "${reports}/persist-part2.csv")
set(state_file "${reports}/bot-state.toml")
file(WRITE "${part1}" "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\nsnapshot,1,0,0,0,1,1,1,9900,1000000,10000,100000\nend,1\n")
file(WRITE "${part2}" "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\nsnapshot,1,0,0,0,1,1,1,9900,1000000,10000,100000\ntrade,2,0,0,1,9900,1200000,11,sell\nsnapshot,3,0,0,2,2,1,1,10100,1000000,10250,1000000\ntrade,4,0,0,3,10200,200000,12,buy\nend,4\n")

execute_process(COMMAND "${PROGRAM}" strategy "${part1}" --config "${SCENARIO}"
    --set strategy.type=threshold_maker --set execution.maker_fee=0.02% --state "${state_file}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "State     \\| saved to .* \\| 1 open order\\(s\\)"
        OR NOT EXISTS "${state_file}")
    message(FATAL_ERROR "Part 1 must persist the resting limit buy: ${result}\n${output}\n${error}")
endif()

execute_process(COMMAND "${PROGRAM}" strategy "${part2}" --config "${SCENARIO}"
    --set strategy.type=threshold_maker --set execution.maker_fee=0.02% --state "${state_file}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
foreach(expected IN ITEMS "State     | restored from" "1 open order(s) | risk normal"
        "Order #1 | BUY 0.00200000 BTC | LIMIT 99.00 USDT post-only"
        "Order #2 | SELL 0.00200000 BTC | LIMIT 102.00 USDT post-only"
        "Order #3 | BUY 0.00200000 BTC | LIMIT 100.00 USDT post-only"
        "realized=+0.00591960 USDT"
        "State     | saved to")
    string(FIND "${output}" "${expected}" position)
    if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
        message(FATAL_ERROR "Part 2 restart recovery missing '${expected}':\n${output}\n${error}")
    endif()
endforeach()

# Tampering with persisted cash violates conservation and is refused before running.
file(READ "${state_file}" state_text)
string(REPLACE "initial_equity_quote_atoms = 10000000000" "initial_equity_quote_atoms = 10000000001" bad_state "${state_text}")
file(WRITE "${reports}/corrupt-state.toml" "${bad_state}")
execute_process(COMMAND "${PROGRAM}" strategy "${part1}" --config "${SCENARIO}"
    --state "${reports}/corrupt-state.toml" RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "conservation")
    message(FATAL_ERROR "Tampered state file must fail conservation check: ${result} ${error}")
endif()

# Multi-strategy portfolio: shipped example config, validation errors, STP, per-strategy
# risk quarantine, PREFIX-strategies.csv, --set strategies.<id>.<key>, and --state restart.
get_filename_component(repo_root "${SCENARIO}" DIRECTORY)
get_filename_component(repo_root "${repo_root}" DIRECTORY)
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${repo_root}/examples/multi-strategy.toml"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "Portfolio \\| 2 strategies"
        OR NOT output MATCHES "\\[mr_taker\\]" OR NOT output MATCHES "\\[mr_maker\\]"
        OR NOT output MATCHES "\\[unallocated\\] USDT=100.00000000")
    message(FATAL_ERROR "examples/multi-strategy.toml failed: ${result}\n${output}\n${error}")
endif()

set(multi_cfg "${reports}/multi.toml")
file(WRITE "${multi_cfg}"
    "version = 1\n"
    "[account]\nusdt = \"99.798\"\nbtc = \"0.002\"\nbtc_cost = \"0.202\"\n"
    "[execution]\nfee = \"0.1%\"\nmaker_fee = \"0.02%\"\nstp = \"cancel_taker\"\n"
    "quantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n"
    "[risk]\nmax_loss = \"0.01\"\n"
    "[[strategies]]\nid = \"maker\"\nusdt = \"40\"\nbtc = \"0.002\"\nbtc_cost = \"0.202\"\n"
    "type = \"threshold_maker\"\nbuy_below = \"95.00\"\nsell_above = \"102.00\"\nquantity = \"0.002\"\nbuy_budget = \"1\"\n"
    "[[strategies]]\nid = \"taker\"\nusdt = \"40\"\n"
    "type = \"threshold\"\nbuy_below = \"103.00\"\nsell_above = \"105.00\"\nquantity = \"0.002\"\nbuy_budget = \"1\"\n"
    "risk.max_loss = \"0.005\"\n")

execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${multi_cfg}"
    --set strategies.ghost.buy_below=90 RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "unknown strategy id 'ghost'")
    message(FATAL_ERROR "Unknown strategy id override must fail: ${result} ${error}")
endif()
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${multi_cfg}"
    --set strategies.taker.usdt=70 RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "allocated usdt across \\[\\[strategies\\]\\] exceeds account.usdt")
    message(FATAL_ERROR "Over-allocated capital must fail: ${result} ${error}")
endif()

set(ms_part1 "${reports}/ms-part1.csv")
set(ms_part2 "${reports}/ms-part2.csv")
set(ms_state "${reports}/ms-state.toml")
file(WRITE "${ms_part1}"
    "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\n"
    "snapshot,1,0,0,0,1,1,1,10150,500000,10250,500000\n"
    "end,1\n")
file(WRITE "${ms_part2}"
    "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\n"
    "snapshot,1,0,0,0,1,1,1,10150,500000,10250,500000\n"
    "trade,2,0,0,1000,10250,200000,1,buy\n"
    "snapshot,3,0,0,2000,2,1,1,10100,500000,10200,500000\n"
    "end,3\n")

execute_process(COMMAND "${PROGRAM}" strategy "${ms_part1}" --config "${multi_cfg}"
    --report "${reports}/ms1" --state "${ms_state}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/ms1-summary.csv" ms1_summary)
file(READ "${reports}/ms1-orders.csv" ms1_orders)
file(READ "${reports}/ms1-strategies.csv" ms1_strats)
foreach(expected IN ITEMS "Order #1 | [maker] SELL 0.00200000 BTC | LIMIT 102.00 USDT post-only"
        "Order #2 | [taker] BUY 0.00200000 BTC" "self-trade prevented; incoming order cancelled"
        "[unallocated] USDT=19.79800000" "State     | saved to")
    string(FIND "${output}" "${expected}" pos)
    if(NOT "${result}" STREQUAL "0" OR pos EQUAL -1)
        message(FATAL_ERROR "Multi-strategy part 1 missing '${expected}':\n${output}\n${error}")
    endif()
endforeach()
if(NOT ms1_summary MATCHES "strategy,multi\nstrategy_count,2\n"
        OR NOT ms1_summary MATCHES "cancelled_self_trade,1\n"
        OR NOT ms1_summary MATCHES "strategies_file,ms1-strategies.csv\n"
        OR NOT ms1_orders MATCHES ",2,taker,buy,buy,market,.*,self_trade,self-trade prevented"
        OR NOT ms1_strats MATCHES "\nmaker,threshold_maker,"
        OR NOT ms1_strats MATCHES "\ntaker,threshold,")
    message(FATAL_ERROR "Multi-strategy part 1 CSV mismatch:\n${ms1_summary}\n${ms1_orders}\n${ms1_strats}")
endif()

# Resuming with a tighter per-strategy max_loss via --set strategies.taker.risk.max_loss=0.003:
# maker's restored ask #1 fills on trade #2 (+0.00195920 USDT) and maker rests buy #4 at 95.00;
# taker buys #5 at 102.50, and snapshot #3 (bid 101.00) quarantines only [taker] into
# reduce_only while [maker] and the account stay normal.
execute_process(COMMAND "${PROGRAM}" strategy "${ms_part2}" --config "${multi_cfg}"
    --set strategies.taker.risk.max_loss=0.003 --report "${reports}/ms2" --state "${ms_state}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/ms2-strategies.csv" ms2_strats)
file(READ "${reports}/ms2-fills.csv" ms2_fills)
foreach(expected IN ITEMS "Risk      | [taker] event #3 | REDUCE-ONLY: sells only after max_loss"
        "[maker] USDT=40.20395920 | BTC=0.00000000 | realized=+0.00195920 USDT"
        "[taker] USDT=39.79479500 | BTC=0.00200000 | realized=+0.00000000 USDT")
    string(FIND "${output}" "${expected}" pos)
    if(NOT "${result}" STREQUAL "0" OR pos EQUAL -1)
        message(FATAL_ERROR "Multi-strategy part 2 missing '${expected}':\n${output}\n${error}")
    endif()
endforeach()
if(NOT ms2_strats MATCHES "\nmaker,threshold_maker,.*,195920,.*,normal,none,"
        OR NOT ms2_strats MATCHES "\ntaker,threshold,.*,0,.*,reduce_only,max_loss,"
        OR NOT ms2_fills MATCHES ",1,1,maker,sell,"
        OR NOT ms2_fills MATCHES ",5,2,taker,buy,")
    message(FATAL_ERROR "Multi-strategy part 2 CSV mismatch:\n${ms2_strats}\n${ms2_fills}")
endif()

# Renaming a strategy ID in the config when resuming from --state is refused before running.
file(READ "${multi_cfg}" multi_text)
string(REPLACE "id = \"taker\"" "id = \"renamed\"" bad_multi_cfg "${multi_text}")
file(WRITE "${reports}/multi-renamed.toml" "${bad_multi_cfg}")
execute_process(COMMAND "${PROGRAM}" strategy "${ms_part1}" --config "${reports}/multi-renamed.toml"
    --state "${ms_state}" RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "strategy IDs do not match")
    message(FATAL_ERROR "Renaming a strategy ID across --state restart must fail: ${result} ${error}")
endif()

# Shipped altcoin example (examples/altcoin-maker.toml) on a v5 XRPUSDT session, plus
# cross-symbol --state guard (restoring an XRPUSDT state file on BTCUSDT is refused).
set(xrp_strat_session "${reports}/xrp-strat.csv")
set(xrp_state "${reports}/xrp-state.toml")
file(WRITE "${xrp_strat_session}"
    "tickforge,5,instruments=1\n"
    "instrument,0,BINANCE_SPOT,XRPUSDT,base=XRP,quote=USDT,price_decimals=4,quantity_decimals=2,quote_decimals=8,"
    "price_tick=1,quantity_step=10,min_qty=100,max_qty=0,market_step=0,max_market_qty=0,min_notional=500000000,market_min_notional=1\n"
    "snapshot,0,1,0,0,0,1,1,1,5999,50000,6001,50000\n"
    "snapshot,0,2,0,0,2000000000,2,1,1,5999,50000,6001,50000\n"
    "end,2\n")
execute_process(COMMAND "${PROGRAM}" strategy "${xrp_strat_session}"
    --config "${repo_root}/examples/altcoin-maker.toml" --set strategy.window=2s --state "${xrp_state}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "Order #1 \\| BUY 25.00 XRP \\| LIMIT 0.5988 USDT post-only")
    message(FATAL_ERROR "examples/altcoin-maker.toml failed: ${result}\n${output}\n${error}")
endif()
execute_process(COMMAND "${PROGRAM}" strategy "${part1}" --config "${SCENARIO}" --state "${xrp_state}"
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "does not match session instrument 'BTCUSDT'")
    message(FATAL_ERROR "Cross-symbol --state restore must fail: ${result} ${error}")
endif()

# Multi-instrument cross-currency triangular arbitrage (`examples/triangular-arb.toml`) on a
# 3-pair v5 session (BTCUSDT, ETHUSDT, ETHBTC):
#   BTCUSDT ask = 80000.00 USDT, ETHBTC ask = 0.03000 BTC (implied ETH = 2400 USDT),
#   ETHUSDT bid = 2450.00 USDT -> forward cycle USDT -> BTC -> ETH -> USDT executes 3 legs
#   and ends flat in USDT with net realized profit.
set(tri_session "${reports}/tri-arb.csv")
file(WRITE "${tri_session}"
    "tickforge,5,instruments=3\n"
    "instrument,0,BINANCE_SPOT,BTCUSDT,base=BTC,quote=USDT,price_decimals=2,quantity_decimals=8,quote_decimals=8,"
    "price_tick=1,quantity_step=1000,min_qty=1000,max_qty=0,market_step=0,max_market_qty=0,min_notional=500000000,market_min_notional=1\n"
    "instrument,1,BINANCE_SPOT,ETHUSDT,base=ETH,quote=USDT,price_decimals=2,quantity_decimals=8,quote_decimals=8,"
    "price_tick=1,quantity_step=10000,min_qty=10000,max_qty=0,market_step=0,max_market_qty=0,min_notional=500000000,market_min_notional=1\n"
    "instrument,2,BINANCE_SPOT,ETHBTC,base=ETH,quote=BTC,price_decimals=5,quantity_decimals=8,quote_decimals=8,"
    "price_tick=1,quantity_step=100000,min_qty=100000,max_qty=0,market_step=0,max_market_qty=0,min_notional=10000,market_min_notional=1\n"
    "snapshot,0,1,0,0,0,1,1,1,7999900,500000000,8000000,500000000\n"
    "snapshot,1,2,0,0,10000000,1,1,1,245000,5000000000,245100,5000000000\n"
    "snapshot,2,3,0,0,20000000,1,1,1,2999,5000000000,3000,5000000000\n"
    "snapshot,1,4,0,0,1500000000,2,1,1,240000,5000000000,240100,5000000000\n"
    "end,4\n")
execute_process(COMMAND "${PROGRAM}" strategy "${tri_session}"
    --config "${repo_root}/examples/triangular-arb.toml" --report "${reports}/tri"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/tri-summary.csv" tri_summary)
foreach(expected IN ITEMS
        "Pairs     | BTCUSDT, ETHUSDT, ETHBTC (home valuation asset: USDT)"
        "Strategy  | cross_arb | BTCUSDT <-> ETHBTC <-> ETHUSDT"
        "Order #1 | BTCUSDT BUY"
        "Order #2 | ETHBTC BUY"
        "Order #3 | ETHUSDT SELL"
        "Paper complete | 3 requests | 0 rejected | 3 fills")
    string(FIND "${output}" "${expected}" pos)
    if(NOT "${result}" STREQUAL "0" OR pos EQUAL -1)
        message(FATAL_ERROR "Triangular arb missing '${expected}':\n${output}\n${error}")
    endif()
endforeach()
if(NOT tri_summary MATCHES "instruments,BTCUSDT;ETHUSDT;ETHBTC\nhome_asset,USDT\n"
        OR NOT tri_summary MATCHES "strategy,cross_arb\n"
        OR NOT tri_summary MATCHES "wallet_BTC_total_atoms,907\nwallet_BTC_cost_basis_home_atoms,72614420\n"
        OR NOT tri_summary MATCHES "wallet_ETH_total_atoms,0\n"
        OR NOT tri_summary MATCHES "realized_pnl_quote_atoms,182640670\n"
        OR NOT tri_summary MATCHES "equity_quote_atoms,100182585343\n")
    message(FATAL_ERROR "Triangular arb summary mismatch:\n${tri_summary}")
endif()

# Cross-pair Lead-Lag (`examples/lead-lag.toml`) on a 2-pair v5 session (BTCUSDT -> SOLUSDT):
# BTCUSDT rallies +1% over a 2 s warm-up while SOLUSDT stays flat -> buys SOLUSDT at 150.00,
# then SOLUSDT catches up to 151.00 -> sells SOLUSDT for profit.
set(ll_session "${reports}/lead-lag.csv")
file(WRITE "${ll_session}"
    "tickforge,5,instruments=2\n"
    "instrument,0,BINANCE_SPOT,BTCUSDT,base=BTC,quote=USDT,price_decimals=2,quantity_decimals=8,quote_decimals=8,"
    "price_tick=1,quantity_step=1000,min_qty=1000,max_qty=0,market_step=0,max_market_qty=0,min_notional=500000000,market_min_notional=1\n"
    "instrument,1,BINANCE_SPOT,SOLUSDT,base=SOL,quote=USDT,price_decimals=2,quantity_decimals=3,quote_decimals=8,"
    "price_tick=1,quantity_step=10,min_qty=10,max_qty=0,market_step=0,max_market_qty=0,min_notional=500000000,market_min_notional=1\n"
    "snapshot,0,1,0,0,0,1,1,1,7999900,500000000,8000100,500000000\n"
    "snapshot,1,2,0,0,0,1,1,1,14999,500000,15001,500000\n"
    "snapshot,0,3,0,0,1000000000,2,1,1,8020000,500000000,8020200,500000000\n"
    "snapshot,0,4,0,0,2000000000,3,1,1,8080000,500000000,8080200,500000000\n"
    "snapshot,1,5,0,0,2500000000,2,1,1,15100,500000,15102,500000\n"
    "end,5\n")
execute_process(COMMAND "${PROGRAM}" strategy "${ll_session}"
    --config "${repo_root}/examples/lead-lag.toml" --set strategy.window=2s
    --report "${reports}/ll"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/ll-summary.csv" ll_summary)
foreach(expected IN ITEMS
        "Strategy  | lead_lag | leader BTCUSDT -> follower SOLUSDT"
        "Order #1 | SOLUSDT BUY 0.500 SOL"
        "Order #2 | SOLUSDT SELL 0.500 SOL"
        "Paper complete | 2 requests | 0 rejected | 2 fills")
    string(FIND "${output}" "${expected}" pos)
    if(NOT "${result}" STREQUAL "0" OR pos EQUAL -1)
        message(FATAL_ERROR "Lead-lag missing '${expected}':\n${output}\n${error}")
    endif()
endforeach()
if(NOT ll_summary MATCHES "strategy,lead_lag\nleader_instrument,BTCUSDT\nfollower_instrument,SOLUSDT\n")
    message(FATAL_ERROR "Lead-lag summary mismatch:\n${ll_summary}")
endif()

# Multi-instrument `[[strategies]]` portfolio + `--state` v3 persistence round-trip:
# [arb] runs cross_arb while [eth_maker] rests a post-only bid on ETHUSDT across a restart.
set(mp_cfg "${reports}/multi-pair-portfolio.toml")
set(mp_state "${reports}/mp-state.toml")
file(WRITE "${mp_cfg}"
    "version = 1\n"
    "instruments = [\"BTCUSDT\", \"ETHUSDT\", \"ETHBTC\"]\n"
    "[account]\nhome = \"USDT\"\nquote = \"1000\"\n"
    "[execution]\nfee = \"0.05%\"\nmaker_fee = \"0.02%\"\nstale_after = \"5s\"\n"
    "[[strategies]]\nid = \"arb\"\nquote = \"500\"\ntype = \"cross_arb\"\n"
    "anchor = \"BTCUSDT\"\ntarget = \"ETHUSDT\"\ncross = \"ETHBTC\"\ntrade_quote = \"100\"\nmin_edge = \"0.10%\"\n"
    "[[strategies]]\nid = \"eth_maker\"\nquote = \"400\"\ntype = \"threshold_maker\"\ninstrument = \"ETHUSDT\"\n"
    "buy_below = \"2460.00\"\nsell_above = \"2500.00\"\nquantity = \"0.05\"\nbuy_budget = \"150\"\n")
# Account-wide execution limits are counted in one instrument's units: with several
# instruments they would never be checked, so the config refuses them instead.
execute_process(COMMAND "${PROGRAM}" strategy "${tri_session}" --config "${mp_cfg}" --set execution.max_position=1
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "execution.max_position: applies to single-instrument sessions only")
    message(FATAL_ERROR "multi-instrument execution.max_position must be refused: ${result} ${error}")
endif()
execute_process(COMMAND "${PROGRAM}" strategy "${tri_session}" --config "${mp_cfg}" --state "${mp_state}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "1 open order\\(s\\)" OR NOT EXISTS "${mp_state}")
    message(FATAL_ERROR "Multi-pair --state part 1 failed: ${result}\n${output}\n${error}")
endif()
execute_process(COMMAND "${PROGRAM}" strategy "${tri_session}" --config "${mp_cfg}" --state "${mp_state}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "State     \\| restored from .* \\| 1 open order\\(s\\)")
    message(FATAL_ERROR "Multi-pair --state part 2 restore failed: ${result}\n${output}\n${error}")
endif()
execute_process(COMMAND "${PROGRAM}" strategy "${ll_session}"
    --config "${repo_root}/examples/lead-lag.toml" --state "${mp_state}"
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "does not match session instruments")
    message(FATAL_ERROR "Mismatched multi-symbol --state restore must fail: ${result} ${error}")
endif()

# ---------------------------------------------------------------------------
# WebAssembly & Pluggable Script Runtimes
# ---------------------------------------------------------------------------

# 1. Shipped Rust WASM strategy (auto-detected via \0asm header) + determinism + CSV summary
foreach(iter RANGE 1 2)
    execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}"
        --config "${repo_root}/examples/wasm-strategy.toml"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL "")
        message(FATAL_ERROR "wasm-strategy.toml failed: ${result}\n${output}\n${error}")
    endif()
    foreach(expected IN ITEMS
            "Strategy  | wasm | rust_threshold.wasm | max 4096 KiB memory"
            "Signal    | event #1 | BUY ask threshold reached"
            "Signal    | event #3 | SELL bid threshold reached"
            "Paper complete | 2 requests | 0 rejected | 2 fills | fees=0.000202 USDT"
            "realized=+0.00179800 USDT")
        string(FIND "${output}" "${expected}" pos)
        if(pos EQUAL -1)
            message(FATAL_ERROR "wasm-strategy missing '${expected}':\n${output}")
        endif()
    endforeach()
    if(iter EQUAL 2 AND NOT "${output}" STREQUAL "${wasm_prev}")
        message(FATAL_ERROR "WASM strategy replay is not deterministic")
    endif()
    set(wasm_prev "${output}")
endforeach()

execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}"
    --config "${repo_root}/examples/wasm-strategy.toml" --report "${reports}/wasm_rep"
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
file(READ "${reports}/wasm_rep-summary.csv" wasm_summary)
if(NOT "${result}" STREQUAL "0"
        OR NOT wasm_summary MATCHES "strategy,wasm\nwasm_module,rust_threshold\\.wasm\nstrategy_source,rust_threshold\\.wasm\nmax_memory_kb,4096\n"
        OR NOT wasm_summary MATCHES "realized_pnl_quote_atoms,179800\n")
    message(FATAL_ERROR "WASM summary CSV mismatch: ${error}\n${wasm_summary}")
endif()

# 2. Shipped zero-toolchain Python strategy (.py -> runtimes/python.wasm) + --set override
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}"
    --config "${repo_root}/examples/python-strategy.toml" --report "${reports}/py_rep"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/py_rep-summary.csv" py_summary)
if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL ""
        OR NOT output MATCHES "Strategy  \\| python \\| python_dip_buyer\\.py \\| max 8192 KiB memory"
        OR NOT output MATCHES "realized=\\+0\\.00179800 USDT"
        OR NOT py_summary MATCHES "strategy,python\nwasm_module,python\\.wasm\nstrategy_source,python_dip_buyer\\.py\nmax_memory_kb,8192\n")
    message(FATAL_ERROR "python-strategy.toml failed: ${result}\n${output}\n${error}\n${py_summary}")
endif()

execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}"
    --config "${repo_root}/examples/python-strategy.toml" --set strategy.buy_below=95.00
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "Paper complete \\| 0 requests")
    message(FATAL_ERROR "Python --set strategy.buy_below=95.00 must suppress buys: ${result}\n${output}\n${error}")
endif()

# 3. Zero-toolchain Lua strategy (.lua -> runtimes/lua.wasm)
set(lua_script "${reports}/lua_threshold.lua")
set(lua_cfg "${reports}/lua.toml")
file(WRITE "${lua_script}"
    "local buy_below, sell_above, qty, budget = 0, 0, 0, 0\n"
    "function init()\n"
    "  buy_below = tf.param_f64('buy_below')\n"
    "  sell_above = tf.param_f64('sell_above')\n"
    "  qty = tf.param_f64('quantity')\n"
    "  budget = tf.param_f64('buy_budget')\n"
    "  tf.set_status('lua ready')\n"
    "end\n"
    "function on_market(inst)\n"
    "  if not tf.book_available(inst) or tf.open_order_count() > 0 then return end\n"
    "  local held = tf.available('BTC')\n"
    "  local ask = tf.best_ask(inst)\n"
    "  local bid = tf.best_bid(inst)\n"
    "  if held == 0 and tf.buys_allowed() and ask > 0 and ask <= buy_below then\n"
    "    tf.buy_market(inst, qty, math.min(budget, tf.available('USDT')))\n"
    "  elseif held > 0 and tf.sells_allowed() and bid >= sell_above then\n"
    "    tf.sell_market(inst, math.min(qty, held))\n"
    "  end\n"
    "end\n")
file(WRITE "${lua_cfg}"
    "version = 1\n[account]\nusdt = \"100\"\n"
    "[execution]\nfee = \"0.1%\"\nquantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n"
    "[strategy]\nfile = \"lua_threshold.lua\"\nbuy_below = \"100.00\"\nsell_above = \"102.00\"\nquantity = \"0.002\"\nbuy_budget = \"10\"\n")
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${lua_cfg}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL ""
        OR NOT output MATCHES "Strategy  \\| lua \\| lua_threshold\\.lua"
        OR NOT output MATCHES "realized=\\+0\\.00179800 USDT")
    message(FATAL_ERROR "Lua script strategy failed: ${result}\n${output}\n${error}")
endif()

# 4. Unread typo key, bad \0asm check, and forbidden runtime+wasm check
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}"
    --config "${repo_root}/examples/python-strategy.toml" --set strategy.typo_param=1
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "unknown key 'typo_param' not read by strategy")
    message(FATAL_ERROR "Python unread typo key must be rejected: ${result} ${error}")
endif()

# 3b. Shipped zero-toolchain Go strategy (.go -> runtimes/go.wasm) + --set override + unread typo key
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}"
    --config "${repo_root}/examples/go-strategy.toml" --report "${reports}/go_rep"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/go_rep-summary.csv" go_summary)
if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL ""
        OR NOT output MATCHES "Strategy  \\| go \\| go_dip_buyer\\.go \\| max 8192 KiB memory"
        OR NOT output MATCHES "realized=\\+0\\.00179800 USDT"
        OR NOT go_summary MATCHES "strategy,go\nwasm_module,go\\.wasm\nstrategy_source,go_dip_buyer\\.go\nmax_memory_kb,8192\n")
    message(FATAL_ERROR "go-strategy.toml failed: ${result}\n${output}\n${error}\n${go_summary}")
endif()

execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}"
    --config "${repo_root}/examples/go-strategy.toml" --set strategy.buy_below=95.00
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "Paper complete \\| 0 requests")
    message(FATAL_ERROR "Go --set strategy.buy_below=95.00 must suppress buys: ${result}\n${output}\n${error}")
endif()

execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}"
    --config "${repo_root}/examples/go-strategy.toml" --set strategy.typo_param=1
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "unknown key 'typo_param' not read by strategy")
    message(FATAL_ERROR "Go unread typo key must be rejected: ${result} ${error}")
endif()

# Verify Go interpreter supports structs, maps, slices, switch, for-range, Init/OnMarket, and limit/cancel
set(go_adv_script "${reports}/go_adv.go")
set(go_adv_cfg "${reports}/go_adv.toml")
file(WRITE "${go_adv_script}"
    "package main\n"
    "import (\n  \"fmt\"\n  \"tickforge_strategy/tf\"\n)\n"
    "const (\n  stateIdle = iota\n  stateDone\n)\n"
    "type cfg struct {\n  buyBelow float64\n  qty float64\n}\n"
    "var (\n  c cfg\n  counts = map[string]int{\"ticks\": 0}\n  state = stateIdle\n)\n"
    "func Init() {\n"
    "  c = cfg{buyBelow: tf.ParamF64(\"buy_below\"), qty: tf.ParamF64(\"quantity\")}\n"
    "  tf.SetStatus(\"go adv ready\")\n"
    "}\n"
    "func OnMarket(inst int32) {\n"
    "  counts[\"ticks\"]++\n"
    "  if !tf.BookAvailable(inst) { return }\n"
    "  if tf.OpenOrderCount() > 0 {\n"
    "    for i := int32(0); i < tf.OpenOrderCount(); i++ {\n"
    "      tf.Cancel(tf.OpenOrderID(i))\n"
    "    }\n"
    "    return\n"
    "  }\n"
    "  switch state {\n"
    "  case stateIdle:\n"
    "    if tf.BestAsk(inst) <= c.buyBelow {\n"
    "      tf.BuyLimit(inst, c.qty, tf.BestBid(inst), true)\n"
    "      state = stateDone\n"
    "      tf.Notice(fmt.Sprintf(\"tick=%d\", counts[\"ticks\"]))\n"
    "    }\n"
    "  }\n"
    "}\n")
file(WRITE "${go_adv_cfg}"
    "version = 1\n[account]\nusdt = \"100\"\n"
    "[execution]\nfee = \"0.1%\"\nmaker_fee = \"0.02%\"\nquantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n"
    "[strategy]\nfile = \"go_adv.go\"\nbuy_below = \"100.00\"\nquantity = \"0.001\"\n")
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${go_adv_cfg}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL ""
        OR NOT output MATCHES "Notice    \\| event #1 \\| tick=1"
        OR NOT output MATCHES "LIMIT 99\\.00 USDT post-only"
        OR NOT output MATCHES "Cancel    \\| event #3 \\| order #1 \\| requested by the strategy")
    message(FATAL_ERROR "Go advanced script test failed: ${result}\n${output}\n${error}")
endif()

file(WRITE "${reports}/bad-wasm-mode.toml"
    "version = 1\n[account]\nusdt = \"100\"\n"
    "[execution]\nfee = \"0.1%\"\nquantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n"
    "[strategy]\nwasm = \"${repo_root}/examples/python_dip_buyer.py\"\nbuy_below = \"100\"\n")
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${reports}/bad-wasm-mode.toml"
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "missing \\\\0asm header")
    message(FATAL_ERROR "Non-WASM file under wasm= must fail: ${result} ${error}")
endif()

file(WRITE "${reports}/bad-wasm-rt.toml"
    "version = 1\n[account]\nusdt = \"100\"\n"
    "[execution]\nfee = \"0.1%\"\nquantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n"
    "[strategy]\nfile = \"${repo_root}/examples/rust_threshold.wasm\"\nruntime = \"${repo_root}/runtimes/python.wasm\"\n")
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${reports}/bad-wasm-rt.toml"
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "cannot specify 'runtime' for a compiled WebAssembly binary")
    message(FATAL_ERROR "Compiled WASM + runtime must fail: ${result} ${error}")
endif()

# 5. Custom drop-in runtime discovery via TICKFORGE_RUNTIMES_DIR (manifest + <ext>.wasm fallback)
set(custom_rt_dir "${reports}/custom_runtimes")
file(MAKE_DIRECTORY "${custom_rt_dir}")
file(COPY_FILE "${repo_root}/runtimes/lua.wasm" "${custom_rt_dir}/custom_alias.wasm")
file(WRITE "${custom_rt_dir}/myext.toml"
    "version = 1\nname = \"mycustom\"\nwasm = \"custom_alias.wasm\"\nextensions = [\".myext\"]\ndefault_memory_kb = 4096\n")
file(COPY_FILE "${lua_script}" "${reports}/dropin.myext")
file(WRITE "${reports}/dropin-manifest.toml"
    "version = 1\n[account]\nusdt = \"100\"\n"
    "[execution]\nfee = \"0.1%\"\nquantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n"
    "[strategy]\nfile = \"dropin.myext\"\nbuy_below = \"100.00\"\nsell_above = \"102.00\"\nquantity = \"0.002\"\nbuy_budget = \"10\"\n")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env "TICKFORGE_RUNTIMES_DIR=${custom_rt_dir}"
    "${PROGRAM}" strategy "${SESSION}" --config "${reports}/dropin-manifest.toml"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "Strategy  \\| mycustom \\| dropin\\.myext")
    message(FATAL_ERROR "Custom manifest drop-in runtime failed: ${result}\n${output}\n${error}")
endif()

file(COPY_FILE "${repo_root}/runtimes/lua.wasm" "${custom_rt_dir}/fbext.wasm")
file(COPY_FILE "${lua_script}" "${reports}/dropin.fbext")
file(WRITE "${reports}/dropin-fallback.toml"
    "version = 1\n[account]\nusdt = \"100\"\n"
    "[execution]\nfee = \"0.1%\"\nquantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n"
    "[strategy]\nfile = \"dropin.fbext\"\nbuy_below = \"100.00\"\nsell_above = \"102.00\"\nquantity = \"0.002\"\nbuy_budget = \"10\"\n")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env "TICKFORGE_RUNTIMES_DIR=${custom_rt_dir}"
    "${PROGRAM}" strategy "${SESSION}" --config "${reports}/dropin-fallback.toml"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "Strategy  \\| fbext \\| dropin\\.fbext")
    message(FATAL_ERROR "Fallback <ext>.wasm drop-in runtime failed: ${result}\n${output}\n${error}")
endif()

# 6. Multi-strategy [[strategies]] portfolio mixing C++ native + WASM + Python script + --state
set(wasm_multi_cfg "${reports}/wasm-multi.toml")
set(wasm_multi_state "${reports}/wasm-multi-state.toml")
file(WRITE "${wasm_multi_cfg}"
    "version = 1\n"
    "[account]\nusdt = \"300\"\n"
    "[execution]\nfee = \"0.1%\"\nmaker_fee = \"0.02%\"\nstp = \"cancel_taker\"\n"
    "quantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.05\"\nstale_after = \"5s\"\n"
    "[[strategies]]\nid = \"native_mk\"\nusdt = \"100\"\ntype = \"threshold_maker\"\n"
    "buy_below = \"98.00\"\nsell_above = \"105.00\"\nquantity = \"0.001\"\nbuy_budget = \"10\"\n"
    "[[strategies]]\nid = \"rust_tk\"\nusdt = \"100\"\nwasm = \"${repo_root}/examples/rust_threshold.wasm\"\n"
    "buy_below = \"100.00\"\nsell_above = \"102.00\"\nquantity = \"0.001\"\nbuy_budget = \"10\"\nstop_loss = \"0%\"\n"
    "[[strategies]]\nid = \"py_tk\"\nusdt = \"100\"\nscript = \"${repo_root}/examples/python_dip_buyer.py\"\n"
    "buy_below = \"100.00\"\nsell_above = \"102.00\"\nquantity = \"0.001\"\nbuy_budget = \"10\"\nstop_loss = \"0%\"\n")
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${wasm_multi_cfg}"
    --report "${reports}/wmulti" --state "${wasm_multi_state}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
file(READ "${reports}/wmulti-strategies.csv" wmulti_strats)
if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL ""
        OR NOT output MATCHES "Portfolio \\| 3 strategies"
        OR NOT wmulti_strats MATCHES "\nnative_mk,threshold_maker,"
        OR NOT wmulti_strats MATCHES "\nrust_tk,wasm,"
        OR NOT wmulti_strats MATCHES "\npy_tk,python,"
        OR NOT EXISTS "${wasm_multi_state}")
    message(FATAL_ERROR "Mixed native+WASM+Python portfolio failed: ${result}\n${output}\n${error}\n${wmulti_strats}")
endif()
execute_process(COMMAND "${PROGRAM}" strategy "${part1}" --config "${wasm_multi_cfg}" --state "${wasm_multi_state}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0" OR NOT output MATCHES "State     \\| restored from")
    message(FATAL_ERROR "Mixed portfolio --state restore failed: ${result}\n${output}\n${error}")
endif()

# --report-json writes the report format v1 of the browser workspace, naming the inputs
# by SHA-256 (overrides included), and never overwrites an existing file.
set(json_report "${reports}/run.json")
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${SCENARIO}" --summary-only
    --set strategy.stop_loss=0% --report-json "${json_report}"
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0")
    message(FATAL_ERROR "--report-json run failed: ${result} ${error}")
endif()
file(READ "${json_report}" json)
file(SHA256 "${SESSION}" session_sha)
file(SHA256 "${SCENARIO}" scenario_sha)
foreach(pair IN ITEMS "tickforge-report|format" "1|version" "replay|kind" "+0.00179800|pnl" "4|events"
        "${session_sha}|inputs;recording;sha256" "${scenario_sha}|inputs;config;sha256"
        "strategy.stop_loss=0%|inputs;overrides;0" "market|orders;0;type" "200|fills;1;executed_ns"
        "100.00000000|series;initial_equity" "1000000100|series;start_unix_ns"
        "99.50|series;prices;0;open;0" "102.50|series;prices;0;close;0" "102.00|series;prices;0;bid;0"
        "0|series;prices;0;gaps;0;from" "100.00179800|series;equity;equity;0")
    string(FIND "${pair}" "|" bar)
    string(SUBSTRING "${pair}" 0 ${bar} expected)
    math(EXPR start "${bar} + 1")
    string(SUBSTRING "${pair}" ${start} -1 path)
    string(JSON actual GET "${json}" ${path})
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "--report-json ${path}: expected '${expected}', got '${actual}'")
    endif()
endforeach()
execute_process(COMMAND "${PROGRAM}" strategy "${SESSION}" --config "${SCENARIO}" --summary-only
    --report-json "${json_report}" RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "already exists")
    message(FATAL_ERROR "--report-json must not overwrite: ${result} ${error}")
endif()

file(REMOVE_RECURSE "${reports}")
