// R2: Hardware Gate Probes on GTX 1080 Ti
// Measures exact HRESULTs for Tier 1.1 features

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdint>
#include <vector>
#include <string>
#include <fstream>
#include <cstdlib>
#include <windows.h>

using Microsoft::WRL::ComPtr;

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "d3dcompiler.lib")

#ifndef DXC_EXE_PATH
#define DXC_EXE_PATH "dxc.exe"
#endif

inline void PrintHR(const char* label, HRESULT hr) {
    printf("%-50s 0x%08lx  %s\n", label, (unsigned long)hr, SUCCEEDED(hr) ? "S_OK" : "FAILED");
}

std::vector<uint8_t> ReadFile(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) { printf("FAIL: Cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> data(size);
    fread(data.data(), 1, size, f);
    fclose(f);
    return data;
}

bool CompileHLSL(const char* hlsl, const char* target, const char* entry, const char* includeDir,
                 const char* outputPath, const char* dxcPath, char* tempHlslPath, char* tempDxilPath) {
    // Write temp HLSL to temp directory
    char tmpDir[MAX_PATH];
    if (GetTempPathA(MAX_PATH, tmpDir) == 0) {
        strcpy(tmpDir, ".");
    }

    char hlslFile[MAX_PATH];
    GetTempFileNameA(tmpDir, "osb", 0, hlslFile);

    strcpy(tempHlslPath, hlslFile);

    FILE* f = fopen(hlslFile, "w");
    if (!f) return false;
    fputs(hlsl, f);
    fclose(f);

    // Determine output file for dxc
    char dxilFile[MAX_PATH];
    bool useTempDxil = false;
    if (outputPath && outputPath[0]) {
        strcpy(dxilFile, outputPath);
        strcpy(tempDxilPath, outputPath);
    } else {
        GetTempFileNameA(tmpDir, "osb", 0, dxilFile);
        char* dot = strrchr(dxilFile, '.');
        if (dot) strcpy(dot, ".dxil");
        strcpy(tempDxilPath, dxilFile);
        useTempDxil = true;
    }

    // Build command line - must include executable name when lpApplicationName is NULL
    char cmdline[4096];
    snprintf(cmdline, sizeof(cmdline), "\"%s\" -T %s -E %s -I \"%s\" -Fo \"%s\" \"%s\"",
             dxcPath, target, entry, includeDir, dxilFile, hlslFile);

    STARTUPINFOA si = { 0 };
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = { 0 };
    BOOL ok = CreateProcessA(
        NULL,           // lpApplicationName (use command line)
        cmdline,        // lpCommandLine (full command including executable)
        NULL,           // lpProcessAttributes
        NULL,           // lpThreadAttributes
        FALSE,          // bInheritHandles
        0,              // dwCreationFlags
        NULL,           // lpEnvironment
        NULL,           // lpCurrentDirectory (use current process dir)
        &si,
        &pi
    );

    if (!ok) {
        DeleteFileA(hlslFile);
        if (useTempDxil) DeleteFileA(dxilFile);
        return false;
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exitCode = 0;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    // Clean up temp hlsl file
    DeleteFileA(hlslFile);

    // NOTE: Do NOT delete temp dxil file here - caller needs to read it
    // Caller is responsible for cleanup via tempDxilPath

    return (exitCode == 0);
}

int main() {
    printf("=== OpenShaderBridge dxr-test-harness R2: Hardware Gate Probes ===\n");

    // Device
    ComPtr<IDXGIFactory6> factory;
    CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device5> device5;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &adapter)); ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device5)))) break;
        adapter.Reset();
    }
    if (!device5) { printf("FAIL: No device\n"); return 1; }

    D3D12_FEATURE_DATA_D3D12_OPTIONS5 opts5{};
    device5->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opts5, sizeof(opts5));
    printf("RaytracingTier: %u\n", (unsigned)opts5.RaytracingTier);

    // Use CMake-provided DXC_EXE_PATH (absolute path to build-dir or SDK dxc.exe)
    // Allow OSB_DXC_PATH env override for flexibility
    char dxcPath[MAX_PATH];
    const char* dxcEnv = getenv("OSB_DXC_PATH");
