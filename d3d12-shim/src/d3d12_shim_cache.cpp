// OpenShaderBridge Layer 2: Shim Cache (SHA-256 based, atomic writes)
#include "d3d12_shim.hpp"
#include <filesystem>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <chrono>
#include <thread>
#include <vector>
#include <algorithm>

namespace fs = std::filesystem;

// ============================================================================
// Cache Entry (in-memory and on-disk)
// ============================================================================

struct CacheEntry {
    RewriteDecisionType decision;
    std::vector<uint8_t> rewritten_blob;  // Empty for negative entries
    std::string details;
    uint64_t mtime = 0;  // For LRU eviction
};

// ============================================================================
// Shim Cache Implementation
// ============================================================================

class ShimCacheImpl {
public:
    ShimCacheImpl() : disabled_(false), max_size_bytes_(kCacheMaxMB * 1024 * 1024) {
        InitializeCacheDir();
    }

    void SetDisabled(bool disabled) { disabled_ = disabled; }
    void SetMaxSizeMB(size_t mb) { max_size_bytes_ = mb * 1024 * 1024; }
    void SetCacheDir(const std::string& dir) { cache_dir_ = dir; InitializeCacheDir(); }

    // Try to get cached result
    // Returns true if found, false if miss
    bool Get(const std::string& sha256_16hex,
             RewriteDecisionType& out_decision,
             std::vector<uint8_t>& out_blob,
             std::string& out_details) {
        if (disabled_) return false;

        // First check memory cache with shared lock
        {
            std::shared_lock lock(mutex_);
            auto it = memory_cache_.find(sha256_16hex);
            if (it != memory_cache_.end()) {
                out_decision = it->second.decision;
                out_blob = it->second.rewritten_blob;
                out_details = it->second.details;
                // Update mtime for LRU
                it->second.mtime = GetCurrentTimeMs();
                return true;
            }
        }

        // Release lock before disk I/O to avoid deadlock when LoadFromDisk tries to take unique_lock
        bool found = LoadFromDisk(sha256_16hex, out_decision, out_blob, out_details);
        if (found) {
            // Ensure positive cache entries return CACHE_HIT decision type
            if (!out_blob.empty() && out_decision == RewriteDecisionType::REWRITTEN) {
                out_decision = RewriteDecisionType::CACHE_HIT;
            }
        }
        return found;
    }

    // Put result in cache (both memory and disk)
    void Put(const std::string& sha256_16hex,
             RewriteDecisionType decision,
             const std::vector<uint8_t>& blob,
             const std::string& details) {
        if (disabled_) return;

        CacheEntry entry;
        entry.decision = decision;
        entry.rewritten_blob = blob;
        entry.details = details;
        entry.mtime = GetCurrentTimeMs();

        {
            std::unique_lock lock(mutex_);
            memory_cache_[sha256_16hex] = entry;
        }

        // Synchronous write to disk for cross-process visibility
        WriteToDiskSync(sha256_16hex, entry);

        // Check size and evict if needed
        CheckAndEvict();
    }

    // Get cache stats
    size_t GetMemoryEntryCount() const {
        std::shared_lock lock(mutex_);
        return memory_cache_.size();
    }

    size_t GetDiskSizeBytes() const {
        if (!fs::exists(cache_dir_)) return 0;
        size_t total = 0;
        for (const auto& entry : fs::directory_iterator(cache_dir_)) {
            if (entry.is_regular_file()) {
                try {
                    total += entry.file_size();
                } catch (const fs::filesystem_error&) {
                    // File may have been deleted concurrently - ignore
                }
            }
        }
        return total;
    }

private:
    mutable std::shared_mutex mutex_;
    std::unordered_map<std::string, CacheEntry> memory_cache_;
    std::string cache_dir_;
    bool disabled_ = false;
    size_t max_size_bytes_ = kCacheMaxMB * 1024 * 1024;

    void InitializeCacheDir() {
        char* localappdata = nullptr;
        size_t len = 0;
        _dupenv_s(&localappdata, &len, "LOCALAPPDATA");
        std::string base = localappdata ? localappdata : ".";
        free(localappdata);

        // Allow override via OSB_CACHE_DIR
        char* override_dir = nullptr;
        _dupenv_s(&override_dir, &len, "OSB_CACHE_DIR");
        if (override_dir) {
            base = override_dir;
            free(override_dir);
        }

        cache_dir_ = base + "\\OpenShaderBridge\\cache\\" + kRewriterVersion;
        fs::create_directories(cache_dir_);
    }

