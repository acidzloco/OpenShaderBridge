cmake_minimum_required(VERSION 3.20)
project(osb_syscall_stubs LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(osb_syscall_stubs STATIC
    src/os_bridge.cpp
)

target_include_directories(osb_syscall_stubs PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# Strict warnings
if(MSVC)
    target_compile_options(osb_syscall_stubs PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(osb_syscall_stubs PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

# Unit test executable
add_executable(osb_test_layout
    test/layout_test.cpp
)
target_link_libraries(osb_test_layout PRIVATE osb_syscall_stubs)

# Negative test - deliberately broken ABI layout, should FAIL to compile
# EXCLUDE_FROM_ALL prevents it from building by default; build manually to verify static_assert triggers
add_executable(osb_test_layout_break
    test/layout_break_test.cpp
)
target_link_libraries(osb_test_layout_break PRIVATE osb_syscall_stubs)
set_target_properties(osb_test_layout_break PROPERTIES EXCLUDE_FROM_ALL TRUE)

# Enable testing
enable_testing()
add_test(NAME layout_test COMMAND osb_test_layout)
# layout_test_break is excluded from default build; run manually to verify compile-time failure
# add_test(NAME layout_test_break COMMAND osb_test_layout_break)
# set_tests_properties(layout_test_break PROPERTIES WILL_FAIL TRUE)