#include "dxil_rewriter.hpp"
#include <vector>
#include <string>
#include <string_view>
#include <cstring>
#include <algorithm>
#include <memory>

namespace dxil {

// ============================================================================
// Safe COM blob wrapper using IDxcUtils::CreateBlob (proper lifetime)
// ============================================================================
struct ComBlob {
    IDxcBlob* blob = nullptr;

    ComBlob() = default;
    explicit ComBlob(IDxcBlob* b) : blob(b) {}
    ~ComBlob() { if (blob) blob->Release(); }

    ComBlob(const ComBlob&) = delete;
    ComBlob& operator=(const ComBlob&) = delete;

    ComBlob(ComBlob&& other) noexcept : blob(other.blob) { other.blob = nullptr; }
    ComBlob& operator=(ComBlob&& other) noexcept {
        if (blob) blob->Release();
        blob = other.blob;
        other.blob = nullptr;
        return *this;
    }

    IDxcBlob* get() const { return blob; }
    IDxcBlob* release() { IDxcBlob* b = blob; blob = nullptr; return b; }
    void reset(IDxcBlob* b = nullptr) { if (blob) blob->Release(); blob = b; }

    // Create from copied data (safe lifetime) - uses CreateBlob with codePage=0 (binary)
    static ComBlob CreateCopy(IDxcUtils* utils, std::span<const uint8_t> data) {
        ComBlob result;
        if (utils) {
            IDxcBlobEncoding* b = nullptr;
            HRESULT hr = utils->CreateBlob(data.data(), static_cast<UINT32>(data.size()), 0, &b);
            if (SUCCEEDED(hr)) {
                result.reset(b);  // IDxcBlobEncoding inherits from IDxcBlob
            }
        }
        return result;
    }
};

// ============================================================================
// Operation result wrapper
// ============================================================================
struct ComOpResult {
    IDxcOperationResult* res = nullptr;

    ComOpResult() = default;
    explicit ComOpResult(IDxcOperationResult* r) : res(r) {}
    ~ComOpResult() { if (res) res->Release(); }

    ComOpResult(const ComOpResult&) = delete;
    ComOpResult& operator=(const ComOpResult&) = delete;

    ComOpResult(ComOpResult&& other) noexcept : res(other.res) { other.res = nullptr; }
    ComOpResult& operator=(ComOpResult&& other) noexcept {
        if (res) res->Release();
        res = other.res;
        other.res = nullptr;
        return *this;
    }

    IDxcOperationResult* get() const { return res; }
    IDxcOperationResult* operator->() const { return res; }  // for ->GetStatus() etc.
    void reset(IDxcOperationResult* r = nullptr) { if (res) res->Release(); res = r; }
};

// ============================================================================
// DxcBlob wrapper with ->
// ============================================================================
struct ComBlobPtr {
    IDxcBlob* blob = nullptr;

    ComBlobPtr() = default;
    explicit ComBlobPtr(IDxcBlob* b) : blob(b) {}
    ~ComBlobPtr() { if (blob) blob->Release(); }

    ComBlobPtr(const ComBlobPtr&) = delete;
    ComBlobPtr& operator=(const ComBlobPtr&) = delete;

    ComBlobPtr(ComBlobPtr&& other) noexcept : blob(other.blob) { other.blob = nullptr; }
    ComBlobPtr& operator=(ComBlobPtr&& other) noexcept {
        if (blob) blob->Release();
        blob = other.blob;
        other.blob = nullptr;
        return *this;
    }

    IDxcBlob* get() const { return blob; }
    IDxcBlob* operator->() const { return blob; }
    void reset(IDxcBlob* b = nullptr) { if (blob) blob->Release(); blob = b; }
};

// ============================================================================
// DxcValidatorImpl - loads dxil.dll, provides Validate
// ============================================================================
struct DxcValidatorImpl {
    HMODULE dxil_dll_ = nullptr;
    using DxcCreateInstanceFn = HRESULT(WINAPI*)(const GUID&, const GUID&, void**);
    DxcCreateInstanceFn create_instance_ = nullptr;
    IDxcValidator* validator_ = nullptr;
    uint32_t validator_version_major_ = 0;
    uint32_t validator_version_minor_ = 0;

    ~DxcValidatorImpl() {
        if (validator_) {
            validator_->Release();
            validator_ = nullptr;
        }
        if (dxil_dll_) {
            FreeLibrary(dxil_dll_);
            dxil_dll_ = nullptr;
        }
    }