    uint64_t GetCurrentTimeMs() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }

    std::string GetCacheFilePath(const std::string& sha256_16hex, bool negative) const {
        return cache_dir_ + "\\" + sha256_16hex + (negative ? "_w32.neg" : "_w32.dxil");
    }

    std::string GetTempFilePath(const std::string& sha256_16hex) const {
        DWORD tid = GetCurrentThreadId();
        return cache_dir_ + "\\" + sha256_16hex + "_w32.tmp." + std::to_string(tid);
    }

    bool LoadFromDisk(const std::string& sha256_16hex,
                      RewriteDecisionType& out_decision,
                      std::vector<uint8_t>& out_blob,
                      std::string& out_details) {
        // Try positive cache first
        std::string pos_path = GetCacheFilePath(sha256_16hex, false);
        if (fs::exists(pos_path)) {
            std::ifstream f(pos_path, std::ios::binary);
            if (f) {
                f.seekg(0, std::ios::end);
                size_t size = f.tellg();
                f.seekg(0, std::ios::beg);
                out_blob.resize(size);
                f.read(reinterpret_cast<char*>(out_blob.data()), size);
                out_decision = RewriteDecisionType::CACHE_HIT;
                out_details = "disk cache hit";

                // Populate memory cache
                CacheEntry entry;
                entry.decision = out_decision;
                entry.rewritten_blob = out_blob;
                entry.details = out_details;
                entry.mtime = GetCurrentTimeMs();
                std::unique_lock lock(mutex_);
                memory_cache_[sha256_16hex] = entry;
                return true;
            }
        }

        // Try negative cache
        std::string neg_path = GetCacheFilePath(sha256_16hex, true);
        if (fs::exists(neg_path)) {
            std::ifstream f(neg_path);
            if (f) {
                std::getline(f, out_details);
                // Parse decision from details
                if (out_details.find("REFUSED_WAVEOP") != std::string::npos) out_decision = RewriteDecisionType::REFUSED_WAVEOP;
                else if (out_details.find("ERR_VALVER_NEWER") != std::string::npos) out_decision = RewriteDecisionType::ERR_VALVER_NEWER;
                else if (out_details.find("NO_TAG") != std::string::npos) out_decision = RewriteDecisionType::NO_TAG;
                else if (out_details.find("WRONG_SHAPE") != std::string::npos) out_decision = RewriteDecisionType::WRONG_SHAPE;
                else if (out_details.find("SKIP_NON_DXIL") != std::string::npos) out_decision = RewriteDecisionType::SKIP_NON_DXIL;
                else if (out_details.find("SKIP_PSV32") != std::string::npos) out_decision = RewriteDecisionType::SKIP_PSV32;
                else out_decision = RewriteDecisionType::ERR_DXC;

                out_blob.clear();

                CacheEntry entry;
                entry.decision = out_decision;
                entry.details = out_details;
                entry.mtime = GetCurrentTimeMs();
                std::unique_lock lock(mutex_);
                memory_cache_[sha256_16hex] = entry;
                return true;
            }
        }

        return false;
    }

    void WriteToDiskSync(const std::string& sha256_16hex, const CacheEntry& entry) {
        // Synchronous write for cross-process visibility
        WriteToDisk(sha256_16hex, entry);
    }

    void WriteToDisk(const std::string& sha256_16hex, const CacheEntry& entry) {
        std::string temp_path = GetTempFilePath(sha256_16hex);
        std::string final_path = GetCacheFilePath(sha256_16hex, entry.rewritten_blob.empty());

        // Write to temp file
        std::ofstream f(temp_path, entry.rewritten_blob.empty() ? std::ios::out : std::ios::out | std::ios::binary);
        if (!f) return;

        if (entry.rewritten_blob.empty()) {
            // Negative cache - store decision reason
            f << entry.details << "\n";
        } else {
            // Positive cache - store rewritten DXIL
            f.write(reinterpret_cast<const char*>(entry.rewritten_blob.data()), entry.rewritten_blob.size());
        }
        f.close();

        // Atomic rename
        if (!MoveFileExA(temp_path.c_str(), final_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileA(temp_path.c_str());
        }
    }

    void CheckAndEvict() {
        if (disabled_) return;

        size_t current_size = GetDiskSizeBytes();
        if (current_size <= max_size_bytes_) return;

        size_t target_size = static_cast<size_t>(max_size_bytes_ * kCacheEvictRatio);

        // Collect all files with mtime
        struct FileInfo {
            std::string path;
            uint64_t mtime;
            size_t size;
        };
        std::vector<FileInfo> files;

        for (const auto& dir_entry : fs::directory_iterator(cache_dir_)) {
            if (dir_entry.is_regular_file()) {
                try {
                    auto ftime = fs::last_write_time(dir_entry);
                    auto mtime = std::chrono::duration_cast<std::chrono::milliseconds>(
                        ftime.time_since_epoch()).count();
                    files.push_back({dir_entry.path().string(), static_cast<uint64_t>(mtime), dir_entry.file_size()});
                } catch (const fs::filesystem_error&) {
                    // File may have been deleted concurrently - ignore
                }
            }
        }

        // Sort by mtime (oldest first)
        std::sort(files.begin(), files.end(), [](const FileInfo& a, const FileInfo& b) {
            return a.mtime < b.mtime;
        });

        // Delete oldest until under target
        for (const auto& fi : files) {
            if (current_size <= target_size) break;
            if (DeleteFileA(fi.path.c_str())) {
                current_size -= fi.size;
            }
        }

        // Also trim memory cache
        std::unique_lock lock(mutex_);
        if (memory_cache_.size() > 10000) {  // Arbitrary limit
            // Remove oldest 20%
            std::vector<std::pair<std::string, uint64_t>> entries;
            entries.reserve(memory_cache_.size());
            for (const auto& kv : memory_cache_) {
                entries.emplace_back(kv.first, kv.second.mtime);
            }
            std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
                return a.second < b.second;
            });
            size_t to_remove = entries.size() / 5;
            for (size_t i = 0; i < to_remove; ++i) {
                memory_cache_.erase(entries[i].first);
            }
        }
    }
};

// Global cache instance
static ShimCacheImpl g_cache;

void ShimCache_SetDisabled(bool disabled) { g_cache.SetDisabled(disabled); }
void ShimCache_SetMaxSizeMB(size_t mb) { g_cache.SetMaxSizeMB(mb); }
void ShimCache_SetCacheDir(const std::string& dir) { g_cache.SetCacheDir(dir); }

bool ShimCache_Get(const std::string& sha256_16hex,
                   RewriteDecisionType& out_decision,
                   std::vector<uint8_t>& out_blob,
                   std::string& out_details) {
    return g_cache.Get(sha256_16hex, out_decision, out_blob, out_details);
}

void ShimCache_Put(const std::string& sha256_16hex,
                   RewriteDecisionType decision,
                   const std::vector<uint8_t>& blob,
                   const std::string& details) {
    g_cache.Put(sha256_16hex, decision, blob, details);
}
