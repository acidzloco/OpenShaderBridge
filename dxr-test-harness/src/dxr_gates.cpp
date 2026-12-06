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

using Microsoft::WRL::ComPtr;

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "d3dcompiler.lib")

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
        // Write temp HLSL to current directory (avoids cmd.exe quoting issues with temp path)
        char tmpPath[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, tmpPath);
        strcat(tmpPath, "\\probe.hlsl");
        FILE* f = fopen(tmpPath, "w");
        fputs(hlsl, f);
        fclose(f);

        // Compile with dxc.exe
        char cmd[2048];
        char dxilPath[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, dxilPath);
        strcat(dxilPath, "\\probe.dxil");
        char cwd[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, cwd);
        // Use full path to local dxc.exe copy
        snprintf(cmd, sizeof(cmd), "\"%s\\dxc.exe\" -T %s -E main -I C:/ai/OpenShaderBridge/dxr-test-harness/shaders -Fo %s %s", cwd, target, dxilPath, tmpPath);
        if (system(cmd) != 0) {
            return E_FAIL;
        }

        auto dxil = ReadFile(dxilPath);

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

    if (SUCCEEDED(hr_control) && FAILED(hr_test)) {
        printf("-> RayQuery REJECTED as expected on Tier 1.0\n");
    } else if (SUCCEEDED(hr_test)) {
        printf("-> RayQuery ACCEPTED (unexpected on Tier 1.0!)\n");
    } else {
        printf("-> Control failed - cannot attribute result\n");
    }

    // =====================================================================
    // R2b: cs_6_6 + [WaveSize(64)] probe (compute shaders)
    // =====================================================================
    printf("\n--- R2b: cs_6_6 + [WaveSize(64)] (compute) ---\n");

    // Control: lib_6_6 compute WITHOUT [WaveSize(64)]
    const char* control_lib_hlsl = "RWStructuredBuffer<uint> g_output : register(u0);\n"
                                   "[shader(\"compute\")] [numthreads(1,1,1)] void main() { g_output[0] = 42; }";

    // Test: lib_6_6 compute WITH [WaveSize(64)]
    const char* wavesize64_lib_hlsl = "RWStructuredBuffer<uint> g_output : register(u0);\n"
                                      "[shader(\"compute\")] [WaveSize(64)] [numthreads(1,1,1)] void main() { g_output[0] = 42; }";

    auto compileLibComputeAndTest = [&](const char* hlsl, const char* label, const char* target) -> HRESULT {
        char tmpPath[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, tmpPath);
        strcat(tmpPath, "\\probe_lib.hlsl");
        FILE* f = fopen(tmpPath, "w");
        fputs(hlsl, f);
        fclose(f);

        char cmd[2048];
        char dxilPath[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, dxilPath);
        strcat(dxilPath, "\\probe_lib.dxil");
        char cwd[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, cwd);
        // Use cs_6_6 target instead of lib_6_6 for compute shaders
        snprintf(cmd, sizeof(cmd), "\"%s\\dxc.exe\" -T cs_6_6 -E main -I C:/ai/OpenShaderBridge/dxr-test-harness/shaders -Fo %s %s", cwd, dxilPath, tmpPath);
        if (system(cmd) != 0) {
            return E_FAIL;
        }

        auto dxil = ReadFile(dxilPath);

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

    if (SUCCEEDED(hr_lib_control) && FAILED(hr_lib_test)) {
        printf("-> [WaveSize(64)] REJECTED as expected on Pascal\n");
    } else if (SUCCEEDED(hr_lib_test)) {
        printf("-> [WaveSize(64)] ACCEPTED (unexpected!)\n");
    } else {
        printf("-> Control failed - cannot attribute result\n");
    }
    printf("(Note: tested via cs_6_6 target which supports compute shaders)\n");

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

    // First test: compile-time rejection
    auto testRTCompile = [&](const char* hlsl, const char* label, bool expectFail) -> bool {
        char tmpPath[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, tmpPath);
        strcat(tmpPath, "\\probe_rt.hlsl");
        FILE* f = fopen(tmpPath, "w");
        fputs(hlsl, f);
        fclose(f);

        char cmd[2048];
        char dxilPath[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, dxilPath);
        strcat(dxilPath, "\\probe_rt.dxil");
        char cwd[MAX_PATH];
        GetCurrentDirectoryA(MAX_PATH, cwd);
        snprintf(cmd, sizeof(cmd), "\"%s\\dxc.exe\" -T lib_6_6 -E RayGen -E Miss -E CH -I C:/ai/OpenShaderBridge/dxr-test-harness/shaders -Fo %s %s", cwd, dxilPath, tmpPath);
        int result = system(cmd);
        bool failed = (result != 0);
        if (expectFail && failed) {
            printf("%-50s  COMPILE_REJECTED (expected)\n", label);
            return true;
        } else if (!expectFail && !failed) {
            printf("%-50s  COMPILE_OK\n", label);
            return true;
        } else {
            printf("%-50s  COMPILE_UNEXPECTED (result=%d)\n", label, result);
            return false;
        }
    };

    bool control_ok = testRTCompile(control_rt_hlsl, "R2c CONTROL (lib_6_6 no WaveSize)", false);
    bool test_failed = testRTCompile(wavesize64_rt_hlsl, "R2c TEST   (lib_6_6 + [WaveSize(64)] raygen)", true);

    if (control_ok && test_failed) {
        printf("-> [WaveSize(64)] on raygen REJECTED at COMPILE TIME (not even a valid HLSL construct)\n");
    } else if (!control_ok) {
        printf("-> Control failed - cannot attribute result\n");
    } else {
        printf("-> Unexpected: [WaveSize(64)] on raygen was accepted at compile time\n");
    }

    printf("\n=== R2 COMPLETE ===\n");
    return 0;
}