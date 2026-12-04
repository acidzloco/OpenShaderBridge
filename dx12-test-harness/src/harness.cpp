#include "harness.hpp"
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <iostream>
#include <cassert>
#include <cmath>
#include <DirectXMath.h>

using namespace DirectX;

namespace osb {

// Manual d3dx12 replacements for MinGW compatibility
static D3D12_HEAP_PROPERTIES MakeHeapProperties(D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES props = {};
    props.Type = type;
    props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    props.CreationNodeMask = 1;
    props.VisibleNodeMask = 1;
    return props;
}

inline D3D12_RESOURCE_BARRIER MakeTransitionBarrier(
    ID3D12Resource* resource,
    D3D12_RESOURCE_STATES state_before,
    D3D12_RESOURCE_STATES state_after,
    UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = resource;
    barrier.Transition.StateBefore = state_before;
    barrier.Transition.StateAfter = state_after;
    barrier.Transition.Subresource = subresource;
    return barrier;
}

inline D3D12_TEXTURE_COPY_LOCATION MakeTextureCopyLocation(
    ID3D12Resource* resource,
    UINT subresource = 0) {
    D3D12_TEXTURE_COPY_LOCATION location = {};
    location.pResource = resource;
    location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    location.SubresourceIndex = subresource;
    return location;
}

inline D3D12_TEXTURE_COPY_LOCATION MakeBufferCopyLocation(
    ID3D12Resource* resource,
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint) {
    D3D12_TEXTURE_COPY_LOCATION location = {};
    location.pResource = resource;
    location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    location.PlacedFootprint = footprint;
    return location;
}

// Embedded HLSL shaders (vs_5_1 / ps_5_1) - Pascal compatible
static const char* kVertexShaderHLSL = R"(
cbuffer FrameConstants : register(b0) {
    float4x4 ViewProj;        // 64 bytes
    float3   CameraPos;       // 12 bytes
    float    TimeSeconds;     // 4 bytes (packs into same register)
    float3   SunDir;          // 12 bytes (next register)
    uint     FrameIndex;      // 4 bytes
    uint     Flags;           // 4 bytes
    uint     _pad0[2];        // 8 bytes padding to 16-byte boundary
};

struct VSInput {
    float3 Pos : POSITION;
    float3 Normal : NORMAL;
};

struct VSOutput {
    float4 Pos : SV_Position;
    float3 WorldPos : TEXCOORD0;
    float3 Normal : TEXCOORD1;
};

VSOutput VSMain(VSInput input) {
    VSOutput output;
    float4 worldPos = float4(input.Pos, 1.0f);
    output.Pos = mul(worldPos, ViewProj);
    output.WorldPos = worldPos.xyz;
    output.Normal = input.Normal;
    return output;
}
)";

static const char* kPixelShaderHLSL = R"(
cbuffer FrameConstants : register(b0) {
    float4x4 ViewProj;
    float3   CameraPos;
    float    TimeSeconds;
    float3   SunDir;
    uint     FrameIndex;
    uint     Flags;
    uint     _pad0[2];
};

struct PSInput {
    float4 Pos : SV_Position;
    float3 WorldPos : TEXCOORD0;
    float3 Normal : TEXCOORD1;
};

float4 PSMain(PSInput input) : SV_Target {
    float3 normal = normalize(input.Normal);
    float3 lightDir = normalize(-SunDir);
    float3 viewDir = normalize(CameraPos - input.WorldPos);

    // Diffuse
    float NdotL = max(dot(normal, lightDir), 0.0f);
    float3 diffuse = float3(1.0f, 0.8f, 0.6f) * NdotL;

    // Specular (Blinn-Phong)
    float3 halfDir = normalize(lightDir + viewDir);
    float spec = pow(max(dot(normal, halfDir), 0.0f), 32.0f);
    float3 specular = float3(1.0f, 1.0f, 1.0f) * spec * 0.5f;

    // Time-based animation
    float3 color = diffuse + specular + 0.1f * sin(TimeSeconds);

    return float4(saturate(color), 1.0f);
}
)";

Dx12TestHarness::Dx12TestHarness(Config config) : config_(config) {}

