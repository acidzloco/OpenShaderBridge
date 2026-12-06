cmake_minimum_required(VERSION 3.20)
project(osb_dxil_rewriter LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# MSVC treats the project's warnings as errors; fopen/fseek trip C4996 deprecation warnings.
# The code already uses the CRT safely (checked returns, sized buffers), so silence the
# deprecation rather than rewriting every stdio call for one compiler.
if(MSVC)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
endif()

# Output directories
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# dxil-rewriter library
add_library(osb_dxil_rewriter STATIC
    src/dxil_container.cpp
    src/dxc_validator.cpp
    src/wave_rewriter.cpp
)

target_include_directories(osb_dxil_rewriter PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# Strict warnings (must be after add_library)
if(MSVC)
    target_compile_options(osb_dxil_rewriter PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(osb_dxil_rewriter PRIVATE -Wall -Wextra -Wpedantic -Werror -Wno-deprecated-declarations)
endif()

# dxil-rewriter CLI tool
add_executable(osb_dxil_rewriter_cli
    src/main.cpp
)
target_link_libraries(osb_dxil_rewriter_cli PRIVATE osb_dxil_rewriter)

# Test: no-op validator round-trip
add_executable(osb_test_validator_roundtrip
    test/validator_roundtrip.cpp
)
target_link_libraries(osb_test_validator_roundtrip PRIVATE osb_dxil_rewriter)

# Test: deny-list gate
add_executable(osb_test_deny_list
    test/deny_list.cpp
)
target_link_libraries(osb_test_deny_list PRIVATE osb_dxil_rewriter)

# Test: wave rewrite proof
add_executable(osb_test_wave_rewrite
    test/wave_rewrite.cpp
)
target_link_libraries(osb_test_wave_rewrite PRIVATE osb_dxil_rewriter)

# Test: ParseDxValVer unit test (zero DXC dependency)
add_executable(osb_test_valver
    test/test_valver.cpp
)
target_link_libraries(osb_test_valver PRIVATE osb_dxil_rewriter)


# Enable testing
enable_testing()
add_test(NAME validator_roundtrip COMMAND osb_test_validator_roundtrip)
add_test(NAME deny_list COMMAND osb_test_deny_list)
add_test(NAME wave_rewrite COMMAND osb_test_wave_rewrite)