cmake_minimum_required(VERSION 3.16)
project(gtasa_runtime C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

file(GLOB RECOMP_UNITS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/generated/unit_*.c")

add_library(gtasa_rt STATIC
    runtime/pe_loader.c
    runtime/x86_interp.c
    runtime/win32_shims.c
    runtime/d3d9_shim.c
    generated/dispatch.c
    ${RECOMP_UNITS}
)
target_include_directories(gtasa_rt PUBLIC runtime)
if(NOT EMSCRIPTEN)
    target_link_libraries(gtasa_rt PUBLIC m)
endif()

add_executable(test_runtime tests/test_runtime.c)
target_link_libraries(test_runtime PRIVATE gtasa_rt)

if(EMSCRIPTEN)
    target_compile_options(gtasa_rt PRIVATE -O2 -pthread -msimd128)
    target_compile_options(test_runtime PRIVATE -O2 -pthread -msimd128)
    target_link_options(test_runtime PRIVATE
        -pthread
        -sPROXY_TO_PTHREAD
        -msimd128
        -sMAXIMUM_MEMORY=4GB
        -sINITIAL_MEMORY=128MB
        -sALLOW_MEMORY_GROWTH=1
        -O2
    )
else()
    target_compile_options(gtasa_rt PRIVATE -O2 -Wall -Wextra)
    target_compile_options(test_runtime PRIVATE -O2 -Wall -Wextra)
    enable_testing()
    add_test(NAME runtime_tests COMMAND test_runtime)
endif()