Dx12TestHarness::~Dx12TestHarness() {
    std::cout << "  [Destructor] Start\n" << std::flush;
    WaitForGpu();
    std::cout << "  [Destructor] WaitForGpu done\n" << std::flush;
    if (constant_buffer_mapped_) {
        constant_buffer_->Unmap(0, nullptr);
        std::cout << "  [Destructor] Unmap done\n" << std::flush;
    }
    if (fence_event_) {
        CloseHandle(fence_event_);
        std::cout << "  [Destructor] CloseHandle done\n" << std::flush;
    }
    if (renderdoc_dll_) {
        FreeLibrary(renderdoc_dll_);
        std::cout << "  [Destructor] FreeLibrary done\n" << std::flush;
    }

    // Explicitly reset COM pointers in reverse order of creation
    std::cout << "  [Destructor] Resetting COM pointers...\n" << std::flush;
    vertex_buffer_upload_.Reset();
    std::cout << "  [Destructor] vertex_buffer_upload_ done\n" << std::flush;
    vertex_buffer_.Reset();
    std::cout << "  [Destructor] vertex_buffer_ done\n" << std::flush;
    readback_buffer_.Reset();
    std::cout << "  [Destructor] readback_buffer_ done\n" << std::flush;
    rtv_heap_.Reset();
    std::cout << "  [Destructor] rtv_heap_ done\n" << std::flush;
    render_target_.Reset();
    std::cout << "  [Destructor] render_target_ done\n" << std::flush;
    constant_buffer_.Reset();
    std::cout << "  [Destructor] constant_buffer_ done\n" << std::flush;
    pipeline_state_.Reset();
    std::cout << "  [Destructor] pipeline_state_ done\n" << std::flush;
    root_signature_.Reset();
    std::cout << "  [Destructor] root_signature_ done\n" << std::flush;
    ps_bytecode_.Reset();
    std::cout << "  [Destructor] ps_bytecode_ done\n" << std::flush;
    vs_bytecode_.Reset();
    std::cout << "  [Destructor] vs_bytecode_ done\n" << std::flush;
    command_list_.Reset();
    std::cout << "  [Destructor] command_list_ done\n" << std::flush;
    command_allocator_.Reset();
    std::cout << "  [Destructor] command_allocator_ done\n" << std::flush;
    fence_.Reset();
    std::cout << "  [Destructor] fence_ done\n" << std::flush;
    command_queue_.Reset();
    std::cout << "  [Destructor] command_queue_ done\n" << std::flush;
    device_.Reset();
    std::cout << "  [Destructor] device_ done\n" << std::flush;

    std::cout << "  [Destructor] End\n" << std::flush;
}

HRESULT Dx12TestHarness::Initialize() {
    std::cout << "  [Initialize] Start\n" << std::flush;
    HRESULT hr = CreateDevice();
    std::cout << "  [Initialize] CreateDevice done\n" << std::flush;
    if (FAILED(hr)) return hr;

    hr = CreateCommandObjects();
    std::cout << "  [Initialize] CreateCommandObjects done\n" << std::flush;
    if (FAILED(hr)) return hr;

    hr = CompileShaders();
    std::cout << "  [Initialize] CompileShaders done\n" << std::flush;
    if (FAILED(hr)) return hr;

    hr = CreateRootSignature();
    std::cout << "  [Initialize] CreateRootSignature done\n" << std::flush;
    if (FAILED(hr)) return hr;

    hr = CreatePipelineState();
    std::cout << "  [Initialize] CreatePipelineState done\n" << std::flush;
    if (FAILED(hr)) return hr;

    hr = CreateRenderTarget();
    std::cout << "  [Initialize] CreateRenderTarget done\n" << std::flush;
    if (FAILED(hr)) return hr;

    hr = CreateConstantBuffer();
    std::cout << "  [Initialize] CreateConstantBuffer done\n" << std::flush;
    if (FAILED(hr)) return hr;

    // Create vertex buffer resources (before first frame)
    hr = CreateVertexBuffer();
    std::cout << "  [Initialize] CreateVertexBuffer done\n" << std::flush;
    if (FAILED(hr)) return hr;

    if (config_.enable_renderdoc_capture) {
        std::cout << "  [Initialize] Calling LoadRenderDoc...\n" << std::flush;
        LoadRenderDoc();
        std::cout << "  [Initialize] LoadRenderDoc returned\n" << std::flush;
    }

    std::cout << "  [Initialize] Initial fence signal...\n" << std::flush;
    // Initial fence signal
    hr = command_queue_->Signal(fence_.Get(), ++fence_value_);
    std::cout << "  [Initialize] Signal returned: 0x" << std::hex << hr << "\n" << std::flush;
    std::cout << "  [Initialize] About to return\n" << std::flush;
    return hr;
}

