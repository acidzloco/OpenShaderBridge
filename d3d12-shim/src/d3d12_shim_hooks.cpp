// OpenShaderBridge Layer 2: PSO Hooks Implementation
#include "d3d12_shim.hpp"
#include <bcrypt.h>
#include <vector>
#include <string>
#include <cstring>

#pragma comment(lib, "bcrypt.lib")

// ============================================================================
// PSV0 Gate Implementation (Microsecond DXBC/PSV0 Parse)
// ============================================================================

Psv0GateResult CheckPSV0Gate(const void* dxil_data, SIZE_T dxil_size) {
    if (dxil_size < 32) return Psv0GateResult::PROCEED_TO_REWRITE;

    const uint8_t* buf = static_cast<const uint8_t*>(dxil_data);

    // Check DXBC magic at offset 0
    uint32_t magic = *reinterpret_cast<const uint32_t*>(buf);
    if (magic != 0x43425844) {  // "DXBC"
        return Psv0GateResult::PROCEED_TO_REWRITE;  // Not DXBC, let DXC handle
    }

    // DXBC header: 32 bytes
    // Offset 0x1C: num_parts (uint32)
    // Offset 0x20: part_offsets[num_parts] (uint32 each)
    if (dxil_size < 0x20) return Psv0GateResult::PROCEED_TO_REWRITE;

    uint32_t num_parts = *reinterpret_cast<const uint32_t*>(buf + 0x1C);
    if (num_parts == 0 || num_parts > 64) return Psv0GateResult::PROCEED_TO_REWRITE;

    if (dxil_size < 0x20 + num_parts * 4) return Psv0GateResult::PROCEED_TO_REWRITE;

    const uint32_t* part_offsets = reinterpret_cast<const uint32_t*>(buf + 0x20);

    bool has_dxil = false;
    bool has_psv0 = false;
    uint32_t psv0_offset = 0;
    uint32_t psv0_size = 0;

    for (uint32_t i = 0; i < num_parts; ++i) {
        uint32_t offset = part_offsets[i];
        if (offset + 8 > dxil_size) continue;

        uint32_t fourcc = *reinterpret_cast<const uint32_t*>(buf + offset);
        uint32_t part_size = *reinterpret_cast<const uint32_t*>(buf + offset + 4);

        if (offset + 8 + part_size > dxil_size) continue;

        if (fourcc == 0x4C495844) {  // "DXIL"
            has_dxil = true;
        } else if (fourcc == 0x30565350) {  // "PSV0"
            has_psv0 = true;
            psv0_offset = offset;
            psv0_size = part_size;
        }
    }

    if (!has_dxil) {
        return Psv0GateResult::SKIP_NON_DXIL;  // No DXIL part - not our concern
    }

    if (has_psv0 && psv0_size >= 0x1C) {
        // PSV0 payload starts at offset + 8
        const uint8_t* psv0_payload = buf + psv0_offset + 8;
        // min_wave at +0x14, max_wave at +0x18
        uint32_t min_wave = *reinterpret_cast<const uint32_t*>(psv0_payload + 0x14);
        uint32_t max_wave = *reinterpret_cast<const uint32_t*>(psv0_payload + 0x18);

        // RayQuery (cs_6_5) shaders have min_wave=0, max_wave=0xFFFFFFFF (unbounded)
        // These do NOT support Wave32 - SKIP them (they'll fail validation properly downstream)
        if (min_wave == 0 && max_wave == 0xFFFFFFFF) {
            return Psv0GateResult::SKIP_PSV32;  // RayQuery: skip, don't rewrite
        }

        // Only skip if PSV0 EXPLICITLY declares Wave32 support (max_wave >= 32 AND not unbounded)
        // max_wave == 0xFFFFFFFF means "unspecified/unbounded" - we must proceed to rewrite to check LLVM metadata
        if (min_wave <= 32 && max_wave >= 32 && max_wave != 0xFFFFFFFF) {
            return Psv0GateResult::SKIP_PSV32;  // Already supports Wave32 - not a WaveSize refusal
        }
    }

    // DXIL exists, PSV0 absent or requires Wave64 -> proceed to rewrite
    return Psv0GateResult::PROCEED_TO_REWRITE;
}