    RewriteResult Load(const std::string& dll_path) {
        dxil_dll_ = LoadLibraryA(dll_path.c_str());
        if (!dxil_dll_) {
            return RewriteResult::DxcLoadFailed;
        }

        auto proc = GetProcAddress(dxil_dll_, "DxcCreateInstance");
        if (!proc) {
            return RewriteResult::DxcLoadFailed;
        }
        create_instance_ = reinterpret_cast<DxcCreateInstanceFn>(reinterpret_cast<void*>(proc));

        // Official GUIDs from dxcapi.h (Windows SDK 10.0.26100.0)
        // kCLSID_DxcValidator = {8CA3E215-F728-4CF3-8CDD-88AF917587A1} (class ID for DxcCreateInstance)
        // kIID_IDxcValidator = {A6E82BD2-1FD7-4826-9811-2857E797F49A} (interface ID from CROSS_PLATFORM_UUIDOF)
        static const GUID kCLSID_DxcValidator = {0x8ca3e215, 0xf728, 0x4cf3, {0x8c, 0xdd, 0x88, 0xaf, 0x91, 0x75, 0x87, 0xa1}};
        static const GUID kIID_IDxcValidator = {0xa6e82bd2, 0x1fd7, 0x4826, {0x98, 0x11, 0x28, 0x57, 0xe7, 0x97, 0xf4, 0x9a}};

        HRESULT hr = create_instance_(kCLSID_DxcValidator, kIID_IDxcValidator, reinterpret_cast<void**>(&validator_));
        if (FAILED(hr) || !validator_) {
            return RewriteResult::ValidatorCreateFailed;
        }

        // Query kIID_IDxcVersionInfo to get runtime validator version
        // {0xb04f5b50, 0x2059, 0x4f12, {0xa8, 0xff, 0xa1, 0xe0, 0xcd, 0xe1, 0xcc, 0x7e}}
        static const GUID kIID_IDxcVersionInfo = {0xb04f5b50, 0x2059, 0x4f12, {0xa8, 0xff, 0xa1, 0xe0, 0xcd, 0xe1, 0xcc, 0x7e}};
        IDxcVersionInfo* version_info = nullptr;
        hr = validator_->QueryInterface(kIID_IDxcVersionInfo, reinterpret_cast<void**>(&version_info));
        if (SUCCEEDED(hr) && version_info) {
            version_info->GetVersion(&validator_version_major_, &validator_version_minor_);
            version_info->Release();
        }

        return RewriteResult::Success;
    }

    ValidationResult Validate(IDxcBlob* blob) {
        ValidationResult result;
        result.result = RewriteResult::ValidationFailed;

        ComOpResult op_result;
        HRESULT hr = validator_->Validate(blob, DxcValidatorFlags_Default, &op_result.res);
        if (FAILED(hr) || !op_result.get()) {
            result.error_message = "IDxcValidator::Validate failed";
            return result;
        }

        HRESULT status = E_FAIL;
        hr = op_result->GetStatus(&status);
        if (FAILED(hr) || FAILED(status)) {
            IDxcBlobEncoding* error_blob = nullptr;
            if (SUCCEEDED(op_result->GetErrorBuffer(&error_blob)) && error_blob) {
                result.error_message = std::string(
                    static_cast<const char*>(error_blob->GetBufferPointer()),
                    error_blob->GetBufferSize()
                );
                error_blob->Release();
            } else {
                result.error_message = "Validation failed with HRESULT: 0x" + std::to_string(status);
            }
            return result;
        }

        // Get signed result (flags=Default -> new blob, input untouched)
        ComBlob result_blob;
        hr = op_result->GetResult(&result_blob.blob);
        if (SUCCEEDED(hr) && result_blob.get()) {
            result.result = RewriteResult::Success;
            const void* ptr = result_blob.get()->GetBufferPointer();
            SIZE_T sz = result_blob.get()->GetBufferSize();
            result.validated_blob.assign(
                static_cast<const uint8_t*>(ptr),
                static_cast<const uint8_t*>(ptr) + sz
            );
        }

        return result;
    }
};

// ============================================================================
// DxcCompilerImpl - loads dxcompiler.dll, provides Disassemble, Assemble, Utils
// ============================================================================
struct DxcCompilerImpl {
    HMODULE dxcompiler_dll_ = nullptr;
    using DxcCreateInstanceFn = HRESULT(WINAPI*)(const GUID&, const GUID&, void**);
    DxcCreateInstanceFn create_instance_ = nullptr;
    IDxcUtils* utils_ = nullptr;
    IDxcCompiler3* compiler3_ = nullptr;
    IDxcAssembler* assembler_ = nullptr;
    IDxcContainerBuilder* container_builder_ = nullptr;

    ~DxcCompilerImpl() {
        if (compiler3_) { compiler3_->Release(); compiler3_ = nullptr; }
        if (utils_) { utils_->Release(); utils_ = nullptr; }
        if (assembler_) { assembler_->Release(); assembler_ = nullptr; }
        if (container_builder_) { container_builder_->Release(); container_builder_ = nullptr; }
        if (dxcompiler_dll_) {
            FreeLibrary(dxcompiler_dll_);
            dxcompiler_dll_ = nullptr;
        }
    }

    IDxcContainerBuilder* ContainerBuilder() { return container_builder_; }