HRESULT Dx12TestHarness::CreateDevice() {
    UINT dxgi_factory_flags = 0;

#if defined(_DEBUG)
    if (config_.enable_debug_layer) {
        Microsoft::WRL::ComPtr<ID3D12Debug> debug_controller;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug_controller)))) {
            debug_controller->EnableDebugLayer();
            dxgi_factory_flags |= DXGI_CREATE_FACTORY_DEBUG;
        }
    }
#endif

    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    HRESULT hr = CreateDXGIFactory2(dxgi_factory_flags, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return hr;

    // Try to create device with FL 12_1 (Pascal baseline)
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    for (UINT adapter_index = 0;
         SUCCEEDED(factory->EnumAdapters1(adapter_index, &adapter));
         ++adapter_index) {
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);

        // Skip software adapter
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;

        hr = D3D12CreateDevice(adapter.Get(), config_.min_feature_level, IID_PPV_ARGS(&device_));
        if (SUCCEEDED(hr)) {
            std::wcout << L"Created device on adapter: " << desc.Description << L"\n";
            break;
        }
        adapter.Reset();
    }

    if (!device_) {
        std::cerr << "Failed to create D3D12 device with FL 12_1\n";
        return E_FAIL;
    }

#if defined(_DEBUG)
    if (config_.enable_debug_layer) {
        Microsoft::WRL::ComPtr<ID3D12InfoQueue> info_queue;
        if (SUCCEEDED(device_->QueryInterface(IID_PPV_ARGS(&info_queue)))) {
            info_queue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
            info_queue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
        }
    }
#endif

    // Validate feature level via syscall-stubs
    uint32_t supported_fl = 0;
    auto stub_status = osb::QueryHardwareFeatureLevel(
        static_cast<uint32_t>(config_.min_feature_level), &supported_fl);
    if (stub_status != osb::StubStatus::Ok) {
        std::cerr << "Feature level validation failed\n";
        return E_FAIL;
    }

    return S_OK;
}

HRESULT Dx12TestHarness::CreateCommandObjects() {
    HRESULT hr;

    // Command queue
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    hr = device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&command_queue_));
    if (FAILED(hr)) return hr;

    // Command allocator
    hr = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&command_allocator_));
    if (FAILED(hr)) return hr;

    // Command list
    hr = device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, command_allocator_.Get(), nullptr, IID_PPV_ARGS(&command_list_));
    if (FAILED(hr)) return hr;

    // Close initially (will be reset per frame)
    hr = command_list_->Close();
    if (FAILED(hr)) return hr;

    // Fence
    hr = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
    if (FAILED(hr)) return hr;

    fence_event_ = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (!fence_event_) return HRESULT_FROM_WIN32(GetLastError());

    return S_OK;
}

HRESULT Dx12TestHarness::CompileShaders() {
    HRESULT hr;
    Microsoft::WRL::ComPtr<ID3DBlob> error_blob;

    // Vertex shader
    hr = D3DCompile(kVertexShaderHLSL, strlen(kVertexShaderHLSL), "VertexShader", nullptr, nullptr,
                    "VSMain", "vs_5_1", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS,
                    0, &vs_bytecode_, &error_blob);
    if (FAILED(hr)) {
        if (error_blob) {
            std::cerr << "VS compile error: " << static_cast<const char*>(error_blob->GetBufferPointer()) << "\n";
        }
        return hr;
    }

    // Pixel shader
    hr = D3DCompile(kPixelShaderHLSL, strlen(kPixelShaderHLSL), "PixelShader", nullptr, nullptr,
                    "PSMain", "ps_5_1", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS,
                    0, &ps_bytecode_, &error_blob);
    if (FAILED(hr)) {
        if (error_blob) {
            std::cerr << "PS compile error: " << static_cast<const char*>(error_blob->GetBufferPointer()) << "\n";
        }
        return hr;
    }

    std::cout << "Shaders compiled successfully (vs_5_1 / ps_5_1)\n";
    return S_OK;
}