// ============================================================================
// SHA-256 via bcrypt.dll
// ============================================================================

bool ComputeSHA256(const void* data, size_t size, std::string& out_hex) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    NTSTATUS status;
    DWORD cbData = 0, cbHash = 0, cbHashObject = 0;
    std::vector<uint8_t> hash_object, hash;

    status = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (!NT_SUCCESS(status)) return false;

    status = BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&cbHashObject), sizeof(DWORD), &cbData, 0);
    if (!NT_SUCCESS(status)) { BCryptCloseAlgorithmProvider(hAlg, 0); return false; }

    hash_object.resize(cbHashObject);
    status = BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&cbHash), sizeof(DWORD), &cbData, 0);
    if (!NT_SUCCESS(status)) { BCryptCloseAlgorithmProvider(hAlg, 0); return false; }

    hash.resize(cbHash);
    status = BCryptCreateHash(hAlg, &hHash, hash_object.data(), cbHashObject, nullptr, 0, 0);
    if (!NT_SUCCESS(status)) { BCryptCloseAlgorithmProvider(hAlg, 0); return false; }

    status = BCryptHashData(hHash, const_cast<PUCHAR>(static_cast<const uint8_t*>(data)), static_cast<ULONG>(size), 0);
    if (!NT_SUCCESS(status)) { BCryptDestroyHash(hHash); BCryptCloseAlgorithmProvider(hAlg, 0); return false; }

    status = BCryptFinishHash(hHash, hash.data(), cbHash, 0);
    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);

    if (!NT_SUCCESS(status)) return false;

    // First 16 bytes (128 bits) as hex for cache key
    char hex[33];
    for (size_t i = 0; i < 16 && i < hash.size(); ++i) {
        sprintf_s(hex + i * 2, 3, "%02x", hash[i]);
    }
    hex[32] = '\0';
    out_hex = hex;
    return true;
}

// ============================================================================
// PSO Desc Cloning
// ============================================================================

std::vector<uint8_t> ClonePSODesc(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc) {
    if (!pDesc) return {};
    return std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(pDesc),
                                reinterpret_cast<const uint8_t*>(pDesc) + sizeof(D3D12_GRAPHICS_PIPELINE_STATE_DESC));
}

// Windows SDK D3D12_COMPUTE_PIPELINE_STATE_DESC size (includes CachedPSO and Flags fields missing in MinGW)
// 64-bit: pRootSignature(8) + CS(16) + NodeMask(4) + padding(4) + CachedPSO(16) + Flags(4) + padding(4) = 56 bytes
constexpr size_t kWindowsSDKComputePSODescSize = 56;

std::vector<uint8_t> ClonePSODesc(const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc) {
    if (!pDesc) return {};
    // Clone the full Windows SDK struct size, zero-initializing the extra fields
    std::vector<uint8_t> cloned(kWindowsSDKComputePSODescSize, 0);
    // Copy the MinGW portion (first 32 bytes: pRootSignature + CS + NodeMask + padding)
    size_t mingw_size = sizeof(D3D12_COMPUTE_PIPELINE_STATE_DESC);
    memcpy(cloned.data(), pDesc, mingw_size);
    return cloned;
}

std::vector<uint8_t> ClonePSOStreamDesc(const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc) {
    if (!pDesc || !pDesc->pPipelineStateSubobjectStream || pDesc->SizeInBytes == 0) return {};
    return std::vector<uint8_t>(static_cast<const uint8_t*>(pDesc->pPipelineStateSubobjectStream),
                                static_cast<const uint8_t*>(pDesc->pPipelineStateSubobjectStream) + pDesc->SizeInBytes);
}

