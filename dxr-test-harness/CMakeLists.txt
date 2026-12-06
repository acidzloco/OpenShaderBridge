cmake_minimum_required(VERSION 3.20)
project(osb_dxr_test_harness LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra -Wpedantic -Wno-deprecated-declarations -Wno-unknown-pragmas -Wno-attributes")
    add_compile_options(-D_WIN32_WINNT=0x0A00)
endif()

# Use MinGW's built-in headers + Windows SDK libs
set(WINDOWS_SDK_LIB "C:/Program Files (x86)/Windows Kits/10/Lib/10.0.26100.0")

link_directories(
    ${WINDOWS_SDK_LIB}/um/x64
)

# Common libraries
set(DX12_LIBS d3d12 dxgi dxguid d3dcompiler)

# ==================== Find dxc.exe ====================
# Search PATH first, then Windows SDK paths
find_program(DXC_EXECUTABLE
    NAMES dxc.exe
    PATHS
        "$ENV{PATH}"
        "C:/Program Files (x86)/Windows Kits/10/bin"
    PATH_SUFFIXES "10.0.26100.0/x64" "10.0.22621.0/x64" "10.0.19041.0/x64" "x64"
    DOC "dxc.exe HLSL compiler"
)
if(NOT DXC_EXECUTABLE)
    message(FATAL_ERROR "dxc.exe not found. Install Windows SDK 10.0.19041.0 or later, or add dxc to PATH.")
endif()
message(STATUS "Found dxc: ${DXC_EXECUTABLE}")

# Copy dxc.exe and required DLLs to build directory to avoid path-with-spaces issues
# Get the directory containing dxc.exe
get_filename_component(DXC_DIR "${DXC_EXECUTABLE}" DIRECTORY)

add_custom_command(
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dxc.exe"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DXC_EXECUTABLE}" "${CMAKE_CURRENT_BINARY_DIR}/dxc.exe"
    COMMENT "Copying dxc.exe to build directory"
)
add_custom_command(
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dxcompiler.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DXC_DIR}/dxcompiler.dll" "${CMAKE_CURRENT_BINARY_DIR}/dxcompiler.dll"
    COMMENT "Copying dxcompiler.dll to build directory"
)
add_custom_command(
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dxil.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DXC_DIR}/dxil.dll" "${CMAKE_CURRENT_BINARY_DIR}/dxil.dll"
    COMMENT "Copying dxil.dll to build directory"
)
add_custom_target(copy_dxc_deps DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/dxc.exe" "${CMAKE_CURRENT_BINARY_DIR}/dxcompiler.dll" "${CMAKE_CURRENT_BINARY_DIR}/dxil.dll")

# Use local dxc.exe from build directory
set(DXC_EXECUTABLE_LOCAL "${CMAKE_CURRENT_BINARY_DIR}/dxc.exe")

# ==================== Compile shaders at build time ====================
# R1: dxr_triangle.hlsl -> lib_6_3
set(DXR_TRIANGLE_HLSL "${CMAKE_CURRENT_SOURCE_DIR}/shaders/dxr_triangle.hlsl")
set(DXR_TRIANGLE_DXIL "${CMAKE_CURRENT_BINARY_DIR}/shaders/dxr_triangle.dxil")

add_custom_command(
    OUTPUT ${DXR_TRIANGLE_DXIL}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
    COMMAND ${DXC_EXECUTABLE} -T lib_6_3 -E RayGen -E Miss -E CH -I "${CMAKE_CURRENT_SOURCE_DIR}/shaders" -Fo ${DXR_TRIANGLE_DXIL} ${DXR_TRIANGLE_HLSL}
    DEPENDS ${DXR_TRIANGLE_HLSL}
    COMMENT "Compiling dxr_triangle.hlsl to DXIL (lib_6_3)"
    VERBATIM
)
add_custom_target(dxr_triangle_dxil DEPENDS ${DXR_TRIANGLE_DXIL})

# ==================== R1: DXR Tier 1.0 Raytraced Triangle ====================
add_executable(osb_dxr_triangle
    src/dxr_triangle.cpp
)

target_link_libraries(osb_dxr_triangle ${DX12_LIBS})
target_compile_definitions(osb_dxr_triangle PRIVATE
    DXC_EXE_PATH="${DXC_EXECUTABLE_LOCAL}"
    DXR_TRIANGLE_DXIL_PATH="${DXR_TRIANGLE_DXIL}"
)
add_dependencies(osb_dxr_triangle dxr_triangle_dxil copy_dxc_deps)

# ==================== R2: Hardware Gate Probes ====================
add_executable(osb_dxr_gates
    src/dxr_gates.cpp
)

target_link_libraries(osb_dxr_gates ${DX12_LIBS})
target_compile_definitions(osb_dxr_gates PRIVATE
    DXC_EXE_PATH="${DXC_EXECUTABLE_LOCAL}"
)
add_dependencies(osb_dxr_gates copy_dxc_deps)