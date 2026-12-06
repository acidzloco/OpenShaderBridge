#pragma once

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include <optional>
#include <span>
#include <memory>
#include <utility>

// Include official Windows SDK dxcapi.h for COM interface definitions
// This ensures ABI compatibility with dxcompiler.dll and dxil.dll
#include <dxcapi.h>

namespace dxil {

// Container header (DXIL/DXBC) - matches official layout (32 bytes)
// DXBC: fourcc(0x00), hash[16](0x04), version(0x14), total_size(0x18), num_parts(0x1C), part_offsets[] at 0x20
// DXIL: same layout
struct ContainerHeader {
    uint32_t fourcc;
    uint8_t hash[16];
    uint32_t version;
    uint32_t total_size;
    uint32_t num_parts;
};

constexpr size_t kContainerHeaderSize = 32;

// Part chunk header (8 bytes)
struct PartChunkHeader {
    uint32_t fourcc;
    uint32_t size;
};

struct PartInfo {
    uint32_t fourcc;
    uint32_t offset;
    uint32_t size;
    uint8_t part_hash[16];
};

struct ParsedPart {
    uint32_t fourcc;
    uint32_t offset;
    uint32_t size;
    std::vector<uint8_t> payload;
};

// Result codes
enum class RewriteResult : int32_t {
    Success = 0,
    FileNotFound = -1,
    InvalidContainer = -2,
    DxcLoadFailed = -3,
    ValidatorCreateFailed = -4,
    ValidationFailed = -5,
    Psv0NotFound = -6,
    MetadataNotFound = -7,
    RewriteFailed = -8,
    UnsupportedWaveOp = -9,
    DisassembleFailed = -10,
    AssembleFailed = -11,
    ContainerBuildFailed = -12,
    NoWaveSizeTag = -13,
    WrongShape = -14,
    NoOpAlreadyCompatible = -15,
    ValVerNewer = -16,  // dxil.dll validator version or shader DXIL version is newer than expected (unsupported feature set)
};

// WaveSize rewrite outcome
enum class WaveSizeRewriteOutcome {
    Changed,
    NoOpAlreadyCompatible,
    NoWaveSizeTag,
    WrongShape,
};

struct RewriteOptions {
    bool enable_deny_list = true;
    uint32_t target_wave_size = 32;
    // Two explicit DLL paths/roles:
    // dxcompiler.dll -> IDxcUtils, IDxcCompiler3::Disassemble, IDxcAssembler, IDxcContainerBuilder
    // dxil.dll -> IDxcValidator::Validate
    std::string dxcompiler_dll_path = "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/dxcompiler.dll";
    std::string dxil_dll_path = "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/dxil.dll";
};

struct ValidationResult {
    RewriteResult result;
    std::string error_message;
    std::vector<uint8_t> validated_blob;  // Re-signed container
    WaveSizeRewriteOutcome wave_size_outcome = WaveSizeRewriteOutcome::NoWaveSizeTag;
};

struct WaveOpScanResult {
    bool has_unsafe_wave_ops = false;
    std::vector<std::string> unsafe_ops_found;
};

// FourCC codes
constexpr uint32_t FourCC(const char* s) {
    return (static_cast<uint32_t>(static_cast<uint8_t>(s[0])) << 0) |
           (static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(s[3])) << 24);
}

constexpr uint32_t kDxilFourCC = FourCC("DXIL");
constexpr uint32_t kDxbcFourCC = FourCC("DXBC");
constexpr uint32_t kPsv0FourCC = FourCC("PSV0");
constexpr uint32_t kShdrFourCC = FourCC("SHDR");
constexpr uint32_t kStatFourCC = FourCC("STAT");
constexpr uint32_t kRdrxFourCC = FourCC("RDRX");
constexpr uint32_t kRts0FourCC = FourCC("RTS0");

// Public API
class DxilRewriter {
public:
    explicit DxilRewriter(const RewriteOptions& opts = RewriteOptions{});
    ~DxilRewriter();

    // Non-copyable, movable
    DxilRewriter(const DxilRewriter&) = delete;
    DxilRewriter& operator=(const DxilRewriter&) = delete;
    DxilRewriter(DxilRewriter&&) noexcept;
    DxilRewriter& operator=(DxilRewriter&&) noexcept;

    // Load dxcompiler.dll + dxil.dll and get DxcCreateInstance
    RewriteResult Initialize();

    // Step B1: No-op validator round-trip (identity test)
    ValidationResult ValidateRoundTrip(std::span<const uint8_t> dxil_container);

    // Step B2: Static deny-list scan (fail closed) on disassembled .ll text
    WaveOpScanResult ScanForUnsafeWaveOps(std::span<const uint8_t> dxil_container);

    // Step B3: Rewrite WaveSize 64 -> 32 via disassemble -> edit -> assemble -> validate/sign
    RewriteResult RewriteWaveSize(const std::string& input_path, const std::string& output_path);

    // Step B3 internal: rewrite in-memory
    ValidationResult RewriteWaveSizeInMemory(std::vector<uint8_t> dxil_container);

    // Disassemble DXIL container to LLVM IR text (for debugging)
    std::string Disassemble(std::span<const uint8_t> dxil_container);

    // For testing: get utils
    IDxcUtils* GetUtilsForTest();

    // Get utils (public)
    IDxcUtils* GetUtils() { return GetUtilsForTest(); }

private:
    struct Impl;
    std::unique_ptr<Impl> pimpl_;
};

// Container parsing functions (kept for PSV0/RTS0 inspection in B2/B3)
bool ParseContainer(const uint8_t* data, size_t size, ContainerHeader* out_hdr);
std::vector<ParsedPart> ParseAllParts(const uint8_t* data, size_t size);
std::vector<uint8_t> RebuildContainer(const ContainerHeader& hdr, const std::vector<ParsedPart>& parts);
bool PatchPsv0WaveLaneFields(std::vector<uint8_t>& psv0_payload, uint32_t new_wave_size);
const PartInfo* FindPart(const uint8_t* data, size_t size, uint32_t fourcc);
const uint8_t* GetPartData(const uint8_t* data, size_t size, const PartInfo* part, bool is_dxbc);

// Parse !dx.valver metadata from LLVM IR
// Returns pair of (major, minor) or (0, 0) if not found
std::pair<uint32_t, uint32_t> ParseDxValVer(const std::string& llvm_ir);

} // namespace dxil