// ============================================================================
// Shader Bytecode Extraction
// ============================================================================

bool ExtractShaderBytecode(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
                           std::vector<std::pair<const void*, SIZE_T>>& out_shaders) {
    if (!pDesc) return false;

    // VS, PS, DS, HS, GS (AS, MS not in MinGW headers)
    const D3D12_SHADER_BYTECODE* shaders[] = {
        &pDesc->VS, &pDesc->PS, &pDesc->DS, &pDesc->HS,
        &pDesc->GS
    };

    for (const auto* sb : shaders) {
        if (sb->pShaderBytecode && sb->BytecodeLength > 0) {
            out_shaders.emplace_back(sb->pShaderBytecode, sb->BytecodeLength);
        }
    }
    return !out_shaders.empty();
}

bool ExtractShaderBytecode(const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc,
                           std::vector<std::pair<const void*, SIZE_T>>& out_shaders) {
    if (!pDesc) return false;
    if (pDesc->CS.pShaderBytecode && pDesc->CS.BytecodeLength > 0) {
        out_shaders.emplace_back(pDesc->CS.pShaderBytecode, pDesc->CS.BytecodeLength);
        return true;
    }
    return false;
}

// Stream walker utilities - correct layout per GTX 1080 Ti measurements
// Every subobject starts on 8-byte boundary.
// Payload offset = alignof(T): +8 for pointer types, +4 for 4-byte types.
// Advance = align_up(payload_offset + sizeof(T), 8).
namespace StreamWalker {
    struct SubobjectInfo {
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type;
        size_t payload_offset;   // offset from subobject start to payload
        size_t payload_size;     // sizeof(payload)
    };

    inline size_t AlignUp(size_t value, size_t alignment) {
        return (value + alignment - 1) & ~(alignment - 1);
    }

