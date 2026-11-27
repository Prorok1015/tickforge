add_library(tickforge_strategy include/tickforge/strategy/strategy.hpp
    include/tickforge/strategy/rules.hpp src/rules.cpp
    include/tickforge/strategy/threshold.hpp src/threshold.cpp
    include/tickforge/strategy/threshold_maker.hpp src/threshold_maker.cpp
    include/tickforge/strategy/mean_reversion.hpp src/mean_reversion.cpp
    include/tickforge/strategy/mean_reversion_maker.hpp src/mean_reversion_maker.cpp
    include/tickforge/strategy/cross_arb.hpp src/cross_arb.cpp
    include/tickforge/strategy/lead_lag.hpp src/lead_lag.cpp)
target_include_directories(tickforge_strategy PUBLIC include)
target_link_libraries(tickforge_strategy PUBLIC tickforge_core tickforge_accounting)
tickforge_enable_warnings(tickforge_strategy)
