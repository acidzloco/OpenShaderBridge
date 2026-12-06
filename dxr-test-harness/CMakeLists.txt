cmake_minimum_required(VERSION 3.20)
project(osb_dxr_test_harness LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra -Wpedantic -Wno-deprecated-declarations -Wno-unknown-pragmas -Wno-attributes")
    add_compile_options(-mwindows -D_WIN32_WINNT=0x0A00)
endif()

# Use MinGW's built-in headers (more compatible) + Windows SDK libs
# MinGW d3d12.h has full DXR surface
set(WINDOWS_SDK_LIB "C:/Program Files (x86)/Windows Kits/10/Lib/10.0.26100.0")

link_directories(
    ${WINDOWS_SDK_LIB}/um/x64
)

# Common libraries
set(DX12_LIBS d3d12 dxgi dxguid d3dcompiler)

# ==================== R1: DXR Tier 1.0 Raytraced Triangle ====================
add_executable(osb_dxr_triangle
    src/dxr_triangle.cpp
)

target_link_libraries(osb_dxr_triangle ${DX12_LIBS})

# ==================== R2: Hardware Gate Probes ====================
add_executable(osb_dxr_gates
    src/dxr_gates.cpp
)

target_link_libraries(osb_dxr_gates ${DX12_LIBS})

# ==================== Shader Compilation Targets ====================
# Shaders are precompiled with dxc.exe and placed in shaders/
# No runtime shader compilation in this harness.