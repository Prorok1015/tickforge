# Offline scenario comparison:
# 1. Scripted resting limit buy + market sell across two sessions, exercising fees,
#    latency, queue fills, no_trusted_book cancellation, 1s/10s/60s markouts, and
#    thread-count determinism across -scenarios.csv and -runs.csv.
# 2. Chained workflow (`optimize ... --report P` followed by `compare --config P-best.toml --report P`),
#    verifying non-overlapping report files and exact PnL reproduction.
set(work "${CMAKE_CURRENT_BINARY_DIR}/compare-cli")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}")

# Session 1:
# t=0s    (#1) snapshot 99.98 / 100.00 (1 BTC each). Script places post-only buy 0.01 BTC @ 99.98
#              (behind 1 BTC in queue) after #1.
# t=100ms (#2) sell trade 1.01 BTC @ 99.98 consumes the 1 BTC queue and fills our 0.01 BTC at 99.98
#              when order_latency < 100ms (ideal 0ms and base 50ms). With 200ms latency the order
#              has not arrived yet!
# t=150ms (#3) reset hides the book; a 200ms order arrives at 200ms with no trusted book -> cancelled!
# t=1.2s  (#4) snapshot 101.00 / 101.02 -> 1s mid is 101.01 (+1.03/BTC = +0.01030000 USDT markout on 0.01 BTC).
#              Script submits market sell 0.01 BTC after #4 (rejected in 200ms scenario: 0 BTC held).
# t=10.5s (#5) snapshot 102.00 / 102.02 -> 10s mid is 102.01 for the buy (+0.02030000), 1s mid for the sell.
# t=62.0s (#6) snapshot 103.00 / 103.02 -> 60s mid for both fills.
set(s1 "${work}/s1.csv")
file(WRITE "${s1}"
    "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\n"
    "snapshot,1,0,0,0,1,1,1,9998,100000000,10000,100000000\n"
    "trade,2,0,0,100000000,9998,101000000,1,sell\n"
    "reset,3,0,0,150000000,gap\n"
    "snapshot,4,0,0,1200000000,2,1,1,10100,100000000,10102,100000000\n"
    "snapshot,5,0,0,10500000000,3,1,1,10200,100000000,10202,100000000\n"
    "snapshot,6,0,0,62000000000,4,1,1,10300,100000000,10302,100000000\n"
    "end,6\n")

set(script_cfg "${work}/script.toml")
file(WRITE "${script_cfg}"
    "version = 1\n"
    "[account]\nusdt = \"100\"\n"
    "[execution]\nfee = \"0.1%\"\nmaker_fee = \"0.05%\"\nquantity_step = \"0.001\"\n"
    "max_order = \"1\"\nmax_position = \"1\"\nstale_after = \"60s\"\n"
    "[[orders]]\nafter_event = 1\nid = 1\nside = \"buy\"\ntype = \"limit\"\nprice = \"99.98\"\nquantity = \"0.01\"\npost_only = true\n"
    "[[orders]]\nafter_event = 4\nid = 2\nside = \"sell\"\ntype = \"market\"\nquantity = \"0.01\"\n")

set(assumptions "${work}/assumptions.toml")
file(WRITE "${assumptions}"
    "version = 1\n"
    "[compare]\nbaseline = \"base-50ms\"\n"
    "[[scenario]]\nname = \"ideal\"\nexecution.fee = \"0%\"\nexecution.maker_fee = \"0%\"\nexecution.order_latency = \"0ms\"\n"
    "[[scenario]]\nname = \"base-50ms\"\nexecution.order_latency = \"50ms\"\n"
    "[[scenario]]\nname = \"late-200ms\"\nexecution.order_latency = \"200ms\"\n")

