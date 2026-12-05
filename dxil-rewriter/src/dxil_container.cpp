#include "dxil_rewriter.hpp"
#include <cstdio>
#include <cstring>
#include <vector>
#include <cstdint>
#include <limits>
#include <algorithm>
#include <map>
#include <utility>
#include <string>
#include <string_view>

namespace dxil {

// ============================================================================
// Container parsing (kept for PSV0/RTS0 inspection in B2/B3)
// ============================================================================

// DXBC container header (legacy) - 36 bytes, offsets at 0x24
struct DxbcContainerHeader {
    uint32_t fourcc;        // 0x00: "DXBC"
    uint8_t hash[16];       // 0x04: Hash
    uint32_t version;       // 0x14: Version
    uint32_t flags;         // 0x18: Flags
    uint32_t num_chunks;    // 0x1C: Number of chunks (parts)
    uint32_t total_size;    // 0x20: Total size
};

// DXIL container header - 32 bytes, offsets at 0x20
struct DxilContainerHeader {
    uint32_t fourcc;        // 0x00: "DXIL"
    uint8_t hash[16];       // 0x04: Hash
    uint32_t version;       // 0x14: Version
    uint32_t num_parts;     // 0x18: Number of parts
    uint32_t total_size;    // 0x1C: Total size
};

bool ParseContainer(const uint8_t* data, size_t size, ContainerHeader* out_hdr) {
    if (size < 32) return false;

    uint32_t fourcc = *reinterpret_cast<const uint32_t*>(data);

    if (fourcc == kDxbcFourCC) {
        // DXBC format: 36-byte header
        if (size < 36) return false;
        const DxbcContainerHeader* dxbc_hdr = reinterpret_cast<const DxbcContainerHeader*>(data);
        out_hdr->fourcc = dxbc_hdr->fourcc;
        std::memcpy(out_hdr->hash, dxbc_hdr->hash, 16);
        out_hdr->version = dxbc_hdr->version;
        out_hdr->num_parts = dxbc_hdr->num_chunks;
        out_hdr->total_size = dxbc_hdr->total_size;
        return true;
    } else if (fourcc == kDxilFourCC) {
        // DXIL format: 32-byte header
        if (size < 32) return false;
        const DxilContainerHeader* dxil_hdr = reinterpret_cast<const DxilContainerHeader*>(data);
        out_hdr->fourcc = dxil_hdr->fourcc;
        std::memcpy(out_hdr->hash, dxil_hdr->hash, 16);
        out_hdr->version = dxil_hdr->version;
        out_hdr->num_parts = dxil_hdr->num_parts;
        out_hdr->total_size = dxil_hdr->total_size;
        return true;
    }
    return false;
}

std::vector<ParsedPart> ParseAllParts(const uint8_t* data, size_t size) {
    std::vector<ParsedPart> parts;
    ContainerHeader hdr;
    if (!ParseContainer(data, size, &hdr)) return parts;

    // Offsets array location depends on container type
    uint32_t offsets_offset = (hdr.fourcc == kDxbcFourCC) ? 0x24 : 0x20;
    const uint32_t* offsets = reinterpret_cast<const uint32_t*>(data + offsets_offset);

    for (uint32_t i = 0; i < hdr.num_parts; ++i) {
        uint32_t part_offset = offsets[i];
        if (part_offset + 8 > size) break;

        const PartChunkHeader* chunk = reinterpret_cast<const PartChunkHeader*>(data + part_offset);
        if (part_offset + 8 + chunk->size > size) break;

        ParsedPart part;
        part.fourcc = chunk->fourcc;
        part.offset = part_offset;
        part.size = chunk->size;
        part.payload.assign(data + part_offset + 8, data + part_offset + 8 + chunk->size);
        parts.push_back(std::move(part));
    }
    return parts;
}

std::vector<uint8_t> RebuildContainer(const ContainerHeader& hdr, const std::vector<ParsedPart>& parts) {
    uint32_t total_size = 0x20 + hdr.num_parts * 4;
    for (const auto& part : parts) {
        total_size += 8 + part.size;
        total_size = (total_size + 3) & ~3u;
    }

    std::vector<uint8_t> container(total_size);

    ContainerHeader new_hdr = hdr;
    new_hdr.total_size = total_size;
    std::memcpy(container.data(), &new_hdr, sizeof(ContainerHeader));

    uint32_t* offsets = reinterpret_cast<uint32_t*>(container.data() + 0x20);
    uint32_t current_offset = 0x20 + hdr.num_parts * 4;

    for (size_t i = 0; i < parts.size(); ++i) {
        offsets[i] = current_offset;

        PartChunkHeader* chunk = reinterpret_cast<PartChunkHeader*>(container.data() + current_offset);
        chunk->fourcc = parts[i].fourcc;
        chunk->size = parts[i].size;

        std::memcpy(container.data() + current_offset + 8, parts[i].payload.data(), parts[i].size);

        current_offset += 8 + parts[i].size;
        current_offset = (current_offset + 3) & ~3u;
    }

    return container;
}

// PSV0 patching - only +0x14 (min) and +0x18 (max), per STATE.md verified on w64.dxil/w32.dxil
bool PatchPsv0WaveLaneFields(std::vector<uint8_t>& psv0_payload, uint32_t new_wave_size) {
    if (psv0_payload.size() < 0x1C) return false;

    *reinterpret_cast<uint32_t*>(psv0_payload.data() + 0x14) = new_wave_size;
    *reinterpret_cast<uint32_t*>(psv0_payload.data() + 0x18) = new_wave_size;

    return true;
}

// Find part by FourCC
const PartInfo* FindPart(const uint8_t* data, size_t size, uint32_t fourcc) {
    ContainerHeader hdr;
    if (!ParseContainer(data, size, &hdr)) {
        return nullptr;
    }

    // Offsets array location depends on container type
    uint32_t offsets_offset = (hdr.fourcc == kDxbcFourCC) ? 0x24 : 0x20;
    const uint32_t* offsets = reinterpret_cast<const uint32_t*>(data + offsets_offset);
    static thread_local PartInfo part_info;

    for (uint32_t i = 0; i < hdr.num_parts; ++i) {
        uint32_t part_offset = offsets[i];
        if (part_offset + 8 > size) continue;

        const PartChunkHeader* chunk = reinterpret_cast<const PartChunkHeader*>(data + part_offset);
        if (chunk->fourcc == fourcc) {
            part_info.fourcc = chunk->fourcc;
            part_info.offset = part_offset;
            part_info.size = chunk->size;
            // Hash is in container header at 0x04
            if (size >= 0x14) {
                std::memcpy(part_info.part_hash, data + 0x04, 16);
            }
            return &part_info;
        }
    }
    return nullptr;
}

const uint8_t* GetPartData(const uint8_t* data, size_t size, const PartInfo* part, bool /*is_dxbc*/) {
    if (!part) return nullptr;
    if (part->offset + 8 + part->size > size) return nullptr;
    return data + part->offset + 8;  // skip 8-byte chunk header
}

} // namespace dxil