    RewriteResult Load(const std::string& dll_path) {
        dxcompiler_dll_ = LoadLibraryA(dll_path.c_str());
        if (!dxcompiler_dll_) {
            return RewriteResult::DxcLoadFailed;
        }

        auto proc = GetProcAddress(dxcompiler_dll_, "DxcCreateInstance");
        if (!proc) {
            return RewriteResult::DxcLoadFailed;
        }
        create_instance_ = reinterpret_cast<DxcCreateInstanceFn>(reinterpret_cast<void*>(proc));

        // Official GUIDs from dxcapi.h (Windows SDK 10.0.26100.0) - CROSS_PLATFORM_UUIDOF values
        // kCLSID_DxcLibrary = {6245D6AF-66E0-48FD-80B4-4D271796748C} (kCLSID_DxcUtils = kCLSID_DxcLibrary)
        // kCLSID_DxcCompiler = {73E22D93-E6CE-47F3-B5BF-F0664F39C1B0}
        // CROSS_PLATFORM_UUIDOF(IDxcUtils, "4605C4CB-2019-492A-ADA4-65F20BB7D67F") -- interface ID
        // CROSS_PLATFORM_UUIDOF(IDxcCompiler3, "228B4687-5A6A-4730-900C-9702B2203F54") -- created via kCLSID_DxcCompiler
        // CROSS_PLATFORM_UUIDOF(IDxcContainerBuilder, "334B1F50-2292-4B35-99A1-25588D8C17FE")
        // kCLSID_DxcAssembler = {D728DB68-F903-4F80-94CD-DCCF76EC7151}
        // CROSS_PLATFORM_UUIDOF(IDxcAssembler, "091F7A26-1C1F-4948-904B-E6E3A8A771D5")
        static const GUID kCLSID_DxcLibrary = {0x6245d6af, 0x66e0, 0x48fd, {0x80, 0xb4, 0x4d, 0x27, 0x17, 0x96, 0x74, 0x8c}};
        static const GUID kCLSID_DxcUtils = kCLSID_DxcLibrary;
        static const GUID kIID_IDxcUtils = {0x4605c4cb, 0x2019, 0x492a, {0xad, 0xa4, 0x65, 0xf2, 0x0b, 0xb7, 0xd6, 0x7f}};

        static const GUID kCLSID_DxcCompiler = {0x73e22d93, 0xe6ce, 0x47f3, {0xb5, 0xbf, 0xf0, 0x66, 0x4f, 0x39, 0xc1, 0xb0}};
        static const GUID kIID_IDxcCompiler3 = {0x228b4687, 0x5a6a, 0x4730, {0x90, 0x0c, 0x97, 0x02, 0xb2, 0x20, 0x3f, 0x54}};

        static const GUID kCLSID_DxcAssembler = {0xd728db68, 0xf903, 0x4f80, {0x94, 0xcd, 0xdc, 0xcf, 0x76, 0xec, 0x71, 0x51}};
        static const GUID kIID_IDxcAssembler = {0x091f7a26, 0x1c1f, 0x4948, {0x90, 0x4b, 0xe6, 0xe3, 0xa8, 0xa7, 0x71, 0xd5}};

        // Create utils - try kCLSID_DxcUtils (which equals kCLSID_DxcLibrary)
        HRESULT hr = create_instance_(kCLSID_DxcUtils, kIID_IDxcUtils, reinterpret_cast<void**>(&utils_));
        if (FAILED(hr) || !utils_) {
            // Some versions use the IID as the CLSID
            hr = create_instance_(kIID_IDxcUtils, kIID_IDxcUtils, reinterpret_cast<void**>(&utils_));
            if (FAILED(hr) || !utils_) {
                return RewriteResult::DxcLoadFailed;
            }
        }

        // Get compiler3 via DxcCreateInstance with kCLSID_DxcCompiler (per dxcapi.h)
        hr = create_instance_(kCLSID_DxcCompiler, kIID_IDxcCompiler3, reinterpret_cast<void**>(&compiler3_));
        if (FAILED(hr) || !compiler3_) {
            return RewriteResult::DxcLoadFailed;
        }

        // Get assembler
        hr = create_instance_(kCLSID_DxcAssembler, kIID_IDxcAssembler, reinterpret_cast<void**>(&assembler_));
        if (FAILED(hr) || !assembler_) {
            return RewriteResult::DxcLoadFailed;
        }

        // Get container builder for RTS0 preservation
        static const GUID kCLSID_DxcContainerBuilder = {0x334b1f50, 0x2292, 0x4b35, {0x99, 0xa1, 0x25, 0x58, 0x8d, 0x8c, 0x17, 0xfe}};
        static const GUID kIID_IDxcContainerBuilder = {0x334b1f50, 0x2292, 0x4b35, {0x99, 0xa1, 0x25, 0x58, 0x8d, 0x8c, 0x17, 0xfe}};
        hr = create_instance_(kCLSID_DxcContainerBuilder, kIID_IDxcContainerBuilder, reinterpret_cast<void**>(&container_builder_));
        // Container builder is optional - not all DXC versions have it

        return RewriteResult::Success;
    }

    // Disassemble DXIL container -> LLVM IR text
    std::string Disassemble(IDxcBlob* blob) {
        ComOpResult result;
        DxcBuffer buffer;
        buffer.Ptr = blob->GetBufferPointer();
        buffer.Size = blob->GetBufferSize();
        buffer.Encoding = 0;

        static const GUID kIID_IDxcOperationResult = {0xcedb484a, 0xd4e9, 0x445a, {0xb9, 0x91, 0xca, 0x21, 0xca, 0x15, 0x7d, 0xc2}};

        HRESULT hr = compiler3_->Disassemble(&buffer, kIID_IDxcOperationResult, reinterpret_cast<void**>(&result.res));
        if (FAILED(hr) || !result.get()) {
            return "";
        }

        HRESULT status = E_FAIL;
        hr = result->GetStatus(&status);
        if (FAILED(hr) || FAILED(status)) {
            return "";
        }

        ComBlobPtr output;
        hr = result->GetResult(reinterpret_cast<IDxcBlob**>(&output.blob));
        if (FAILED(hr) || !output.get()) {
            return "";
        }

        const char* ptr = static_cast<const char*>(output->GetBufferPointer());
        SIZE_T sz = output->GetBufferSize();
        std::string ir(ptr, sz);
        // DEBUG: Print first 2000 chars of disassembled IR
        // printf("DEBUG Disassemble: %zu bytes, first 500: %.*s\n", sz, (int)std::min<size_t>(500, sz), ir.c_str());
        return ir;
    }

