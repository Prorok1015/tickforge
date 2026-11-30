# What a live session looks like as plain data and phrases; the terminal dashboard and
# the browser render it. No terminal, file, or network access.
add_library(tickforge_live_view
    include/tickforge/live_view/live_view.hpp
    src/live_view.cpp
)
target_include_directories(tickforge_live_view PUBLIC include)
target_link_libraries(tickforge_live_view PUBLIC tickforge_scenario)
tickforge_enable_warnings(tickforge_live_view)
