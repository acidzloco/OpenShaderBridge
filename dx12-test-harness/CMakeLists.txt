cmake_minimum_required(VERSION 3.20)
project(osb_dx12_test_harness LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Windows SDK libraries on MinGW use different names
# d3d12 -> d3d12, dxgi -> dxgi, d3dcompiler -> d3dcompiler
# On MinGW-w64 these are typically available as -ld3d12 -ldxgi -ld3dcompiler
set(WIN_SDK_LIBS "d3d12" "dxgi" "d3dcompiler" "uuid" "ole32" "oleaut32")

# Include syscall-stubs
add_subdirectory(${CMAKE_SOURCE_DIR}/../syscall-stubs syscall-stubs-build)

add_executable(osb_dx12_test_harness
    src/main.cpp
    src/harness.cpp
)

target_include_directories(osb_dx12_test_harness PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/../syscall-stubs/include
)

target_link_libraries(osb_dx12_test_harness PRIVATE
    osb_syscall_stubs
    ${WIN_SDK_LIBS}
)

# Strict warnings
if(MSVC)
    target_compile_options(osb_dx12_test_harness PRIVATE
        /W4 /WX /permissive-
        /D_SILENCE_STDEXT_ARR_ITERS_DEPRECATION_WARNING
    )
else()
    target_compile_options(osb_dx12_test_harness PRIVATE
        -Wall -Wextra -Wpedantic -Werror
    )
endif()

# DirectXMath requires these
target_compile_definitions(osb_dx12_test_harness PRIVATE
    _XM_NO_INTRINSICS_=0
    NOMINMAX
)

# Output directory
set_target_properties(osb_dx12_test_harness PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

# Install not needed for test harness