    // Assemble LLVM IR text -> DXIL container (unsigned)
    ComBlob Assemble(IDxcBlob* source_blob) {
        ComOpResult result;
        HRESULT hr = assembler_->AssembleToContainer(source_blob, &result.res);
        if (FAILED(hr) || !result.get()) return ComBlob();

        HRESULT status = E_FAIL;
        hr = result->GetStatus(&status);
        if (FAILED(hr) || FAILED(status)) {
            return ComBlob();
        }

        ComBlob output;
        hr = result->GetResult(&output.blob);
        if (FAILED(hr) || !output.get()) return ComBlob();

        return output;
    }

    IDxcUtils* Utils() { return utils_; }
    IDxcAssembler* Assembler() { return assembler_; }
};

// ============================================================================
// LLVM IR text editing for WaveSize rewrite (B3)
// ============================================================================

// Structural walk to find and rewrite WaveSize metadata
// Returns: Changed, NoOpAlreadyCompatible, NoWaveSizeTag, WrongShape
static WaveSizeRewriteOutcome RewriteWaveSizeInLLVM(std::string& llvm_ir, uint32_t target_wave_size) {
    // Step 1: Find max metadata ID by scanning for "!N = "
    uint32_t max_id = 0;
    size_t pos = 0;
    while ((pos = llvm_ir.find("!", pos)) != std::string::npos) {
        size_t id_start = pos + 1;
        size_t id_end = id_start;
        while (id_end < llvm_ir.size() && std::isdigit(llvm_ir[id_end])) id_end++;
        if (id_end > id_start) {
            // Check if this is a definition "!N = "
            if (id_end < llvm_ir.size() && llvm_ir[id_end] == ' ') {
                uint32_t id = std::stoul(llvm_ir.substr(id_start, id_end - id_start));
                if (id > max_id) max_id = id;
            }
        }
        pos = id_end;
    }

    // Step 2: Find !dx.entryPoints = !{!<ep>}
    size_t entry_points_pos = llvm_ir.find("!dx.entryPoints = ");
    if (entry_points_pos == std::string::npos) {
        return WaveSizeRewriteOutcome::NoWaveSizeTag;
    }

    // Find the entry point metadata reference: !{!<ep>}
    size_t brace_open = llvm_ir.find('{', entry_points_pos);
    size_t brace_close = llvm_ir.find('}', brace_open);
    if (brace_open == std::string::npos || brace_close == std::string::npos) {
        return WaveSizeRewriteOutcome::WrongShape;
    }

    std::string ep_list = llvm_ir.substr(brace_open + 1, brace_close - brace_open - 1);
    // Find last !<ep> in the list
    size_t ep_ref_pos = 0;
    std::string ep_metadata_ref;
    while ((ep_ref_pos = ep_list.find("!", ep_ref_pos)) != std::string::npos) {
        size_t ep_id_start = ep_ref_pos + 1;
        size_t ep_id_end = ep_id_start;
        while (ep_id_end < ep_list.size() && std::isdigit(ep_list[ep_id_end])) ep_id_end++;
        if (ep_id_end > ep_id_start) {
            ep_metadata_ref = "!" + ep_list.substr(ep_id_start, ep_id_end - ep_id_start);
        }
        ep_ref_pos = ep_id_end;
    }
    if (ep_metadata_ref.empty()) {
        return WaveSizeRewriteOutcome::WrongShape;
    }

    // Step 3: Find the entry point metadata definition: !<ep> = !{ ... !<props> }
    std::string ep_def_search = ep_metadata_ref + " = ";
    size_t ep_def_pos = llvm_ir.find(ep_def_search);
    if (ep_def_pos == std::string::npos) {
        return WaveSizeRewriteOutcome::WrongShape;
    }

    // Find the entry point's metadata body
    size_t ep_brace_open = llvm_ir.find('{', ep_def_pos);
    size_t ep_brace_close = llvm_ir.find('}', ep_brace_open);
    if (ep_brace_open == std::string::npos || ep_brace_close == std::string::npos) {
        return WaveSizeRewriteOutcome::WrongShape;
    }

    std::string ep_body = llvm_ir.substr(ep_brace_open + 1, ep_brace_close - ep_brace_open - 1);

    // Step 4: Find the properties metadata reference in the entry point body (last !<N>)
    std::string props_metadata_ref;
    size_t props_ref_pos = 0;
    while ((props_ref_pos = ep_body.find("!", props_ref_pos)) != std::string::npos) {
        size_t p_id_start = props_ref_pos + 1;
        size_t p_id_end = p_id_start;
        while (p_id_end < ep_body.size() && std::isdigit(ep_body[p_id_end])) p_id_end++;
        if (p_id_end > p_id_start) {
            props_metadata_ref = "!" + ep_body.substr(p_id_start, p_id_end - p_id_start);
        }
        props_ref_pos = p_id_end;
    }
    if (props_metadata_ref.empty()) {
        return WaveSizeRewriteOutcome::WrongShape;
    }

    // Step 5: Find the properties metadata definition: !<props> = !{ i32 tag, !<node>, ... }
    std::string props_def_search = props_metadata_ref + " = ";
    size_t props_def_pos = llvm_ir.find(props_def_search);
    if (props_def_pos == std::string::npos) {
        return WaveSizeRewriteOutcome::WrongShape;
    }

    size_t props_brace_open = llvm_ir.find('{', props_def_pos);
    size_t props_brace_close = llvm_ir.find('}', props_brace_open);
    if (props_brace_open == std::string::npos || props_brace_close == std::string::npos) {
        return WaveSizeRewriteOutcome::WrongShape;
    }

    std::string props_body = llvm_ir.substr(props_brace_open + 1, props_brace_close - props_brace_open - 1);

    // Step 6: Scan properties body for tag 11 and tag 23 key-value pairs
    // Format: "i32 11, !<node>" or "i32 23, !<node>"
    bool found_tag_11 = false;
    bool found_tag_23 = false;
    std::string tag11_node_ref;
    std::string tag23_node_ref;
    bool tag11_already_correct = false;
    bool tag23_already_correct = false;

    size_t scan_pos = 0;
    while ((scan_pos = props_body.find("i32 ", scan_pos)) != std::string::npos) {
        size_t tag_val_start = scan_pos + 4;
        size_t tag_val_end = tag_val_start;
        while (tag_val_end < props_body.size() && std::isdigit(props_body[tag_val_end])) tag_val_end++;
        if (tag_val_end > tag_val_start) {
            std::string tag_str = props_body.substr(tag_val_start, tag_val_end - tag_val_start);
            uint32_t tag = std::stoul(tag_str);

            if (tag == 11 || tag == 23) {
                // Find the metadata node reference after this tag
                // LLVM IR format: "i32 11, !7" - comma comes before !
                size_t comma_pos = props_body.find(',', tag_val_end);
                size_t search_start = (comma_pos != std::string::npos) ? comma_pos + 1 : tag_val_end;
                size_t node_ref_pos = props_body.find("!", search_start);
                if (node_ref_pos != std::string::npos) {
                    size_t node_id_start = node_ref_pos + 1;
                    size_t node_id_end = node_id_start;
                    while (node_id_end < props_body.size() && std::isdigit(props_body[node_id_end])) node_id_end++;
                    if (node_id_end > node_id_start) {
                        std::string node_ref = "!" + props_body.substr(node_id_start, node_id_end - node_id_start);
                        if (tag == 11) {
                            found_tag_11 = true;
                            tag11_node_ref = node_ref;
                        } else {
                            found_tag_23 = true;
                            tag23_node_ref = node_ref;
                        }
                    }
                }
            }
        }
        scan_pos = tag_val_end;
    }

    if (!found_tag_11 && !found_tag_23) {
        return WaveSizeRewriteOutcome::NoWaveSizeTag;
    }

    bool any_changed = false;

    // Helper lambda to find a metadata node definition and check/modify it
    auto process_metadata_node = [&](const std::string& node_ref, uint32_t tag, uint32_t target_w, bool& already_correct) -> bool {
        std::string node_def_search = node_ref + " = ";
        size_t node_def_pos = llvm_ir.find(node_def_search);
        if (node_def_pos == std::string::npos) return false;

        size_t node_brace_open = llvm_ir.find('{', node_def_pos);
        size_t node_brace_close = llvm_ir.find('}', node_brace_open);
        if (node_brace_open == std::string::npos || node_brace_close == std::string::npos) return false;

        std::string node_content = llvm_ir.substr(node_brace_open + 1, node_brace_close - node_brace_open - 1);

        if (tag == 11) {
            // Tag 11: expect !{i32 W}
            size_t val_pos = node_content.find("i32 ");
            if (val_pos != std::string::npos) {
                size_t val_start = val_pos + 4;
                size_t val_end = val_start;
                while (val_end < node_content.size() && std::isdigit(node_content[val_end])) val_end++;
                if (val_end > val_start) {
                    std::string old_val = node_content.substr(val_start, val_end - val_start);
                    uint32_t current_w = std::stoul(old_val);
                    if (current_w == target_w) {
                        already_correct = true;
                        return false;
                    }
                    // Replace in place: construct new node content (keep braces)
                    std::string new_node_content = node_content.substr(0, val_start) + std::to_string(target_w) + node_content.substr(val_end);
                    std::string new_node_def = node_ref + " = !{" + new_node_content + "}";
                    std::string old_node_def = llvm_ir.substr(node_def_pos, node_brace_close - node_def_pos + 1);
                    llvm_ir.replace(node_def_pos, old_node_def.size(), new_node_def);
                    return true;
                }
            }
        } else if (tag == 23) {
            // Tag 23: expect !{i32 min, i32 max, i32 pref}
            // Check if already compatible
            std::vector<uint32_t> values;
            size_t vpos = 0;
            while ((vpos = node_content.find("i32 ", vpos)) != std::string::npos) {
                size_t vstart = vpos + 4;
                size_t vend = vstart;
                while (vend < node_content.size() && std::isdigit(node_content[vend])) vend++;
                if (vend > vstart) {
                    values.push_back(std::stoul(node_content.substr(vstart, vend - vstart)));
                }
                vpos = vend;
            }
            if (values.size() >= 3) {
                if (values[0] <= target_w && target_w <= values[1]) {
                    already_correct = true;
                    return false;
                }
                // Replace with new range node
                std::string new_node_content = "!{i32 " + std::to_string(target_w) + ", i32 " + std::to_string(target_w) + ", i32 0}";
                std::string new_node_def = node_ref + " = " + new_node_content;
                std::string old_node_def = llvm_ir.substr(node_def_pos, node_brace_close - node_def_pos + 1);
                llvm_ir.replace(node_def_pos, old_node_def.size(), new_node_def);
                return true;
            }
        }
        return false;
    };

    // Process tag 11
    if (found_tag_11) {
        bool tag11_changed = process_metadata_node(tag11_node_ref, 11, target_wave_size, tag11_already_correct);
        any_changed |= tag11_changed;
    }

    // Process tag 23
    if (found_tag_23) {
        bool tag23_changed = process_metadata_node(tag23_node_ref, 23, target_wave_size, tag23_already_correct);
        any_changed |= tag23_changed;
    }

    if (any_changed) {
        return WaveSizeRewriteOutcome::Changed;
    }
    if (tag11_already_correct || tag23_already_correct) {
        return WaveSizeRewriteOutcome::NoOpAlreadyCompatible;
    }
    return WaveSizeRewriteOutcome::WrongShape;
}

// B2 Deny-list: scan LLVM IR for @dx.op.wave* calls (prefix match)
static WaveOpScanResult ScanLLVMForUnsafeWaveOps(const std::string& llvm_ir) {
    WaveOpScanResult result;

    const std::string prefix = "@dx.op.wave";
    size_t pos = 0;
    while ((pos = llvm_ir.find(prefix, pos)) != std::string::npos) {
        // Extract full symbol name
        size_t end = pos + prefix.size();
        while (end < llvm_ir.size() && (std::isalnum(llvm_ir[end]) || llvm_ir[end] == '_' || llvm_ir[end] == '.')) {
            end++;
        }
        std::string op = llvm_ir.substr(pos, end - pos);

        // Avoid duplicates
        if (std::find(result.unsafe_ops_found.begin(), result.unsafe_ops_found.end(), op) == result.unsafe_ops_found.end()) {
            result.unsafe_ops_found.push_back(op);
            result.has_unsafe_wave_ops = true;
        }
        pos = end;
    }

    return result;
}

// ============================================================================
// DxilRewriter implementation
// ============================================================================

struct DxilRewriter::Impl {
    RewriteOptions options_;
    DxcValidatorImpl dxc_validator_;
    DxcCompilerImpl dxc_compiler_;
    bool initialized_ = false;