#ifndef DXC_EXE_PATH
#define DXC_EXE_PATH "dxc.exe"
#endif
    if (dxcEnv && dxcEnv[0]) {
        strncpy(dxcPath, dxcEnv, MAX_PATH - 1);
        dxcPath[MAX_PATH - 1] = '\0';
    } else {
        strncpy(dxcPath, DXC_EXE_PATH, MAX_PATH - 1);
        dxcPath[MAX_PATH - 1] = '\0';
    }

    char tempHlslPath[MAX_PATH];
    char tempDxilPath[MAX_PATH];
    char includeDir[MAX_PATH];
    const char* includeEnv = getenv("OSB_INCLUDE_DIR");
    if (includeEnv && includeEnv[0]) {
        strncpy(includeDir, includeEnv, MAX_PATH - 1);
        includeDir[MAX_PATH - 1] = '\0';
    } else {
        // Default to build-dir/shaders (where CMake puts compiled shaders)
        GetCurrentDirectoryA(MAX_PATH, includeDir);
        strcat(includeDir, "\\shaders");
    }

    bool allPassed = true;

    // =====================================================================
    // R2a: RayQuery probe (cs_6_5)
    // =====================================================================
    printf("\n--- R2a: RayQuery (cs_6_5) ---\n");

    // Control: cs_6_5 WITHOUT RayQuery (basic compute)
    const char* control_cs_hlsl = "RWStructuredBuffer<uint> g_output : register(u0);\n"
                                  "[numthreads(1,1,1)] void main() { g_output[0] = 42; }";

    // Test: cs_6_5 WITH RayQuery
    const char* rayquery_cs_hlsl = "RaytracingAccelerationStructure scene : register(t0);\n"
                                   "RWStructuredBuffer<uint> g_output : register(u0);\n"
                                   "[numthreads(1,1,1)] void main() {\n"
                                   "    RayQuery<0> ray;\n"
                                   "    RayDesc desc;\n"
                                   "    desc.Origin = float3(0,0,0);\n"
                                   "    desc.Direction = float3(0,0,1);\n"
                                   "    desc.TMin = 0.0f;\n"
                                   "    desc.TMax = 10.0f;\n"
                                   "    ray.TraceRayInline(scene, 0xFF, 0, desc);\n"
                                   "    g_output[0] = ray.CommittedStatus();\n"
                                   "}";

    auto compileAndTest = [&](const char* hlsl, const char* label, const char* target) -> HRESULT {
        if (!CompileHLSL(hlsl, target, "main", includeDir, nullptr, dxcPath, tempHlslPath, tempDxilPath)) {
            printf("Compile failed for %s\n", label);
            return E_FAIL;
        }

        auto dxil = ReadFile(tempDxilPath);
        DeleteFileA(tempDxilPath);

        // Root signature: [0] Root SRV, [1] UAV
        D3D12_ROOT_PARAMETER rp[2] = {};
        rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        rp[0].Descriptor.ShaderRegister = 0;
        rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        rp[1].Descriptor.ShaderRegister = 0;
        rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = 2;
        rsDesc.pParameters = rp;

        ComPtr<ID3DBlob> rsBlob, err;
        D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &err);
        ComPtr<ID3D12RootSignature> rootSig;
        device5->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&rootSig));

        // PSO
        D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
        psoDesc.pRootSignature = rootSig.Get();
        psoDesc.CS = { dxil.data(), dxil.size() };

        ComPtr<ID3D12PipelineState> pso;
        HRESULT hr = device5->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&pso));
        PrintHR(label, hr);
        return hr;
    };

    HRESULT hr_control = compileAndTest(control_cs_hlsl, "R2a CONTROL (cs_6_5 no RayQuery)", "cs_6_5");
    HRESULT hr_test = compileAndTest(rayquery_cs_hlsl, "R2a TEST   (cs_6_5 + RayQuery)", "cs_6_5");

    bool r2a_passed = false;
    if (SUCCEEDED(hr_control) && FAILED(hr_test)) {
        printf("-> RayQuery REJECTED as expected on Tier 1.0\n");
        r2a_passed = true;
    } else if (SUCCEEDED(hr_test)) {
        printf("-> RayQuery ACCEPTED (unexpected on Tier 1.0!)\n");
    } else {
        printf("-> Control failed - cannot attribute result\n");
    }
    allPassed = allPassed && r2a_passed;

    // =====================================================================
    // R2b: cs_6_6 + [WaveSize(64)] probe (compute shaders)
    // =====================================================================
    printf("\n--- R2b: cs_6_6 + [WaveSize(64)] (compute) ---\n");

    // Control: cs_6_6 compute WITHOUT [WaveSize(64)]
    const char* control_lib_hlsl = "RWStructuredBuffer<uint> g_output : register(u0);\n"
                                   "[shader(\"compute\")] [numthreads(1,1,1)] void main() { g_output[0] = 42; }";

    // Test: cs_6_6 compute WITH [WaveSize(64)]
    const char* wavesize64_lib_hlsl = "RWStructuredBuffer<uint> g_output : register(u0);\n"
                                      "[shader(\"compute\")] [WaveSize(64)] [numthreads(1,1,1)] void main() { g_output[0] = 42; }";

    auto compileLibComputeAndTest = [&](const char* hlsl, const char* label, const char* target) -> HRESULT {
        if (!CompileHLSL(hlsl, target, "main", includeDir, nullptr, dxcPath, tempHlslPath, tempDxilPath)) {
            printf("Compile failed for %s\n", label);
            return E_FAIL;
        }

        auto dxil = ReadFile(tempDxilPath);
        DeleteFileA(tempDxilPath);

        // Root signature: [0] UAV
        D3D12_ROOT_PARAMETER rp[1] = {};
        rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        rp[0].Descriptor.ShaderRegister = 0;
        rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = 1;
        rsDesc.pParameters = rp;

        ComPtr<ID3DBlob> rsBlob, err;
        D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &err);
        ComPtr<ID3D12RootSignature> rootSig;
        device5->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), IID_PPV_ARGS(&rootSig));

        // PSO
        D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
        psoDesc.pRootSignature = rootSig.Get();
        psoDesc.CS = { dxil.data(), dxil.size() };

        ComPtr<ID3D12PipelineState> pso;
        HRESULT hr = device5->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&pso));
        PrintHR(label, hr);
        return hr;
    };

    HRESULT hr_lib_control = compileLibComputeAndTest(control_lib_hlsl, "R2b CONTROL (cs_6_6 no WaveSize)", "cs_6_6");
    HRESULT hr_lib_test = compileLibComputeAndTest(wavesize64_lib_hlsl, "R2b TEST   (cs_6_6 + [WaveSize(64)])", "cs_6_6");

    bool r2b_passed = false;
    if (SUCCEEDED(hr_lib_control) && FAILED(hr_lib_test)) {
        printf("-> [WaveSize(64)] REJECTED as expected on Pascal\n");
        r2b_passed = true;
    } else if (SUCCEEDED(hr_lib_test)) {
        printf("-> [WaveSize(64)] ACCEPTED (unexpected!)\n");
    } else {
        printf("-> Control failed - cannot attribute result\n");
    }
    allPassed = allPassed && r2b_passed;

    // =====================================================================
    // R2c: lib_6_6 + [WaveSize(64)] on raygen (full RT pipeline)
    // =====================================================================
    printf("\n--- R2c: lib_6_6 + [WaveSize(64)] on raygen (RT pipeline) ---\n");

    // Control: lib_6_6 RT pipeline WITHOUT [WaveSize(64)]
    const char* control_rt_hlsl = "RaytracingAccelerationStructure g_scene : register(t0);\n"
                                  "RWTexture2D<float4> g_output : register(u0);\n"
                                  "struct Payload { float4 color; };\n"
                                  "[shader(\"raygeneration\")] void RayGen() {\n"
                                  "    uint2 p = DispatchRaysIndex().xy;\n"
                                  "    Payload pl; pl.color = float4(0,0,0,1);\n"
                                  "    g_output[p] = pl.color;\n"
                                  "}\n"
                                  "[shader(\"miss\")] void Miss(inout Payload p) { p.color = float4(0,0,0,1); }\n"
                                  "[shader(\"closesthit\")] void CH(inout Payload p, in BuiltInTriangleIntersectionAttributes a) { p.color = float4(1,1,1,1); }";

    // Test: lib_6_6 RT pipeline WITH [WaveSize(64)] on RayGen
    // Note: WaveSize is only allowed on compute/node shaders, NOT on raygen
    const char* wavesize64_rt_hlsl = "RaytracingAccelerationStructure g_scene : register(t0);\n"
                                     "RWTexture2D<float4> g_output : register(u0);\n"
                                     "struct Payload { float4 color; };\n"
                                     "[shader(\"raygeneration\")] [WaveSize(64)] void RayGen() {\n"
                                     "    uint2 p = DispatchRaysIndex().xy;\n"
                                     "    Payload pl; pl.color = float4(0,0,0,1);\n"
                                     "    g_output[p] = pl.color;\n"
                                     "}\n"
                                     "[shader(\"miss\")] void Miss(inout Payload p) { p.color = float4(0,0,0,1); }\n"
                                     "[shader(\"closesthit\")] void CH(inout Payload p, in BuiltInTriangleIntersectionAttributes a) { p.color = float4(1,1,1,1); }";

    // Compile-time rejection test
    auto testRTCompile = [&](const char* hlsl, const char* label, bool expectFail) -> bool {
        char localHlslPath[MAX_PATH];
        char localDxilPath[MAX_PATH];
        bool success = CompileHLSL(hlsl, "lib_6_6", "RayGen", includeDir, nullptr, dxcPath, localHlslPath, localDxilPath);
        // CompileHLSL returns true on success (exit code 0)
        bool failed = !success;
        if (expectFail && failed) {
            printf("%-50s  COMPILE_REJECTED (expected)\n", label);
            return true;
        } else if (!expectFail && !failed) {
            printf("%-50s  COMPILE_OK\n", label);
            return true;
        } else {
            printf("%-50s  COMPILE_UNEXPECTED (compile_succeeded=%d)\n", label, success);
            return false;
        }
    };

    bool control_ok = testRTCompile(control_rt_hlsl, "R2c CONTROL (lib_6_6 no WaveSize)", false);
    bool test_failed = testRTCompile(wavesize64_rt_hlsl, "R2c TEST   (lib_6_6 + [WaveSize(64)] raygen)", true);

    bool r2c_passed = false;
    if (control_ok && test_failed) {
        printf("-> [WaveSize(64)] on raygen REJECTED at COMPILE TIME (not even a valid HLSL construct)\n");
        r2c_passed = true;
    } else if (!control_ok) {
        printf("-> Control failed - cannot attribute result\n");
    } else {
        printf("-> Unexpected: [WaveSize(64)] on raygen was accepted at compile time\n");
    }
    allPassed = allPassed && r2c_passed;

    printf("\n=== R2 COMPLETE ===\n");
    return allPassed ? 0 : 1;
}