HRESULT Dx12TestHarness::CreateRootSignature() {
    // Single Root CBV at register(b0) - maps to osb::FrameConstantsABI
    D3D12_ROOT_PARAMETER root_param = {};
    root_param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    root_param.Descriptor.ShaderRegister = 0;
    root_param.Descriptor.RegisterSpace = 0;
    root_param.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc = {};
    rs_desc.NumParameters = 1;
    rs_desc.pParameters = &root_param;
    rs_desc.NumStaticSamplers = 0;
    rs_desc.pStaticSamplers = nullptr;
    rs_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    Microsoft::WRL::ComPtr<ID3DBlob> serialized_rs;
    Microsoft::WRL::ComPtr<ID3DBlob> error_blob;
    HRESULT hr = D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized_rs, &error_blob);
    if (FAILED(hr)) {
        if (error_blob) {
            std::cerr << "Root signature serialize error: " << static_cast<const char*>(error_blob->GetBufferPointer()) << "\n";
        }
        return hr;
    }

    hr = device_->CreateRootSignature(0, serialized_rs->GetBufferPointer(), serialized_rs->GetBufferSize(), IID_PPV_ARGS(&root_signature_));
    return hr;
}

HRESULT Dx12TestHarness::CreatePipelineState() {
    // Input layout
    D3D12_INPUT_ELEMENT_DESC input_layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    // Rasterizer
    D3D12_RASTERIZER_DESC rasterizer_desc = {};
    rasterizer_desc.FillMode = D3D12_FILL_MODE_SOLID;
    rasterizer_desc.CullMode = D3D12_CULL_MODE_BACK;
    rasterizer_desc.FrontCounterClockwise = FALSE;
    rasterizer_desc.DepthBias = D3D12_DEFAULT_DEPTH_BIAS;
    rasterizer_desc.DepthBiasClamp = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
    rasterizer_desc.SlopeScaledDepthBias = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
    rasterizer_desc.DepthClipEnable = TRUE;
    rasterizer_desc.MultisampleEnable = FALSE;
    rasterizer_desc.AntialiasedLineEnable = FALSE;
    rasterizer_desc.ForcedSampleCount = 0;
    rasterizer_desc.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;

    // Blend
    D3D12_BLEND_DESC blend_desc = {};
    blend_desc.RenderTarget[0].BlendEnable = FALSE;
    blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

    // Depth stencil (disabled for simple triangle)
    D3D12_DEPTH_STENCIL_DESC ds_desc = {};
    ds_desc.DepthEnable = FALSE;
    ds_desc.StencilEnable = FALSE;

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = root_signature_.Get();
    pso_desc.VS = { vs_bytecode_->GetBufferPointer(), vs_bytecode_->GetBufferSize() };
    pso_desc.PS = { ps_bytecode_->GetBufferPointer(), ps_bytecode_->GetBufferSize() };
    pso_desc.RasterizerState = rasterizer_desc;
    pso_desc.BlendState = blend_desc;
    pso_desc.DepthStencilState = ds_desc;
    pso_desc.InputLayout = { input_layout, 2 };
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = config_.rt_format;
    pso_desc.SampleDesc.Count = 1;
    pso_desc.SampleMask = UINT_MAX;

    HRESULT hr = device_->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pipeline_state_));
    return hr;
}