    Impl(const RewriteOptions& opts) : options_(opts) {}

    RewriteResult Initialize() {
        if (initialized_) return RewriteResult::Success;

        // Load dxil.dll for validator (fail hard if missing)
        RewriteResult vr = dxc_validator_.Load(options_.dxil_dll_path);
        if (vr != RewriteResult::Success) return vr;

        // Load dxcompiler.dll for disassemble/assemble
        vr = dxc_compiler_.Load(options_.dxcompiler_dll_path);
        if (vr != RewriteResult::Success) return vr;

        initialized_ = true;
        return RewriteResult::Success;
    }

    ValidationResult ValidateRoundTrip(std::span<const uint8_t> dxil_container) {
        IDxcUtils* utils = dxc_compiler_.Utils();
        ComBlob blob = ComBlob::CreateCopy(utils, dxil_container);
        if (!blob.get()) {
            ValidationResult result;
            result.result = RewriteResult::ValidationFailed;
            result.error_message = "Failed to create blob";
            return result;
        }
        return dxc_validator_.Validate(blob.get());
    }

    WaveOpScanResult ScanForUnsafeWaveOps(std::span<const uint8_t> dxil_container) {
        // B2: Disassemble and scan .ll text
        ComBlob blob = ComBlob::CreateCopy(dxc_compiler_.Utils(), dxil_container);
        if (!blob.get()) {
            WaveOpScanResult result;
            result.has_unsafe_wave_ops = true;
            result.unsafe_ops_found.push_back("disassemble_failed");
            return result;
        }

        std::string llvm_ir = dxc_compiler_.Disassemble(blob.get());
        if (llvm_ir.empty()) {
            WaveOpScanResult result;
            result.has_unsafe_wave_ops = true;
            result.unsafe_ops_found.push_back("disassemble_failed");
            return result;
        }

        // If deny-list disabled, skip scan
        if (!options_.enable_deny_list) {
            return WaveOpScanResult{};
        }

        // Scan for unsafe wave ops
        return ScanLLVMForUnsafeWaveOps(llvm_ir);
    }