    // Returns payload_offset and payload_size for a subobject type, or {0,0} if unknown
    inline SubobjectInfo GetSubobjectInfo(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type) {
        SubobjectInfo info{type, 0, 0};

        switch (type) {
            // Pointer-containing types: payload at +8 (alignof(void*))
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE:
                info.payload_offset = 8;
                info.payload_size = sizeof(void*);  // ID3D12RootSignature*
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:
                info.payload_offset = 8;
                info.payload_size = sizeof(D3D12_SHADER_BYTECODE);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO:
                info.payload_offset = 8;
                info.payload_size = sizeof(D3D12_CACHED_PIPELINE_STATE);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:
                info.payload_offset = 8;
                info.payload_size = sizeof(D3D12_INPUT_LAYOUT_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:
                info.payload_offset = 8;
                info.payload_size = sizeof(D3D12_STREAM_OUTPUT_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:
                info.payload_offset = 8;
                info.payload_size = sizeof(D3D12_VIEW_INSTANCING_DESC);
                break;

            // 4-byte-aligned types: payload at +4
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK:
                info.payload_offset = 4;
                info.payload_size = sizeof(UINT);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS:
                info.payload_offset = 4;
                info.payload_size = sizeof(D3D12_PIPELINE_STATE_FLAGS);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:
                info.payload_offset = 4;
                info.payload_size = sizeof(UINT);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND:
                info.payload_offset = 4;
                info.payload_size = sizeof(D3D12_BLEND_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER:
                info.payload_offset = 4;
                info.payload_size = sizeof(D3D12_RASTERIZER_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1:
                info.payload_offset = 4;
                info.payload_size = sizeof(D3D12_DEPTH_STENCIL_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS:
                info.payload_offset = 4;
                info.payload_size = sizeof(D3D12_RT_FORMAT_ARRAY);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT:
                info.payload_offset = 4;
                info.payload_size = sizeof(DXGI_FORMAT);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:
                info.payload_offset = 4;
                info.payload_size = sizeof(DXGI_SAMPLE_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:
                info.payload_offset = 4;
                info.payload_size = sizeof(D3D12_PRIMITIVE_TOPOLOGY_TYPE);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:
                info.payload_offset = 4;
                info.payload_size = sizeof(D3D12_INDEX_BUFFER_STRIP_CUT_VALUE);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2:
                info.payload_offset = 4;
                info.payload_size = sizeof(D3D12_DEPTH_STENCIL_DESC2);
                break;
            default:
                info.payload_offset = 0;
                info.payload_size = 0;
                break;
        }
        return info;
    }

    // Walk a stream and call visitor for each subobject
    template <typename Visitor>
    void Walk(const uint8_t* stream, size_t stream_size, Visitor&& visitor) {
        size_t offset = 0;
        while (offset < stream_size) {
            // Align subobject start to 8 bytes
            offset = AlignUp(offset, 8);
            if (offset + sizeof(D3D12_PIPELINE_STATE_SUBOBJECT) > stream_size) break;

            const D3D12_PIPELINE_STATE_SUBOBJECT* subobj =
                reinterpret_cast<const D3D12_PIPELINE_STATE_SUBOBJECT*>(stream + offset);

            SubobjectInfo info = GetSubobjectInfo(subobj->Type);
            if (info.payload_size == 0) {
                // Unknown type - try to skip conservatively with 8-byte alignment
                // This is a best-effort fallback
                offset += 8;
                continue;
            }

            void* payload = const_cast<uint8_t*>(stream + offset + info.payload_offset);
            size_t subobj_total = AlignUp(info.payload_offset + info.payload_size, 8);

            visitor(subobj->Type, payload, info.payload_size, offset, subobj_total);

            offset += subobj_total;
        }
    }

    // Const version for read-only operations
    template <typename Visitor>
    void WalkConst(const uint8_t* stream, size_t stream_size, Visitor&& visitor) {
        size_t offset = 0;
        while (offset < stream_size) {
            // Align subobject start to 8 bytes
            offset = AlignUp(offset, 8);
            if (offset + sizeof(D3D12_PIPELINE_STATE_SUBOBJECT) > stream_size) break;

            const D3D12_PIPELINE_STATE_SUBOBJECT* subobj =
                reinterpret_cast<const D3D12_PIPELINE_STATE_SUBOBJECT*>(stream + offset);

            SubobjectInfo info = GetSubobjectInfo(subobj->Type);
            if (info.payload_size == 0) {
                // Unknown type - try to skip conservatively with 8-byte alignment
                // This is a best-effort fallback
                offset += 8;
                continue;
            }

            const void* payload = stream + offset + info.payload_offset;
            size_t subobj_total = AlignUp(info.payload_offset + info.payload_size, 8);

            visitor(subobj->Type, payload, info.payload_size, offset, subobj_total);

            offset += subobj_total;
        }
    }
} // namespace StreamWalker

bool ExtractShaderBytecodeFromStream(const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc,
                                     std::vector<std::pair<const void*, SIZE_T>>& out_shaders,
                                     std::vector<uint8_t>& out_cloned_stream) {
    if (!pDesc || !pDesc->pPipelineStateSubobjectStream || pDesc->SizeInBytes == 0) return false;

    out_cloned_stream = ClonePSOStreamDesc(pDesc);

    StreamWalker::WalkConst(out_cloned_stream.data(), out_cloned_stream.size(),
        [&](D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, const void* payload, size_t payload_size,
            size_t subobj_offset, size_t subobj_total) {
            if (type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS) {
                const D3D12_SHADER_BYTECODE* sb = static_cast<const D3D12_SHADER_BYTECODE*>(payload);
                if (sb->pShaderBytecode && sb->BytecodeLength > 0) {
                    out_shaders.emplace_back(sb->pShaderBytecode, sb->BytecodeLength);
                }
            }
        });

    return !out_shaders.empty();
}

// ============================================================================
// Shader Bytecode Substitution
// ============================================================================

bool SubstituteShaderBytecode(D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
                              const std::vector<std::pair<const void*, SIZE_T>>& rewritten_shaders) {
    if (!pDesc || rewritten_shaders.empty()) return false;

    D3D12_SHADER_BYTECODE* shaders[] = {
        &pDesc->VS, &pDesc->PS, &pDesc->DS, &pDesc->HS,
        &pDesc->GS
    };

    size_t idx = 0;
    for (auto* sb : shaders) {
        if (sb->pShaderBytecode && sb->BytecodeLength > 0 && idx < rewritten_shaders.size()) {
            sb->pShaderBytecode = rewritten_shaders[idx].first;
            sb->BytecodeLength = rewritten_shaders[idx].second;
            idx++;
        }
    }
    return true;
}

bool SubstituteShaderBytecode(D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc,
                              const std::vector<std::pair<const void*, SIZE_T>>& rewritten_shaders) {
    if (!pDesc || rewritten_shaders.empty()) return false;
    if (pDesc->CS.pShaderBytecode && pDesc->CS.BytecodeLength > 0) {
        pDesc->CS.pShaderBytecode = rewritten_shaders[0].first;
        pDesc->CS.BytecodeLength = rewritten_shaders[0].second;
        return true;
    }
    return false;
}

bool SubstituteShaderBytecodeInStream(std::vector<uint8_t>& stream_data,
                                      const std::vector<std::pair<const void*, SIZE_T>>& rewritten_shaders) {
    if (stream_data.empty() || rewritten_shaders.empty()) return false;

    size_t idx = 0;
    bool any_replaced = false;

    StreamWalker::Walk(stream_data.data(), stream_data.size(),
        [&](D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, void* payload, size_t payload_size,
            size_t subobj_offset, size_t subobj_total) {
            if (idx >= rewritten_shaders.size()) return;
            if (type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS ||
                type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS) {
                D3D12_SHADER_BYTECODE* sb = static_cast<D3D12_SHADER_BYTECODE*>(payload);
                if (sb->pShaderBytecode && sb->BytecodeLength > 0) {
                    sb->pShaderBytecode = rewritten_shaders[idx].first;
                    sb->BytecodeLength = rewritten_shaders[idx].second;
                    idx++;
                    any_replaced = true;
                }
            }
        });

    return any_replaced;
}

// ============================================================================
// Zero CachedPSO in Cloned Desc
// ============================================================================

// Note: MinGW headers don't have pCachedBlob/CachedBlobSizeInBytes in PSO descs
// These are no-ops for MinGW compatibility
void ZeroCachedPSO(D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc) {
    (void)pDesc;
    // MinGW struct doesn't have these fields
}

void ZeroCachedPSO(D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc) {
    if (!pDesc) return;
    // MinGW struct doesn't have CachedPSO and Flags fields
    // But the cloned buffer has full Windows SDK size (56 bytes)
    // Manually zero the extra fields at their Windows SDK offsets
    uint8_t* buf = reinterpret_cast<uint8_t*>(pDesc);
    // CachedPSO at offset 32 (16 bytes): pCachedBlob + CachedBlobSizeInBytes
    // Flags at offset 48 (4 bytes)
    if (kWindowsSDKComputePSODescSize >= 48) {
        memset(buf + 32, 0, 16);  // Zero CachedPSO
        memset(buf + 48, 0, 4);   // Zero Flags
    }
}

void ZeroCachedPSOInStream(std::vector<uint8_t>& stream_data) {
    StreamWalker::Walk(stream_data.data(), stream_data.size(),
        [&](D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, void* payload, size_t payload_size,
            size_t subobj_offset, size_t subobj_total) {
            if (type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO) {
                D3D12_CACHED_PIPELINE_STATE* cached = static_cast<D3D12_CACHED_PIPELINE_STATE*>(payload);
                cached->pCachedBlob = nullptr;
                cached->CachedBlobSizeInBytes = 0;
            }
        });
}
