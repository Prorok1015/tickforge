enable_language(C)

if(WIN32)
    set(WAMR_BUILD_PLATFORM "windows")
elseif(APPLE)
    set(WAMR_BUILD_PLATFORM "darwin")
else()
    set(WAMR_BUILD_PLATFORM "linux")
endif()

set(WAMR_BUILD_INTERP 1)
set(WAMR_BUILD_FAST_INTERP 1)
set(WAMR_BUILD_AOT 0)
set(WAMR_BUILD_JIT 0)
set(WAMR_BUILD_FAST_JIT 0)
# No libc-builtin: it would link env.clock/clock_gettime (host time) and env.printf
# (host stdout) into strategy modules, breaking determinism and the sandbox. Modules
# import only the tf_* host API and tickforge's own deterministic WASI stubs.
set(WAMR_BUILD_LIBC_BUILTIN 0)
set(WAMR_BUILD_LIBC_WASI 0)
# Deterministic CPU budget: the interpreter counts executed instructions per call.
# Vendored WAMR 2.4.6 is upstream except one local patch in
# core/iwasm/interpreter/wasm_interp_fast.c (marked "tickforge patch"): its switch
# dispatch, used by MSVC, did not count instructions.
set(WAMR_BUILD_INSTRUCTION_METERING 1)
set(WAMR_BUILD_LIBC_UVWASI 0)
set(WAMR_BUILD_BULK_MEMORY 1)
set(WAMR_BUILD_REF_TYPES 1)
set(WAMR_BUILD_MULTI_MODULE 0)
set(WAMR_BUILD_MINI_LOADER 0)
set(WAMR_BUILD_GLOBAL_HEAP_POOL 0)
set(WAMR_BUILD_CUSTOM_NAME_SECTION 1)
set(WAMR_DISABLE_HW_BOUND_CHECK 1)
set(WAMR_DISABLE_STACK_HW_BOUND_CHECK 1)
set(WAMR_DISABLE_WRITE_GS_BASE 1)
set(WAMR_DISABLE_APP_ENTRY 1)

set(WAMR_ROOT_DIR "${CMAKE_CURRENT_LIST_DIR}")
include("${WAMR_ROOT_DIR}/build-scripts/runtime_lib.cmake")

add_library(wamr_vmlib STATIC ${WAMR_RUNTIME_LIB_SOURCE})

target_include_directories(wamr_vmlib
    PUBLIC
        "${WAMR_ROOT_DIR}/core/iwasm/include"
    PRIVATE
        "${WAMR_ROOT_DIR}/core"
        "${WAMR_ROOT_DIR}/core/iwasm/common"
        "${WAMR_ROOT_DIR}/core/iwasm/interpreter"
        "${WAMR_ROOT_DIR}/core/iwasm/libraries/libc-builtin"
        "${WAMR_ROOT_DIR}/core/shared/utils"
        "${WAMR_ROOT_DIR}/core/shared/mem-alloc"
        "${WAMR_ROOT_DIR}/core/shared/platform/include"
        "${WAMR_ROOT_DIR}/core/shared/platform/${WAMR_BUILD_PLATFORM}"
)

# Static linkage across all platforms (disables __declspec(dllimport) on MSVC consumers).
target_compile_definitions(wamr_vmlib
    PUBLIC
        WASM_RUNTIME_API_EXTERN=
    PRIVATE
        COMPILING_WASM_RUNTIME_API=1
)

if(MSVC)
    target_compile_options(wamr_vmlib PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:/W0>)
else()
    target_compile_options(wamr_vmlib PRIVATE
        $<$<COMPILE_LANGUAGE:C,CXX>:-w>
        $<$<AND:$<COMPILE_LANGUAGE:ASM>,$<NOT:$<PLATFORM_ID:Darwin>>>:-Wa,--noexecstack>
    )
endif()

if(WIN32)
    target_link_libraries(wamr_vmlib PRIVATE ws2_32)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(wamr_vmlib PRIVATE Threads::Threads m)
endif()