    std::string Disassemble(std::span<const uint8_t> dxil_container) {
        ComBlob blob = ComBlob::CreateCopy(dxc_compiler_.Utils(), dxil_container);
        if (!blob.get()) {
            return "";
        }
        return dxc_compiler_.Disassemble(blob.get());
    }

    ValidationResult RewriteWaveSizeInMemory(std::vector<uint8_t> dxil_container) {
        // Step 1: Check deny list
        WaveOpScanResult scan = ScanForUnsafeWaveOps(dxil_container);
        if (options_.enable_deny_list && scan.has_unsafe_wave_ops) {
            ValidationResult result;
            result.result = RewriteResult::UnsupportedWaveOp;
            result.error_message = "Unsafe wave ops detected: ";
            for (const auto& op : scan.unsafe_ops_found) {
                result.error_message += op + " ";
            }
            return result;
        }

        // Step 2: Disassemble to LLVM IR
        ComBlob input_blob = ComBlob::CreateCopy(dxc_compiler_.Utils(), dxil_container);
        if (!input_blob.get()) {
            ValidationResult result;
            result.result = RewriteResult::DisassembleFailed;
            result.error_message = "Failed to create input blob";
            return result;
        }

        std::string llvm_ir = dxc_compiler_.Disassemble(input_blob.get());
        if (llvm_ir.empty()) {
            ValidationResult result;
            result.result = RewriteResult::DisassembleFailed;
            result.error_message = "Disassemble failed or empty output";
            return result;
        }

        // Step 3: Rewrite WaveSize in LLVM IR (structural walk)
        WaveSizeRewriteOutcome outcome = RewriteWaveSizeInLLVM(llvm_ir, options_.target_wave_size);

        if (outcome == WaveSizeRewriteOutcome::NoWaveSizeTag) {
            ValidationResult result;
            result.result = RewriteResult::NoWaveSizeTag;
            result.error_message = "No WaveSize metadata tag (11 or 23) found in shader";
            return result;
        }
        if (outcome == WaveSizeRewriteOutcome::WrongShape) {
            ValidationResult result;
            result.result = RewriteResult::WrongShape;
            result.error_message = "WaveSize metadata found but has unexpected structure";
            return result;
        }
        if (outcome == WaveSizeRewriteOutcome::NoOpAlreadyCompatible) {
            // Already at target wave size - honest no-op contract: return NoOpAlreadyCompatible with empty validated_blob
            ValidationResult result;
            result.result = RewriteResult::NoOpAlreadyCompatible;
            result.wave_size_outcome = WaveSizeRewriteOutcome::NoOpAlreadyCompatible;
            result.validated_blob.clear();
            return result;
        }

        // Step 3b: ValVer guard - compare shader's !dx.valver against runtime validator version
        auto [shader_valver_major, shader_valver_minor] = ParseDxValVer(llvm_ir);
        if (shader_valver_major > 0 && dxc_validator_.validator_version_major_ > 0) {
            if (shader_valver_major > dxc_validator_.validator_version_major_ ||
                (shader_valver_major == dxc_validator_.validator_version_major_ && shader_valver_minor > dxc_validator_.validator_version_minor_)) {
                ValidationResult result;
                result.result = RewriteResult::ValVerNewer;
                result.error_message = "Shader DXIL version (" + std::to_string(shader_valver_major) + "." + std::to_string(shader_valver_minor)
                    + ") is newer than runtime validator version (" + std::to_string(dxc_validator_.validator_version_major_) + "." + std::to_string(dxc_validator_.validator_version_minor_) + ")";
                return result;
            }
        }

        // outcome == Changed: proceed with assemble and validate

        // Step 4: Assemble back to DXIL container (unsigned)
        ComBlob source_blob = ComBlob::CreateCopy(dxc_compiler_.Utils(), std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(llvm_ir.data()), llvm_ir.size()));
        if (!source_blob.get()) {
            ValidationResult result;
            result.result = RewriteResult::AssembleFailed;
            result.error_message = "Failed to create source blob for assemble";
            return result;
        }

