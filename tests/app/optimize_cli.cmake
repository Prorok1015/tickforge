# Offline parameter search on a synthetic mean-reversion session: a 3 s warm-up, a dip
# to 95.00, and a bounce to 97.00. Grid: entry_below {1%, 5%} x take_profit {1%, 10%}.
# entry 1% / take profit 1% buys the dip and sells the bounce: +0.00180800 USDT, 1 round
# trip. entry 1% / take profit 10% never sells; marked at the last bid it shows more on
# paper (+0.00190500) but no round trip, so it is not eligible. entry 5% never buys.
set(work "${CMAKE_CURRENT_BINARY_DIR}/optimize-cli")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}")
set(market "${work}/market.csv")
set(config "${work}/base.toml")
set(search "${work}/search.toml")
file(WRITE "${market}" "tickforge,4,BINANCE_SPOT,BTCUSDT,price_scale=100,quantity_scale=100000000\nsnapshot,1,0,0,0,1,1,1,9999,100000000,10001,100000000\nsnapshot,2,0,0,1000000000,2,1,1,9999,100000000,10001,100000000\nsnapshot,3,0,0,2500000000,3,1,1,9999,100000000,10001,100000000\nsnapshot,4,0,0,3000000000,4,1,1,9498,100000000,9500,100000000\nsnapshot,5,0,0,3500000000,5,1,1,9700,100000000,9702,100000000\nend,5\n")
file(WRITE "${config}" "version = 1\n[account]\nusdt = \"1000\"\n[execution]\nfee = \"0.1%\"\nquantity_step = \"0.00001\"\nmax_order = \"0.01\"\nmax_position = \"0.01\"\nstale_after = \"5s\"\n[strategy]\ntype = \"mean_reversion\"\nwindow = \"3s\"\nentry_below = \"2%\"\ntake_profit = \"2%\"\nquantity = \"0.001\"\nbuy_budget = \"1\"\n")
file(WRITE "${search}" "version = 1\n[search]\nmin_round_trips = 1\nselection = \"best\"\n[[parameter]]\nkey = \"strategy.entry_below\"\nvalues = [\"1%\", \"5%\"]\n[[parameter]]\nkey = \"strategy.take_profit\"\nvalues = [\"1%\", \"10%\"]\n")

foreach(threads IN ITEMS 1 3)
    execute_process(COMMAND "${PROGRAM}" optimize --config "${config}" --search "${search}" --train "${market}"
        --test "${market}" --threads ${threads} --report "${work}/t${threads}"
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL "")
        message(FATAL_ERROR "optimize failed: ${result}\n${output}\n${error}")
    endif()
    foreach(expected IN ITEMS "4 candidates | selection best | at least 1 round trips on train"
            "   1    +0.0018     +0.0018     1   0.0000     +0.0018     1   0.0000  strategy.entry_below=1% strategy.take_profit=1%"
            "strategy.take_profit=10%  (too few round trips)"
            "Choice    | rank 1, chosen on training results only; test results above are its honest estimate")
        string(FIND "${output}" "${expected}" position)
        if(position EQUAL -1)
            message(FATAL_ERROR "optimize output missing: ${expected}\n${output}")
        endif()
    endforeach()
    file(READ "${work}/t${threads}-candidates.csv" table)
    file(READ "${work}/t${threads}-best.toml" best)
    if(NOT table MATCHES "^rank,candidate,eligible,score_quote_atoms,strategy.entry_below,strategy.take_profit,"
            OR NOT table MATCHES "\n1,0,1,180800,1%,1%,180800,1,0,19200,180800,1,0,19200\n"
            OR NOT table MATCHES "\n2,1,0,190500,1%,10%,190500,0,0,9500,190500,0,0,9500\n"
            OR NOT best MATCHES "# Values: strategy.entry_below=1%, strategy.take_profit=1%\n"
            OR NOT best MATCHES "entry_below = '1%'" OR NOT best MATCHES "take_profit = '1%'")
        message(FATAL_ERROR "optimize reports mismatch:\n${table}\n${best}")
    endif()
endforeach()
# The thread count changes nothing.
file(READ "${work}/t1-candidates.csv" serial)
file(READ "${work}/t3-candidates.csv" parallel)
if(NOT serial STREQUAL parallel)
    message(FATAL_ERROR "thread count changed the search:\n${serial}\n${parallel}")
endif()
# The written config runs as is and reproduces the chosen result.
execute_process(COMMAND "${PROGRAM}" strategy "${market}" --config "${work}/t1-best.toml"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
string(FIND "${output}" "realized=+0.00180800 USDT" position)
if(NOT "${result}" STREQUAL "0" OR position EQUAL -1)
    message(FATAL_ERROR "chosen config does not reproduce the result: ${result}\n${output}\n${error}")
endif()
# Existing reports are refused before any work; missing flags are usage errors.
execute_process(COMMAND "${PROGRAM}" optimize --config "${config}" --search "${search}" --train "${market}"
    --report "${work}/t1" RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "already exists")
    message(FATAL_ERROR "existing reports must be refused: ${result} ${error}")
endif()
foreach(arguments IN ITEMS "optimize;--config;${config};--search;${search}" "optimize;--config;${config};--train;${market}")
    execute_process(COMMAND "${PROGRAM}" ${arguments} RESULT_VARIABLE result OUTPUT_QUIET ERROR_QUIET)
    if(NOT "${result}" STREQUAL "2")
        message(FATAL_ERROR "optimize ${arguments} must be a usage error, got ${result}")
    endif()
endforeach()
file(WRITE "${work}/bad.toml" "version = 1\n[[parameter]]\nkey = \"strategy.entry_below\"\nvalues = [0.5]\n")
execute_process(COMMAND "${PROGRAM}" optimize --config "${config}" --search "${work}/bad.toml" --train "${market}"
    RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "1" OR NOT error MATCHES "write values as strings")
    message(FATAL_ERROR "float search values must be refused: ${result} ${error}")
endif()

# Shipped multi-strategy search example validates all 54 portfolio candidates cleanly.
get_filename_component(repo_root "${CMAKE_CURRENT_LIST_DIR}" DIRECTORY)
get_filename_component(repo_root "${repo_root}" DIRECTORY)
execute_process(COMMAND "${PROGRAM}" optimize
    --config "${repo_root}/examples/multi-strategy.toml"
    --search "${repo_root}/examples/search-multi-strategy.toml"
    --train "${market}" --threads 2
    RESULT_VARIABLE ms_res OUTPUT_VARIABLE ms_out ERROR_VARIABLE ms_err)
if(NOT "${ms_res}" STREQUAL "0" OR NOT ms_out MATCHES "54 candidates")
    message(FATAL_ERROR "examples/search-multi-strategy.toml failed: ${ms_res}\n${ms_out}\n${ms_err}")
endif()

file(REMOVE_RECURSE "${work}")