HRESULT Dx12TestHarness::CreateRenderTarget() {
    HRESULT hr;

    // Render target resource
    D3D12_RESOURCE_DESC rt_desc = {};
    rt_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rt_desc.Width = config_.width;
    rt_desc.Height = config_.height;
    rt_desc.DepthOrArraySize = 1;
    rt_desc.MipLevels = 1;
    rt_desc.Format = config_.rt_format;
    rt_desc.SampleDesc.Count = 1;
    rt_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rt_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    D3D12_CLEAR_VALUE clear_value = {};
    clear_value.Format = config_.rt_format;
    clear_value.Color[0] = 0.0f;
    clear_value.Color[1] = 0.0f;
    clear_value.Color[2] = 0.2f;
    clear_value.Color[3] = 1.0f;

    D3D12_HEAP_PROPERTIES default_heap = MakeHeapProperties(D3D12_HEAP_TYPE_DEFAULT);
    hr = device_->CreateCommittedResource(
        &default_heap,
        D3D12_HEAP_FLAG_NONE,
        &rt_desc,
        D3D12_RESOURCE_STATE_RENDER_TARGET,
        &clear_value,
        IID_PPV_ARGS(&render_target_));
    if (FAILED(hr)) return hr;

    // RTV descriptor heap
    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc = {};
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_heap_desc.NumDescriptors = 1;
    rtv_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    hr = device_->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&rtv_heap_));
    if (FAILED(hr)) return hr;

    rtv_handle_ = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    device_->CreateRenderTargetView(render_target_.Get(), nullptr, rtv_handle_);

    // Readback buffer (for CPU access)
    D3D12_RESOURCE_DESC readback_desc = {};
    readback_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    readback_desc.Width = config_.width * config_.height * 4; // R8G8B8A8 = 4 bytes
    readback_desc.Height = 1;
    readback_desc.DepthOrArraySize = 1;
    readback_desc.MipLevels = 1;
    readback_desc.Format = DXGI_FORMAT_UNKNOWN;
    readback_desc.SampleDesc.Count = 1;
    readback_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    D3D12_HEAP_PROPERTIES readback_heap = MakeHeapProperties(D3D12_HEAP_TYPE_READBACK);
    hr = device_->CreateCommittedResource(
        &readback_heap,
        D3D12_HEAP_FLAG_NONE,
        &readback_desc,
        D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr,
        IID_PPV_ARGS(&readback_buffer_));

    return hr;
}

HRESULT Dx12TestHarness::CreateConstantBuffer() {
    HRESULT hr;

    // Constant buffer must be 256-byte aligned for D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT
    constexpr size_t kCBSize = (sizeof(FrameConstantsABI) + 255) & ~255; // Round up to 256
    static_assert(kCBSize % 256 == 0, "CB size must be multiple of 256");

    D3D12_RESOURCE_DESC cb_desc = {};
    cb_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    cb_desc.Width = kCBSize;
    cb_desc.Height = 1;
    cb_desc.DepthOrArraySize = 1;
    cb_desc.MipLevels = 1;
    cb_desc.Format = DXGI_FORMAT_UNKNOWN;
    cb_desc.SampleDesc.Count = 1;
    cb_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    D3D12_HEAP_PROPERTIES upload_heap = MakeHeapProperties(D3D12_HEAP_TYPE_UPLOAD);
    hr = device_->CreateCommittedResource(
        &upload_heap,
        D3D12_HEAP_FLAG_NONE,
        &cb_desc,
        D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr,
        IID_PPV_ARGS(&constant_buffer_));
    if (FAILED(hr)) return hr;

    // Map for persistent writes
    D3D12_RANGE read_range = { 0, 0 };
    hr = constant_buffer_->Map(0, &read_range, reinterpret_cast<void**>(&constant_buffer_mapped_));
    if (FAILED(hr)) return hr;

    // Validate alignment via syscall-stubs
    auto status = osb::SubmitConstantBuffer(constant_buffer_mapped_, kCBSize);
    if (status != osb::StubStatus::Ok) {
        std::cerr << "Constant buffer alignment validation failed\n";
        return E_FAIL;
    }

    std::cout << "Constant buffer created: " << kCBSize << " bytes (256-byte aligned)\n";
    return S_OK;
}

HRESULT Dx12TestHarness::CreateVertexBuffer() {
    struct Vertex { float pos[3]; float normal[3]; };
    Vertex vertices[] = {
        { { 0.0f, 0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f } },
        { { 0.5f, -0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f } },
        { { -0.5f, -0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f } },
    };

    D3D12_RESOURCE_DESC vb_desc = {};
    vb_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    vb_desc.Width = sizeof(vertices);
    vb_desc.Height = 1;
    vb_desc.DepthOrArraySize = 1;
    vb_desc.MipLevels = 1;
    vb_desc.Format = DXGI_FORMAT_UNKNOWN;
    vb_desc.SampleDesc.Count = 1;
    vb_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    // Default heap (GPU-only) - start in COPY_DEST state
    D3D12_HEAP_PROPERTIES vb_default_heap = MakeHeapProperties(D3D12_HEAP_TYPE_DEFAULT);
    HRESULT hr = device_->CreateCommittedResource(
        &vb_default_heap,
        D3D12_HEAP_FLAG_NONE, &vb_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&vertex_buffer_));
    if (FAILED(hr)) return hr;

    // Upload heap
    D3D12_HEAP_PROPERTIES vb_upload_heap = MakeHeapProperties(D3D12_HEAP_TYPE_UPLOAD);
    hr = device_->CreateCommittedResource(
        &vb_upload_heap,
        D3D12_HEAP_FLAG_NONE, &vb_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&vertex_buffer_upload_));
    if (FAILED(hr)) return hr;

    // Upload vertex data to upload heap
    void* mapped = nullptr;
    hr = vertex_buffer_upload_->Map(0, nullptr, &mapped);
    if (FAILED(hr)) return hr;
    memcpy(mapped, vertices, sizeof(vertices));
    vertex_buffer_upload_->Unmap(0, nullptr);

    // Copy from upload heap to default heap (GPU-visible vertex buffer)
    // We'll do this on the first frame in RunFrame (command list is ready there)

    // Setup vertex buffer view (points to GPU default heap buffer)
    vbv_.BufferLocation = vertex_buffer_->GetGPUVirtualAddress();
    vbv_.StrideInBytes = sizeof(Vertex);
    vbv_.SizeInBytes = sizeof(vertices);

    vertex_buffer_initialized_ = false;  // Will upload on first frame when command list is ready
    std::cout << "Vertex buffer resources created (upload pending first frame)\n";
    return S_OK;
}