        ComBlob assembled = dxc_compiler_.Assemble(source_blob.get());
        if (!assembled.get()) {
            ValidationResult result;
            result.result = RewriteResult::AssembleFailed;
            result.error_message = "AssembleToContainer failed";
            return result;
        }

        // Step 5: RTS0 preservation - documented limitation
        // IDxcContainerBuilder requires proper Load/AddPart/SerializeContainer flow with kCLSID_DxcContainerBuilder
        // {94134294-411f-4574-b4d0-8741e25240d2}. Current test fixtures don't contain RTS0 parts.
        // Embedded RTS0 (root table stream) is NOT preserved in rewritten containers.

        // Step 6: Validate and sign (B1) - this also re-signs the container
        ValidationResult result = dxc_validator_.Validate(assembled.get());
        if (result.result != RewriteResult::Success) {
            return result;
        }
        result.wave_size_outcome = WaveSizeRewriteOutcome::Changed;

        // Step 6: Audit check - compare assembled (pre-sign) vs validated (post-sign)
        // Only the 16-byte hash at offset 0x04 should differ
        const std::vector<uint8_t> pre_sign = assembled.get()->GetBufferPointer()
            ? std::vector<uint8_t>(static_cast<const uint8_t*>(assembled.get()->GetBufferPointer()),
                                   static_cast<const uint8_t*>(assembled.get()->GetBufferPointer()) + assembled.get()->GetBufferSize())
            : std::vector<uint8_t>();

        // Fail fast on size mismatch or empty pre_sign (guard hoisted before diff loop)
        if (pre_sign.empty() || result.validated_blob.size() != pre_sign.size()) {
            result.result = RewriteResult::ValidationFailed;
            result.error_message = "Digest audit failed: size mismatch (pre_sign=" + std::to_string(pre_sign.size())
                + ", validated=" + std::to_string(result.validated_blob.size()) + ")";
            return result;
        }

        int diff_count = 0;
        int hash_diff_count = 0;
        for (size_t i = 0; i < pre_sign.size(); ++i) {
            if (result.validated_blob[i] != pre_sign[i]) {
                diff_count++;
                if (i >= 0x04 && i < 0x14) {
                    hash_diff_count++;
                }
            }
        }
        // Must have differences ONLY in the 16-byte hash region (0x04-0x13), and at least one hash byte must differ
        if (hash_diff_count == 0 || diff_count != hash_diff_count) {
            result.result = RewriteResult::ValidationFailed;
            result.error_message = "Digest audit failed: unexpected byte differences (expected only 0x04-0x13 to differ, got "
                + std::to_string(hash_diff_count) + " in hash, " + std::to_string(diff_count) + " total)";
            return result;
        }

        return result;
    }
};

DxilRewriter::DxilRewriter(const RewriteOptions& opts) : pimpl_(std::make_unique<Impl>(opts)) {}

DxilRewriter::~DxilRewriter() = default;

