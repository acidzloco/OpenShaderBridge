#pragma once
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdint>
#include <vector>
#include <string>
#include <optional>
#include <memory>

#include "os_bridge.hpp"

namespace osb {

// Forward declaration for optional RenderDoc API
struct RENDERDOC_API_1_6_0;

class Dx12TestHarness {
public:
    struct Config {
        UINT width = 1024;
        UINT height = 1024;
        DXGI_FORMAT rt_format = DXGI_FORMAT_R8G8B8A8_UNORM;
        D3D_FEATURE_LEVEL min_feature_level = D3D_FEATURE_LEVEL_12_1;
        bool enable_debug_layer = true;
        bool enable_renderdoc_capture = false;

        static Config Default() { return Config{}; }
    };

    struct FrameResult {
        HRESULT hr = S_OK;
        std::vector<uint8_t> readback_data;
        UINT64 fence_value = 0;
    };

    explicit Dx12TestHarness(Config config = Config::Default());
    ~Dx12TestHarness();

    // Non-copyable, movable
    Dx12TestHarness(const Dx12TestHarness&) = delete;
    Dx12TestHarness& operator=(const Dx12TestHarness&) = delete;
    Dx12TestHarness(Dx12TestHarness&&) noexcept = default;
    Dx12TestHarness& operator=(Dx12TestHarness&&) noexcept = default;

    // Initialize device, command queue, swap chain (or offscreen resources)
    HRESULT Initialize();

    // Run a single frame: update constants, draw, capture, readback
    FrameResult RunFrame(const FrameConstantsABI& constants);

    // Get device for advanced usage
    ID3D12Device* GetDevice() const { return device_.Get(); }
    ID3D12CommandQueue* GetCommandQueue() const { return command_queue_.Get(); }

    // Trigger RenderDoc capture if enabled
    void TriggerRenderDocCapture();

private:
    // Core D3D12 objects
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> command_queue_;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> command_allocator_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> command_list_;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
    UINT64 fence_value_ = 0;
    HANDLE fence_event_ = nullptr;

    // Root signature & pipeline state
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_state_;

    // Offscreen render target
    Microsoft::WRL::ComPtr<ID3D12Resource> render_target_;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback_buffer_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv_heap_;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle_;

    // Constant buffer
    Microsoft::WRL::ComPtr<ID3D12Resource> constant_buffer_;
    uint8_t* constant_buffer_mapped_ = nullptr;

    // Vertex buffer
    Microsoft::WRL::ComPtr<ID3D12Resource> vertex_buffer_;
    Microsoft::WRL::ComPtr<ID3D12Resource> vertex_buffer_upload_;
    D3D12_VERTEX_BUFFER_VIEW vbv_ = {};
    bool vertex_buffer_initialized_ = false;

    // Shader bytecode
    Microsoft::WRL::ComPtr<ID3DBlob> vs_bytecode_;
    Microsoft::WRL::ComPtr<ID3DBlob> ps_bytecode_;

    // RenderDoc (optional)
    HMODULE renderdoc_dll_ = nullptr;
    RENDERDOC_API_1_6_0* renderdoc_api_ = nullptr;

    Config config_;

    // Helper methods
    HRESULT CreateDevice();
    HRESULT CreateCommandObjects();
    HRESULT CreateRootSignature();
    HRESULT CreatePipelineState();
    HRESULT CreateRenderTarget();
    HRESULT CreateConstantBuffer();
    HRESULT CreateVertexBuffer();
    HRESULT CompileShaders();
    HRESULT WaitForGpu();
    HRESULT ReadbackRenderTarget(std::vector<uint8_t>& out_data);
    void LoadRenderDoc();
};

} // namespace osb