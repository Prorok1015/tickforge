add_subdirectory(tomlplusplus)
if(NOT EMSCRIPTEN)
    add_subdirectory(wamr)
endif()