DxilRewriter::DxilRewriter(DxilRewriter&&) noexcept = default;
DxilRewriter& DxilRewriter::operator=(DxilRewriter&&) noexcept = default;

RewriteResult DxilRewriter::Initialize() {
    return pimpl_->Initialize();
}

ValidationResult DxilRewriter::ValidateRoundTrip(std::span<const uint8_t> dxil_container) {
    return pimpl_->ValidateRoundTrip(dxil_container);
}

WaveOpScanResult DxilRewriter::ScanForUnsafeWaveOps(std::span<const uint8_t> dxil_container) {
    return pimpl_->ScanForUnsafeWaveOps(dxil_container);
}

ValidationResult DxilRewriter::RewriteWaveSizeInMemory(std::vector<uint8_t> dxil_container) {
    return pimpl_->RewriteWaveSizeInMemory(std::move(dxil_container));
}

std::string DxilRewriter::Disassemble(std::span<const uint8_t> dxil_container) {
    return pimpl_->Disassemble(dxil_container);
}

RewriteResult DxilRewriter::RewriteWaveSize(const std::string& input_path, const std::string& output_path) {
    // Read input file
    FILE* f = fopen(input_path.c_str(), "rb");
    if (!f) return RewriteResult::FileNotFound;

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    std::vector<uint8_t> container(size);
    if (fread(container.data(), 1, size, f) != static_cast<size_t>(size)) {
        fclose(f);
        return RewriteResult::InvalidContainer;
    }
    fclose(f);

    // Rewrite
    ValidationResult result = RewriteWaveSizeInMemory(std::move(container));
    if (result.result != RewriteResult::Success) {
        return result.result;
    }

    // Write output
    f = fopen(output_path.c_str(), "wb");
    if (!f) return RewriteResult::RewriteFailed;

    fwrite(result.validated_blob.data(), 1, result.validated_blob.size(), f);
    fclose(f);

    return RewriteResult::Success;
}

// Parse !dx.valver metadata from LLVM IR
// Returns pair of (major, minor) or (0, 0) if not found
// Handles both direct: !dx.valver = !{i32 M, i32 m}
// And indirected: !dx.valver = !{!N} where !N = !{i32 M, i32 m}
std::pair<uint32_t, uint32_t> ParseDxValVer(const std::string& llvm_ir) {
    // Look for !dx.valver =
    const std::string search = "!dx.valver = ";
    size_t pos = llvm_ir.find(search);
    if (pos == std::string::npos) {
        return {0, 0};
    }

    // Find the opening brace
    size_t brace_open = llvm_ir.find('{', pos);
    if (brace_open == std::string::npos) return {0, 0};

    // Find the closing brace
    size_t brace_close = llvm_ir.find('}', brace_open);
    if (brace_close == std::string::npos) return {0, 0};

    std::string body = llvm_ir.substr(brace_open + 1, brace_close - brace_open - 1);

    // Check if body starts with ! (indirected reference)
    size_t first_non_ws = body.find_first_not_of(" \t\r\n");
    if (first_non_ws != std::string::npos && body[first_non_ws] == '!') {
        // Indirected: !dx.valver = !{!N} -> follow the reference
        size_t ref_start = first_non_ws + 1;
        size_t ref_end = ref_start;
        while (ref_end < body.size() && std::isdigit(body[ref_end])) ref_end++;
        if (ref_end > ref_start) {
            std::string node_ref = "!" + body.substr(ref_start, ref_end - ref_start);
            // Find the node definition: !N = !{i32 M, i32 m}
            std::string node_def_search = node_ref + " = ";
            size_t node_def_pos = llvm_ir.find(node_def_search);
            if (node_def_pos != std::string::npos) {
                size_t node_brace_open = llvm_ir.find('{', node_def_pos);
                size_t node_brace_close = llvm_ir.find('}', node_brace_open);
                if (node_brace_open != std::string::npos && node_brace_close != std::string::npos) {
                    std::string node_body = llvm_ir.substr(node_brace_open + 1, node_brace_close - node_brace_open - 1);
                    // Parse i32 M, i32 m from node_body
                    uint32_t major = 0, minor = 0;
                    int count = 0;
                    size_t vpos = 0;
                    while ((vpos = node_body.find("i32 ", vpos)) != std::string::npos && count < 2) {
                        size_t vstart = vpos + 4;
                        size_t vend = vstart;
                        while (vend < node_body.size() && std::isdigit(node_body[vend])) vend++;
                        if (vend > vstart) {
                            uint32_t val = std::stoul(node_body.substr(vstart, vend - vstart));
                            if (count == 0) major = val;
                            else minor = val;
                            count++;
                        }
                        vpos = vend;
                    }
                    if (count >= 2) return {major, minor};
                }
            }
        }
    } else {
        // Direct: !dx.valver = !{i32 M, i32 m}
        uint32_t major = 0, minor = 0;
        int count = 0;
        size_t vpos = 0;
        while ((vpos = body.find("i32 ", vpos)) != std::string::npos && count < 2) {
            size_t vstart = vpos + 4;
            size_t vend = vstart;
            while (vend < body.size() && std::isdigit(body[vend])) vend++;
            if (vend > vstart) {
                uint32_t val = std::stoul(body.substr(vstart, vend - vstart));
                if (count == 0) major = val;
                else minor = val;
                count++;
            }
            vpos = vend;
        }
        if (count >= 2) return {major, minor};
    }

    return {0, 0};
}

} // namespace dxil