foreach(threads IN ITEMS 1 3)
    execute_process(COMMAND "${PROGRAM}" compare --config "${script_cfg}" --assumptions "${assumptions}"
        --session "${s1}" --session "${s1}" --threads ${threads} --report "${work}/cmp-t${threads}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL "")
        message(FATAL_ERROR "compare failed (${threads} threads): ${result}\n${output}\n${error}")
    endif()
    # Per session in ideal: buy @ 99.98 (0.9998 USDT), sell @ 101.00 (1.0100 USDT) -> +0.0102 USDT; x2 sessions = +0.0204.
    # In base-50ms: buy fee 0.05% of 0.9998 = 0.00049990, sell fee 0.1% of 1.01 = 0.00101000 -> +0.00869010 per session;
    # x2 sessions = +0.01738020 (+0.0173 truncated to 4 decimals).
    # In late-200ms: buy arrives at 200ms during reset -> nobk=2, sell rejected (0 BTC) -> rej=2, PnL = +0.0000.
    foreach(expected IN ITEMS "3 scenarios | baseline base-50ms"
            "ideal          +0.0204    +0.0030    0.0000     2    0.0000  normal"
            "base-50ms      +0.0173    +0.0000    0.0030     2    0.0010  normal"
            "late-200ms     +0.0000    -0.0173    0.0000     0    0.0000  normal"
            "ideal           4    0    0      2    0     0     2     0   0.99%    +0.0004   +0.0004   +0.0204"
            "late-200ms      4    2    2      0    0     0     0     0   0.00%          -         -         -"
            "dPnL: PnL minus baseline (base-50ms)")
        string(FIND "${output}" "${expected}" pos)
        if(pos EQUAL -1)
            message(FATAL_ERROR "compare output missing '${expected}':\n${output}")
        endif()
    endforeach()
endforeach()

file(READ "${work}/cmp-t1-scenarios.csv" scen1)
file(READ "${work}/cmp-t3-scenarios.csv" scen3)
file(READ "${work}/cmp-t1-runs.csv" runs1)
file(READ "${work}/cmp-t3-runs.csv" runs3)
if(NOT scen1 STREQUAL scen3 OR NOT runs1 STREQUAL runs3)
    message(FATAL_ERROR "thread count changed compare CSV output")
endif()
if(NOT scen1 MATCHES "\nideal,0,.*2040000,301980,2040000,0,2,0,0,normal,0,0,12,4,0,0,0,4,2,2,2,0,0,2,"
        OR NOT scen1 MATCHES "\nbase-50ms,1,.*1738020,0,1738020,301980,2,101000,0,normal,0,0,12,4,0,0,0,4,2,2,2,0,0,2,"
        OR NOT scen1 MATCHES "\nlate-200ms,0,.*0,-1738020,0,0,0,0,0,normal,0,0,12,4,2,2,0,0,0,0,0,0,0,0,")
    message(FATAL_ERROR "scenarios CSV mismatch:\n${scen1}")
endif()

# Chained optimize -> compare sharing one --report prefix.
set(mr_market "${work}/mr.csv")
set(mr_cfg "${work}/mr.toml")
set(mr_search "${work}/search.toml")
file(WRITE "${mr_market}"
    "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\n"
    "snapshot,1,0,0,0,1,1,1,9999,100000000,10001,100000000\n"
    "snapshot,2,0,0,1000000000,2,1,1,9999,100000000,10001,100000000\n"
    "snapshot,3,0,0,2500000000,3,1,1,9999,100000000,10001,100000000\n"
    "snapshot,4,0,0,3000000000,4,1,1,9498,100000000,9500,100000000\n"
    "snapshot,5,0,0,3500000000,5,1,1,9700,100000000,9702,100000000\n"
    "end,5\n")
file(WRITE "${mr_cfg}"
    "version = 1\n[account]\nusdt = \"1000\"\n[execution]\nfee = \"0.1%\"\nquantity_step = \"0.00001\"\n"
    "max_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n"
    "[strategy]\ntype = \"mean_reversion\"\nwindow = \"3s\"\nentry_below = \"2%\"\ntake_profit = \"2%\"\n"
    "quantity = \"0.001\"\nbuy_budget = \"1\"\n")
file(WRITE "${mr_search}"
    "version = 1\n[search]\nmin_round_trips = 1\nselection = \"best\"\n"
    "[[parameter]]\nkey = \"strategy.entry_below\"\nvalues = [\"1%\", \"5%\"]\n"
    "[[parameter]]\nkey = \"strategy.take_profit\"\nvalues = [\"1%\", \"10%\"]\n")

execute_process(COMMAND "${PROGRAM}" optimize --config "${mr_cfg}" --search "${mr_search}"
    --train "${mr_market}" --report "${work}/chain" RESULT_VARIABLE r1 OUTPUT_QUIET ERROR_VARIABLE e1)
execute_process(COMMAND "${PROGRAM}" compare --config "${work}/chain-best.toml" --assumptions "${assumptions}"
    --session "${mr_market}" --report "${work}/chain" RESULT_VARIABLE r2 OUTPUT_QUIET ERROR_VARIABLE e2)
if(NOT "${r1}" STREQUAL "0" OR NOT "${r2}" STREQUAL "0")
    message(FATAL_ERROR "optimize -> compare chain failed: ${r1} (${e1}) / ${r2} (${e2})")
endif()
if(NOT EXISTS "${work}/chain-candidates.csv" OR NOT EXISTS "${work}/chain-best.toml"
        OR NOT EXISTS "${work}/chain-scenarios.csv" OR NOT EXISTS "${work}/chain-runs.csv")
    message(FATAL_ERROR "chained report files missing")
endif()

# Maker queue-model sensitivity: bid at 99.00 starts with 0.004 BTC ahead, grows to 0.008,
# cancels back to 0.004 without trades, then 0.003 sells at 99.00. Only `proportional`
# credits half the cancellations ahead of us (200000 ahead -> 0.001 BTC buy fill) and
# captures the bounce to 103.00; `conservative` and `trade_through` stay unfilled.
set(q_market "${work}/queue.csv")
set(q_cfg "${work}/maker.toml")
set(q_assumptions "${work}/queue-assumptions.toml")
file(WRITE "${q_market}"
    "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\n"
    "snapshot,1,0,0,0,1,1,1,9900,400000,10100,1000000\n"
    "depth,2,0,0,10000000,2,2,1,0,9900,800000\n"
    "depth,3,0,0,20000000,3,3,1,0,9900,400000\n"
    "trade,4,0,0,30000000,9900,300000,1,sell\n"
    "snapshot,5,0,0,40000000,4,1,1,10100,1000000,10200,1000000\n"
    "trade,6,0,0,50000000,10300,100000,2,buy\n"
    "end,6\n")
file(WRITE "${q_cfg}"
    "version = 1\n[account]\nusdt = \"100\"\n"
    "[execution]\nfee = \"0.1%\"\nmaker_fee = \"0%\"\nquantity_step = \"0.001\"\n"
    "max_order = \"1\"\nmax_position = \"1\"\nstale_after = \"5s\"\n"
    "[strategy]\ntype = \"threshold_maker\"\nbuy_below = \"100.00\"\nsell_above = \"102.00\"\n"
    "quantity = \"0.001\"\nbuy_budget = \"10\"\n")
file(WRITE "${q_assumptions}"
    "version = 1\n[compare]\nbaseline = \"conservative\"\n"
    "[[scenario]]\nname = \"proportional\"\nexecution.queue_model = \"proportional\"\n"
    "[[scenario]]\nname = \"conservative\"\nexecution.queue_model = \"conservative\"\n"
    "[[scenario]]\nname = \"trade-through\"\nexecution.queue_model = \"trade_through\"\n")

execute_process(COMMAND "${PROGRAM}" compare --config "${q_cfg}" --assumptions "${q_assumptions}"
    --session "${q_market}" --report "${work}/qcmp"
    RESULT_VARIABLE q_res OUTPUT_VARIABLE q_out ERROR_VARIABLE q_err)
if(NOT "${q_res}" STREQUAL "0" OR NOT "${q_err}" STREQUAL "")
    message(FATAL_ERROR "queue_model compare failed: ${q_res}\n${q_out}\n${q_err}")
endif()
file(READ "${work}/qcmp-scenarios.csv" q_scen)
if(NOT q_scen MATCHES "\nproportional,0,execution.queue_model=proportional,1,10000000000,0,1000,0,proportional,.*300000,300000,300000,0,1,"
        OR NOT q_scen MATCHES "\nconservative,1,execution.queue_model=conservative,1,10000000000,0,1000,0,conservative,.*,0,0,0,0,0,"
        OR NOT q_scen MATCHES "\ntrade-through,0,execution.queue_model=trade_through,1,10000000000,0,1000,0,trade_through,.*,0,0,0,0,0,")
    message(FATAL_ERROR "queue_model scenarios CSV mismatch:\n${q_scen}")
endif()

# Existing reports and invalid inputs are refused before running.
execute_process(COMMAND "${PROGRAM}" compare --config "${script_cfg}" --assumptions "${assumptions}"
    --session "${s1}" --report "${work}/cmp-t1" RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "already exists")
    message(FATAL_ERROR "existing compare reports must be refused: ${result} ${error}")
endif()

foreach(args IN ITEMS "compare;--config;${script_cfg};--assumptions;${assumptions}"
                      "compare;--config;${script_cfg};--session;${s1}"
                      "compare;--assumptions;${assumptions};--session;${s1}")
    execute_process(COMMAND "${PROGRAM}" ${args} RESULT_VARIABLE result OUTPUT_QUIET ERROR_QUIET)
    if(NOT "${result}" STREQUAL "2")
        message(FATAL_ERROR "compare ${args} must exit 2, got ${result}")
    endif()
endforeach()

file(WRITE "${work}/bad-float.toml" "version = 1\n[[scenario]]\nname = \"x\"\nexecution.fee = 0.1\n")
execute_process(COMMAND "${PROGRAM}" compare --config "${script_cfg}" --assumptions "${work}/bad-float.toml"
    --session "${s1}" RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "write values as strings")
    message(FATAL_ERROR "float scenario values must be refused: ${result} ${error}")
endif()

file(WRITE "${work}/bad-base.toml" "version = 1\n[compare]\nbaseline = \"missing\"\n[[scenario]]\nname = \"x\"\n")
execute_process(COMMAND "${PROGRAM}" compare --config "${script_cfg}" --assumptions "${work}/bad-base.toml"
    --session "${s1}" RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "unknown scenario")
    message(FATAL_ERROR "unknown baseline must be refused: ${result} ${error}")
endif()

# Multi-strategy optimize -> compare using strategies.<id>.<key> overrides and STP scenarios.
set(ms_cfg "${work}/ms-portfolio.toml")
set(ms_search "${work}/ms-search.toml")
set(ms_assumptions "${work}/ms-assumptions.toml")
file(WRITE "${ms_cfg}"
    "version = 1\n[account]\nusdt = \"1000\"\n"
    "[execution]\nfee = \"0.1%\"\nmaker_fee = \"0.02%\"\nstp = \"cancel_taker\"\n"
    "quantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.02\"\nstale_after = \"5s\"\n"
    "[[strategies]]\nid = \"mr_fast\"\nusdt = \"400\"\ntype = \"mean_reversion\"\n"
    "window = \"3s\"\nentry_below = \"2%\"\ntake_profit = \"2%\"\nquantity = \"0.001\"\nbuy_budget = \"1\"\n"
    "[[strategies]]\nid = \"mr_slow\"\nusdt = \"500\"\ntype = \"mean_reversion_maker\"\n"
    "window = \"3s\"\nentry_below = \"5%\"\ntake_profit = \"2%\"\nquantity = \"0.001\"\nbuy_budget = \"1\"\n")
file(WRITE "${ms_search}"
    "version = 1\n[search]\nmin_round_trips = 1\nselection = \"best\"\n"
    "[[parameter]]\nkey = \"strategies.mr_fast.entry_below\"\nvalues = [\"1%\", \"5%\"]\n"
    "[[parameter]]\nkey = \"strategies.mr_fast.take_profit\"\nvalues = [\"1%\", \"10%\"]\n")
file(WRITE "${ms_assumptions}"
    "version = 1\n[compare]\nbaseline = \"cancel-taker\"\n"
    "[[scenario]]\nname = \"cancel-taker\"\nexecution.stp = \"cancel_taker\"\n"
    "[[scenario]]\nname = \"cancel-maker\"\nexecution.stp = \"cancel_maker\"\n")
execute_process(COMMAND "${PROGRAM}" optimize --config "${ms_cfg}" --search "${ms_search}"
    --train "${mr_market}" --report "${work}/ms-opt" RESULT_VARIABLE ms_r1 OUTPUT_QUIET ERROR_VARIABLE ms_e1)
execute_process(COMMAND "${PROGRAM}" compare --config "${work}/ms-opt-best.toml" --assumptions "${ms_assumptions}"
    --session "${mr_market}" --report "${work}/ms-opt" RESULT_VARIABLE ms_r2 OUTPUT_VARIABLE ms_out ERROR_VARIABLE ms_e2)
if(NOT "${ms_r1}" STREQUAL "0" OR NOT "${ms_r2}" STREQUAL "0" OR NOT ms_out MATCHES "2 strategies")
    message(FATAL_ERROR "multi-strategy optimize -> compare failed: ${ms_r1} (${ms_e1}) / ${ms_r2} (${ms_e2})\n${ms_out}")
endif()

# Non-BTC v5 XRPUSDT optimize -> compare chain, plus mixed-symbol session rejection.
set(xrp_mkt "${work}/xrp.csv")
set(xrp_cfg "${work}/xrp.toml")
file(WRITE "${xrp_mkt}"
    "tickforge,5,instruments=1\n"
    "instrument,0,BINANCE_SPOT,XRPUSDT,base=XRP,quote=USDT,price_decimals=4,quantity_decimals=2,quote_decimals=8,"
    "price_tick=1,quantity_step=10,min_qty=100,max_qty=0,market_step=0,max_market_qty=0,min_notional=500000000,market_min_notional=1\n"
    "snapshot,0,1,0,0,0,1,1,1,9999,500000,10001,500000\n"
    "snapshot,0,2,0,0,1000000000,2,1,1,9999,500000,10001,500000\n"
    "snapshot,0,3,0,0,2500000000,3,1,1,9999,500000,10001,500000\n"
    "snapshot,0,4,0,0,3000000000,4,1,1,9498,500000,9500,500000\n"
    "snapshot,0,5,0,0,3500000000,5,1,1,9700,500000,9702,500000\n"
    "end,5\n")
file(WRITE "${xrp_cfg}"
    "version = 1\ninstrument = \"XRPUSDT\"\n[account]\nquote = \"200\"\n"
    "[execution]\nfee = \"0.1%\"\nmax_order = \"50\"\nmax_position = \"50\"\nstale_after = \"5s\"\n"
    "[strategy]\ntype = \"mean_reversion\"\nwindow = \"3s\"\nentry_below = \"2%\"\ntake_profit = \"2%\"\n"
    "quantity = \"10\"\nbuy_budget = \"20\"\n")
execute_process(COMMAND "${PROGRAM}" optimize --config "${xrp_cfg}" --search "${mr_search}"
    --train "${xrp_mkt}" --report "${work}/xrp-opt" RESULT_VARIABLE xrp_r1 OUTPUT_VARIABLE xrp_o1 ERROR_VARIABLE xrp_e1)
execute_process(COMMAND "${PROGRAM}" compare --config "${work}/xrp-opt-best.toml" --assumptions "${assumptions}"
    --session "${xrp_mkt}" --report "${work}/xrp-opt" RESULT_VARIABLE xrp_r2 OUTPUT_VARIABLE xrp_o2 ERROR_VARIABLE xrp_e2)
if(NOT "${xrp_r1}" STREQUAL "0" OR NOT "${xrp_r2}" STREQUAL "0" OR NOT xrp_o1 MATCHES "\\+0.1808")
    message(FATAL_ERROR "XRPUSDT optimize -> compare failed: ${xrp_r1} (${xrp_e1}) / ${xrp_r2} (${xrp_e2})\n${xrp_o1}\n${xrp_o2}")
endif()
execute_process(COMMAND "${PROGRAM}" compare --config "${mr_cfg}" --assumptions "${assumptions}"
    --session "${mr_market}" --session "${xrp_mkt}" RESULT_VARIABLE mix_res OUTPUT_QUIET ERROR_VARIABLE mix_err)
if(NOT "${mix_res}" STREQUAL "1" OR NOT mix_err MATCHES "does not match")
    message(FATAL_ERROR "Mixing BTCUSDT and XRPUSDT sessions must fail: ${mix_res} ${mix_err}")
endif()

# Multi-instrument v5 cross_arb optimize -> compare workflow (BTCUSDT + ETHUSDT + ETHBTC).
get_filename_component(repo_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(tri_mkt "${work}/tri.csv")
set(tri_search "${work}/tri-search.toml")
file(WRITE "${tri_mkt}"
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
file(WRITE "${tri_search}"
    "version = 1\n[search]\nmin_round_trips = 1\nselection = \"best\"\n"
    "[[parameter]]\nkey = \"strategy.min_edge\"\nvalues = [\"0.05%\", \"5%\"]\n")
execute_process(COMMAND "${PROGRAM}" optimize --config "${repo_root}/examples/triangular-arb.toml"
    --search "${tri_search}" --train "${tri_mkt}" --report "${work}/tri-opt"
    RESULT_VARIABLE tri_r1 OUTPUT_VARIABLE tri_o1 ERROR_VARIABLE tri_e1)
execute_process(COMMAND "${PROGRAM}" compare --config "${work}/tri-opt-best.toml" --assumptions "${assumptions}"
    --session "${tri_mkt}" --report "${work}/tri-opt"
    RESULT_VARIABLE tri_r2 OUTPUT_VARIABLE tri_o2 ERROR_VARIABLE tri_e2)
if(NOT "${tri_r1}" STREQUAL "0" OR NOT "${tri_r2}" STREQUAL "0" OR NOT tri_o2 MATCHES "strategy cross_arb")
    message(FATAL_ERROR "Multi-instrument cross_arb optimize -> compare failed: ${tri_r1} (${tri_e1}) / ${tri_r2} (${tri_e2})\n${tri_o1}\n${tri_o2}")
endif()

# Multi-threaded optimize -> compare on a zero-toolchain Python strategy (.py -> runtimes/python.wasm),
# verifying thread-count determinism across 1 and 3 threads.
set(py_opt_search "${work}/py-search.toml")
file(WRITE "${py_opt_search}"
    "version = 1\n[search]\nmin_round_trips = 1\nselection = \"best\"\n"
    "[[parameter]]\nkey = \"strategy.buy_below\"\nvalues = [\"95.00\", \"100.00\"]\n"
    "[[parameter]]\nkey = \"strategy.sell_above\"\nvalues = [\"101.00\", \"102.00\"]\n")
execute_process(COMMAND "${PROGRAM}" optimize --config "${repo_root}/examples/python-strategy.toml"
    --search "${py_opt_search}" --train "${repo_root}/examples/threshold-market.csv"
    --threads 3 --report "${work}/py-opt"
    RESULT_VARIABLE py_r1 OUTPUT_VARIABLE py_o1 ERROR_VARIABLE py_e1)
if(NOT "${py_r1}" STREQUAL "0" OR NOT EXISTS "${work}/py-opt-best.toml")
    message(FATAL_ERROR "Python optimize failed: ${py_r1} (${py_e1})\n${py_o1}")
endif()
foreach(threads IN ITEMS 1 3)
    execute_process(COMMAND "${PROGRAM}" compare --config "${work}/py-opt-best.toml"
        --assumptions "${assumptions}" --session "${repo_root}/examples/threshold-market.csv"
        --threads ${threads} --report "${work}/py-cmp-t${threads}"
        RESULT_VARIABLE py_r2 OUTPUT_VARIABLE py_o2 ERROR_VARIABLE py_e2)
    if(NOT "${py_r2}" STREQUAL "0" OR NOT py_o2 MATCHES "strategy python")
        message(FATAL_ERROR "Python compare (${threads} threads) failed: ${py_r2} (${py_e2})\n${py_o2}")
    endif()
endforeach()
file(READ "${work}/py-cmp-t1-scenarios.csv" py_scen1)
file(READ "${work}/py-cmp-t3-scenarios.csv" py_scen3)
file(READ "${work}/py-cmp-t1-runs.csv" py_runs1)
file(READ "${work}/py-cmp-t3-runs.csv" py_runs3)
if(NOT py_scen1 STREQUAL py_scen3 OR NOT py_runs1 STREQUAL py_runs3)
    message(FATAL_ERROR "Python compare output differed across thread counts 1 vs 3")
endif()

file(REMOVE_RECURSE "${work}")