HRESULT Dx12TestHarness::WaitForGpu() {
    HRESULT hr = command_queue_->Signal(fence_.Get(), ++fence_value_);
    if (FAILED(hr)) return hr;

    if (fence_->GetCompletedValue() < fence_value_) {
        hr = fence_->SetEventOnCompletion(fence_value_, fence_event_);
        if (FAILED(hr)) return hr;
        WaitForSingleObject(fence_event_, INFINITE);
    }
    return S_OK;
}

HRESULT Dx12TestHarness::ReadbackRenderTarget(std::vector<uint8_t>& out_data) {
    std::cout << "    [Readback] Resetting command allocator...\n";
    // Reset command allocator and list for readback (separate from draw command list)
    HRESULT hr = command_allocator_->Reset();
    if (FAILED(hr)) { std::cerr << "    [Readback] command_allocator_->Reset failed: 0x" << std::hex << hr << "\n"; return hr; }
    std::cout << "    [Readback] Resetting command list...\n";
    hr = command_list_->Reset(command_allocator_.Get(), nullptr);
    if (FAILED(hr)) { std::cerr << "    [Readback] command_list_->Reset failed: 0x" << std::hex << hr << "\n"; return hr; }

    std::cout << "    [Readback] Render target already in COPY_SOURCE from RunFrame, skipping transition...\n";
    // Render target is already in COPY_SOURCE state from RunFrame - no transition needed

    // Copy to readback buffer (buffer-to-buffer copy via CopyTextureRegion with placed footprint)
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
    UINT num_rows = 0;
    UINT64 row_size = 0;
    UINT64 total_bytes = 0;

    // Manual D3D12_RESOURCE_DESC for Tex2D (replaces CD3DX12_RESOURCE_DESC::Tex2D)
    D3D12_RESOURCE_DESC tex_desc = {};
    tex_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    tex_desc.Alignment = 0;
    tex_desc.Width = config_.width;
    tex_desc.Height = config_.height;
    tex_desc.DepthOrArraySize = 1;
    tex_desc.MipLevels = 1;
    tex_desc.Format = config_.rt_format;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.SampleDesc.Quality = 0;
    tex_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    tex_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    device_->GetCopyableFootprints(
        &tex_desc,
        0, 1, 0, &footprint, &num_rows, &row_size, &total_bytes);

    D3D12_TEXTURE_COPY_LOCATION dst = MakeBufferCopyLocation(readback_buffer_.Get(), footprint);
    D3D12_TEXTURE_COPY_LOCATION src = MakeTextureCopyLocation(render_target_.Get(), 0);

    command_list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

    // Transition back to RENDER_TARGET for next frame
    std::cout << "    [Readback] Transitioning render target back to RENDER_TARGET...\n";
    D3D12_RESOURCE_BARRIER barrier = MakeTransitionBarrier(
        render_target_.Get(),
        D3D12_RESOURCE_STATE_COPY_SOURCE,
        D3D12_RESOURCE_STATE_RENDER_TARGET);
    command_list_->ResourceBarrier(1, &barrier);

    // Execute and wait
    hr = command_list_->Close();
    if (FAILED(hr)) return hr;

    ID3D12CommandList* cmd_lists[] = { command_list_.Get() };
    command_queue_->ExecuteCommandLists(1, cmd_lists);

    hr = WaitForGpu();
    if (FAILED(hr)) return hr;

    // Map readback buffer
    D3D12_RANGE read_range = { 0, static_cast<SIZE_T>(total_bytes) };
    void* mapped_data = nullptr;
    hr = readback_buffer_->Map(0, &read_range, &mapped_data);
    if (FAILED(hr)) return hr;

    out_data.resize(static_cast<size_t>(total_bytes));
    memcpy(out_data.data(), mapped_data, out_data.size());

    readback_buffer_->Unmap(0, nullptr);

    // Leave command list closed; next frame will reset properly
    return S_OK;
}

Dx12TestHarness::FrameResult Dx12TestHarness::RunFrame(const FrameConstantsABI& constants) {
    std::cout << "  [RunFrame] Starting frame...\n";
    FrameResult result;

    // Update constant buffer (validated by syscall-stubs)
    std::cout << "  [RunFrame] Copying constants...\n";
    memcpy(constant_buffer_mapped_, &constants, sizeof(FrameConstantsABI));
    std::cout << "  [RunFrame] Copied constants\n";

    auto status = osb::SubmitConstantBuffer(constant_buffer_mapped_, sizeof(FrameConstantsABI));
    std::cout << "  [RunFrame] SubmitConstantBuffer returned\n";
    if (status != osb::StubStatus::Ok) {
        std::cerr << "SubmitConstantBuffer validation failed\n";
        result.hr = E_INVALIDARG;
        return result;
    }

    std::cout << "  [RunFrame] Resetting command allocator...\n";
    // Reset command list (no PSO needed for clear)
    HRESULT hr = command_allocator_->Reset();
    if (FAILED(hr)) { std::cerr << "command_allocator_->Reset failed: 0x" << std::hex << hr << "\n"; result.hr = hr; return result; }
    std::cout << "  Resetting command list...\n";
    hr = command_list_->Reset(command_allocator_.Get(), pipeline_state_.Get());
    if (FAILED(hr)) { std::cerr << "command_list_->Reset failed: 0x" << std::hex << hr << "\n"; result.hr = hr; return result; }

    // Copy vertex buffer from upload heap to default heap on first frame
    if (!vertex_buffer_initialized_) {
        std::cout << "  Uploading vertex buffer (first frame)...\n";
        // Buffers start in D3D12_RESOURCE_STATE_COMMON; CopyBufferRegion implicitly promotes
        // source (upload heap) to COPY_SOURCE and dest (default heap) to COPY_DEST.
        // After copy, transition dest to VERTEX_AND_CONSTANT_BUFFER for drawing.
        command_list_->CopyBufferRegion(
            vertex_buffer_.Get(), 0,
            vertex_buffer_upload_.Get(), 0,
            vbv_.SizeInBytes);

        D3D12_RESOURCE_BARRIER vb_barrier = MakeTransitionBarrier(
            vertex_buffer_.Get(),
            D3D12_RESOURCE_STATE_COPY_DEST,
            D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
        command_list_->ResourceBarrier(1, &vb_barrier);

        vertex_buffer_initialized_ = true;
    }

    // Viewport and scissor rect
    std::cout << "  Setting viewport/scissor...\n";
    D3D12_VIEWPORT viewport = {};
    viewport.TopLeftX = 0.0f;
    viewport.TopLeftY = 0.0f;
    viewport.Width = static_cast<float>(config_.width);
    viewport.Height = static_cast<float>(config_.height);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    command_list_->RSSetViewports(1, &viewport);

    D3D12_RECT scissor_rect = {};
    scissor_rect.left = 0;
    scissor_rect.top = 0;
    scissor_rect.right = static_cast<LONG>(config_.width);
    scissor_rect.bottom = static_cast<LONG>(config_.height);
    command_list_->RSSetScissorRects(1, &scissor_rect);

    // RTV
    std::cout << "  Setting render targets...\n";
    command_list_->OMSetRenderTargets(1, &rtv_handle_, FALSE, nullptr);

    // Set root signature, pipeline state, root CBV, vertex buffer
    std::cout << "  Binding root signature, PSO, CBV, vertex buffer...\n";
    command_list_->SetGraphicsRootSignature(root_signature_.Get());
    command_list_->SetPipelineState(pipeline_state_.Get());
    command_list_->SetGraphicsRootConstantBufferView(0, constant_buffer_->GetGPUVirtualAddress());
    command_list_->IASetVertexBuffers(0, 1, &vbv_);
    command_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    // Clear
    std::cout << "  Clearing render target...\n";
    float clear_color[] = { 0.0f, 0.0f, 0.2f, 1.0f };
    command_list_->ClearRenderTargetView(rtv_handle_, clear_color, 0, nullptr);

    // Draw the triangle
    std::cout << "  Drawing triangle...\n";
    command_list_->DrawInstanced(3, 1, 0, 0);

    // Transition for readback (RENDER_TARGET -> COPY_SOURCE)
    std::cout << "  Transitioning for readback...\n";
    D3D12_RESOURCE_BARRIER barrier = MakeTransitionBarrier(
        render_target_.Get(),
        D3D12_RESOURCE_STATE_RENDER_TARGET,
        D3D12_RESOURCE_STATE_COPY_SOURCE);
    command_list_->ResourceBarrier(1, &barrier);

    std::cout << "  Closing command list...\n";
    hr = command_list_->Close();
    if (FAILED(hr)) {
        std::cerr << "command_list_->Close failed: 0x" << std::hex << hr << "\n";
        if (device_) {
            HRESULT dr = device_->GetDeviceRemovedReason();
            std::cerr << "Device removed reason: 0x" << std::hex << dr << "\n";
        }
        result.hr = hr; return result;
    }

    std::cout << "  Executing command lists...\n";
    ID3D12CommandList* cmd_lists[] = { command_list_.Get() };
    command_queue_->ExecuteCommandLists(1, cmd_lists);
    std::cout << "  ExecuteCommandLists returned\n";

    std::cout << "  Waiting for GPU...\n";
    hr = WaitForGpu();
    std::cout << "  WaitForGpu returned\n";
    if (FAILED(hr)) { std::cerr << "WaitForGpu failed: 0x" << std::hex << hr << "\n"; result.hr = hr; return result; }

    // Readback (uses separate command list cycle)
    std::cout << "  Reading back...\n";
    hr = ReadbackRenderTarget(result.readback_data);
    if (FAILED(hr)) { std::cerr << "ReadbackRenderTarget failed: 0x" << std::hex << hr << "\n"; result.hr = hr; return result; }

    result.fence_value = fence_value_;
    return result;
}

void Dx12TestHarness::TriggerRenderDocCapture() {
    if (renderdoc_dll_) {
        // RENDERDOC_TriggerCapture has signature void() - zero arguments per API 1.6.0
        using TriggerCaptureFn = void(*)();
        auto proc = GetProcAddress(renderdoc_dll_, "RENDERDOC_TriggerCapture");
        auto trigger_capture = reinterpret_cast<TriggerCaptureFn>(reinterpret_cast<void*>(proc));
        if (trigger_capture) {
            trigger_capture();
            std::cout << "  RenderDoc capture triggered\n" << std::flush;
        }
    }
}

void Dx12TestHarness::LoadRenderDoc() {
    renderdoc_dll_ = LoadLibraryA("renderdoc.dll");
    if (!renderdoc_dll_) {
        std::cerr << "renderdoc.dll not found - capture disabled\n";
        return;
    }

    // RENDERDOC_GetAPI function signature - cast via void* to avoid -Wcast-function-type
    typedef int (*RENDERDOC_GetAPI)(int version, void** out_api_ptr);
    auto proc = GetProcAddress(renderdoc_dll_, "RENDERDOC_GetAPI");
    auto get_api = reinterpret_cast<RENDERDOC_GetAPI>(reinterpret_cast<void*>(proc));

    if (!get_api) {
        std::cerr << "RENDERDOC_GetAPI not found\n";
        FreeLibrary(renderdoc_dll_);
        renderdoc_dll_ = nullptr;
        return;
    }

    // eRENDERDOC_API_Version_1_6_0 = 160
    if (get_api(160, reinterpret_cast<void**>(&renderdoc_api_)) != 1) {
        std::cerr << "Failed to get RenderDoc API 1.6.0\n";
        FreeLibrary(renderdoc_dll_);
        renderdoc_dll_ = nullptr;
        renderdoc_api_ = nullptr;
        return;
    }

    std::cout << "RenderDoc API 1.6.0 loaded successfully\n";
}

} // namespace osb