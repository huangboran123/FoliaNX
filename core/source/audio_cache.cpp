#include "folia/audio_cache.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace folia {
namespace {

std::int64_t nowUnixSec() {
    return static_cast<std::int64_t>(std::time(nullptr));
}

std::uint64_t fnv1a64(const std::string& s) {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

} // namespace

std::string AudioCacheManager::makeKey(SourceId src, const std::string& trackId, AudioQuality quality) {
    std::string safe;
    safe.reserve(24);
    for (unsigned char c : trackId) {
        if (std::isalnum(c) || c == '_' || c == '-') {
            safe.push_back(static_cast<char>(c));
            if (safe.size() >= 20) break;
        }
    }
    char buf[64];
    const std::uint64_t h = fnv1a64(trackId);
    if (safe.size() == trackId.size() && !safe.empty() && trackId.size() <= 20) {
        std::snprintf(buf, sizeof(buf), "s%d_%s_q%d",
                      static_cast<int>(src), safe.c_str(), static_cast<int>(quality));
    } else {
        std::snprintf(buf, sizeof(buf), "s%d_%s_%08llx_q%d",
                      static_cast<int>(src),
                      safe.empty() ? "t" : safe.c_str(),
                      static_cast<unsigned long long>(h & 0xFFFFFFFFULL),
                      static_cast<int>(quality));
    }
    return buf;
}

std::uint32_t AudioCacheManager::normalizeLimitMb(std::uint32_t mb) {
    if (mb == 0) return 0;
    if (mb >= kUnlimitedLimitMb) return kUnlimitedLimitMb;
    for (std::uint32_t t : kLimitTiersMb) {
        if (t == mb) return t;
    }
    if (mb < 256) return 256;
    if (mb > 8192) return kUnlimitedLimitMb;
    return mb;
}

std::uint32_t AudioCacheManager::nextLimitTierMb(std::uint32_t currentMb, int dir) {
    constexpr int kCount = static_cast<int>(sizeof(kLimitTiersMb) / sizeof(kLimitTiersMb[0]));
    int idx = 2; // Default 512 MB
    for (int i = 0; i < kCount; ++i) {
        if (kLimitTiersMb[i] == currentMb) {
            idx = i;
            break;
        }
    }
    idx = (idx + dir % kCount + kCount) % kCount;
    return kLimitTiersMb[idx];
}

std::string AudioCacheManager::formatLimitLabel(std::uint32_t limitMb) {
    if (limitMb == 0) return "关闭";
    if (limitMb >= kUnlimitedLimitMb) return "无限制";
    if (limitMb >= 1024 && (limitMb % 1024) == 0) {
        return std::to_string(limitMb / 1024) + " GB";
    }
    return std::to_string(limitMb) + " MB";
}

void AudioCacheManager::init(const std::string& cacheRootDir) {
    std::lock_guard<std::mutex> lock(mutex_);
    rootDir_ = cacheRootDir;
    audioDir_ = rootDir_ + "/audio";
    indexPath_ = rootDir_ + "/index.tsv";

    std::error_code ec;
    std::filesystem::create_directories(audioDir_, ec);

    entries_.clear();
    totalBytes_ = 0;
    loadIndexLocked();
    reconcileDiskLocked();
    evictIfNeededLocked("");
    saveIndexLocked();
    initialized_ = true;
}

void AudioCacheManager::setLimitMb(std::uint32_t limitMb) {
    std::lock_guard<std::mutex> lock(mutex_);
    limitMb_ = normalizeLimitMb(limitMb);
    if (!initialized_) return;
    if (limitMb_ == 0) {
        // Keep existing files? Better: honor 0 as disabled & reclaim space cleanly except active track
        evictIfNeededLocked("");
        saveIndexLocked();
        return;
    }
    evictIfNeededLocked("");
    saveIndexLocked();
}

std::uint32_t AudioCacheManager::limitMb() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return limitMb_;
}

AudioCacheStats AudioCacheManager::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    AudioCacheStats st;
    st.usedBytes = totalBytes_;
    st.limitMb = limitMb_;
    st.trackCount = static_cast<std::uint32_t>(entries_.size());
    return st;
}

void AudioCacheManager::setActiveKey(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    activeKey_ = key;
}

std::string AudioCacheManager::datPathLocked(const std::string& key) const {
    return audioDir_ + "/" + key + ".dat";
}

std::optional<std::string> AudioCacheManager::lookupAndTouch(const std::string& key) {
    if (key.empty()) return std::nullopt;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_ || limitMb_ == 0) return std::nullopt;

    auto it = entries_.find(key);
    if (it == entries_.end()) return std::nullopt;

    const std::string path = datPathLocked(key);
    std::error_code ec;
    const auto fsz = std::filesystem::file_size(path, ec);
    if (ec || fsz < 2048) {
        totalBytes_ = (totalBytes_ >= it->second.sizeBytes) ? (totalBytes_ - it->second.sizeBytes) : 0;
        entries_.erase(it);
        saveIndexLocked();
        return std::nullopt;
    }

    it->second.sizeBytes = static_cast<std::uint64_t>(fsz);
    it->second.playCount = std::min<std::uint32_t>(it->second.playCount + 1, 1000000u);
    it->second.lastPlayedAt = nowUnixSec();
    activeKey_ = key;
    saveIndexLocked();
    return path;
}

std::string AudioCacheManager::beginPartPath(const std::string& key) const {
    if (key.empty()) return {};
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_ || limitMb_ == 0) return {};
    // Skip recording if already cached cleanly
    if (entries_.find(key) != entries_.end()) return {};
    return audioDir_ + "/" + key + ".part";
}

std::string AudioCacheManager::committedPath(const std::string& key) const {
    if (key.empty()) return {};
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_ || entries_.find(key) == entries_.end()) return {};
    return datPathLocked(key);
}

bool AudioCacheManager::commitPartFile(const std::string& key, const std::string& partPath, std::uint64_t finalSize) {
    if (key.empty() || partPath.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_ || limitMb_ == 0) {
        std::remove(partPath.c_str());
        return false;
    }

    const bool unlimited = (limitMb_ >= kUnlimitedLimitMb);
    const std::uint64_t limitBytes = unlimited
        ? UINT64_MAX
        : (static_cast<std::uint64_t>(limitMb_) * 1024ULL * 1024ULL);
    std::error_code ec;
    const auto actualSz = std::filesystem::file_size(partPath, ec);
    if (ec || actualSz < 2048 || (finalSize > 0 && actualSz != finalSize) || (!unlimited && actualSz > limitBytes)) {
        std::remove(partPath.c_str());
        return false;
    }

    const std::string dstPath = datPathLocked(key);
    // Horizon OS / FAT32 rename fails if destination exists; remove destination first
    std::remove(dstPath.c_str());
    if (std::rename(partPath.c_str(), dstPath.c_str()) != 0) {
        std::remove(partPath.c_str());
        return false;
    }

    const std::int64_t now = nowUnixSec();
    auto it = entries_.find(key);
    if (it != entries_.end()) {
        totalBytes_ = (totalBytes_ >= it->second.sizeBytes) ? (totalBytes_ - it->second.sizeBytes) : 0;
        it->second.sizeBytes = static_cast<std::uint64_t>(actualSz);
        it->second.playCount = std::min<std::uint32_t>(it->second.playCount + 1, 1000000u);
        it->second.lastPlayedAt = now;
    } else {
        Entry e;
        e.key = key;
        e.sizeBytes = static_cast<std::uint64_t>(actualSz);
        e.playCount = 1;
        e.lastPlayedAt = now;
        e.createdAt = now;
        entries_.emplace(key, std::move(e));
    }
    totalBytes_ += static_cast<std::uint64_t>(actualSz);

    evictIfNeededLocked(key);
    saveIndexLocked();
    return true;
}

void AudioCacheManager::abortPartFile(const std::string& partPath) const {
    if (!partPath.empty()) {
        std::remove(partPath.c_str());
    }
}

void AudioCacheManager::clearAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_) return;

    std::vector<std::string> toErase;
    toErase.reserve(entries_.size());
    for (const auto& kv : entries_) {
        if (!activeKey_.empty() && kv.first == activeKey_) continue;
        std::remove(datPathLocked(kv.first).c_str());
        toErase.push_back(kv.first);
    }
    for (const auto& k : toErase) {
        entries_.erase(k);
    }

    // Also sweep any stray `.part` files
    std::error_code ec;
    for (const auto& de : std::filesystem::directory_iterator(audioDir_, ec)) {
        if (ec) break;
        const std::string name = de.path().filename().string();
        if (name.size() > 5 && name.compare(name.size() - 5, 5, ".part") == 0) {
            std::remove(de.path().string().c_str());
        }
    }

    totalBytes_ = 0;
    for (const auto& kv : entries_) totalBytes_ += kv.second.sizeBytes;
    saveIndexLocked();
}

void AudioCacheManager::loadIndexLocked() {
    std::ifstream ifs(indexPath_);
    if (!ifs) return;
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        // Format: key \t sizeBytes \t playCount \t lastPlayedAt \t createdAt
        std::istringstream iss(line);
        std::string key;
        std::uint64_t sz = 0;
        std::uint32_t plays = 1;
        std::int64_t lastAt = 0;
        std::int64_t createdAt = 0;
        if (!std::getline(iss, key, '\t') || key.empty()) continue;
        if (!(iss >> sz >> plays >> lastAt >> createdAt)) continue;

        Entry e;
        e.key = std::move(key);
        e.sizeBytes = sz;
        e.playCount = std::max<std::uint32_t>(1u, plays);
        e.lastPlayedAt = lastAt;
        e.createdAt = createdAt;
        entries_[e.key] = std::move(e);
    }
}

void AudioCacheManager::saveIndexLocked() const {
    if (indexPath_.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(rootDir_, ec);

    const std::string tmpPath = indexPath_ + ".tmp";
    std::FILE* fp = std::fopen(tmpPath.c_str(), "wb");
    if (!fp) return;
    for (const auto& kv : entries_) {
        const Entry& e = kv.second;
        std::fprintf(fp, "%s\t%llu\t%u\t%lld\t%lld\n",
                     e.key.c_str(),
                     static_cast<unsigned long long>(e.sizeBytes),
                     static_cast<unsigned>(e.playCount),
                     static_cast<long long>(e.lastPlayedAt),
                     static_cast<long long>(e.createdAt));
    }
    std::fclose(fp);
    std::remove(indexPath_.c_str());
    std::rename(tmpPath.c_str(), indexPath_.c_str());
}

void AudioCacheManager::reconcileDiskLocked() {
    std::error_code ec;
    std::unordered_map<std::string, std::uint64_t> diskFiles;

    for (const auto& de : std::filesystem::directory_iterator(audioDir_, ec)) {
        if (ec) break;
        if (!de.is_regular_file(ec)) continue;
        const std::string name = de.path().filename().string();
        if (name.size() > 5 && name.compare(name.size() - 5, 5, ".part") == 0) {
            // Clean up leftover partial downloads from previous crashes / power-offs
            std::remove(de.path().string().c_str());
            continue;
        }
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".dat") == 0) {
            const std::string key = name.substr(0, name.size() - 4);
            const auto fsz = de.file_size(ec);
            if (ec || fsz < 2048) {
                std::remove(de.path().string().c_str());
                continue;
            }
            diskFiles[key] = static_cast<std::uint64_t>(fsz);
        }
    }

    // Remove index entries missing on disk, refresh sizes for existing ones
    for (auto it = entries_.begin(); it != entries_.end(); ) {
        auto dit = diskFiles.find(it->first);
        if (dit == diskFiles.end()) {
            it = entries_.erase(it);
        } else {
            it->second.sizeBytes = dit->second;
            diskFiles.erase(dit);
            ++it;
        }
    }

    // Remove unindexed orphan `.dat` files so SD card space never leaks
    for (const auto& kv : diskFiles) {
        std::remove(datPathLocked(kv.first).c_str());
    }

    totalBytes_ = 0;
    for (const auto& kv : entries_) totalBytes_ += kv.second.sizeBytes;
}

void AudioCacheManager::evictIfNeededLocked(const std::string& protectKey) {
    if (limitMb_ >= kUnlimitedLimitMb) {
        return;
    }
    const std::uint64_t limitBytes = static_cast<std::uint64_t>(limitMb_) * 1024ULL * 1024ULL;
    if (limitBytes == 0) {
        // Caching disabled: clear non-active entries cleanly
        std::vector<std::string> drop;
        for (const auto& kv : entries_) {
            if (kv.first == activeKey_ || (!protectKey.empty() && kv.first == protectKey)) continue;
            std::remove(datPathLocked(kv.first).c_str());
            drop.push_back(kv.first);
        }
        for (const auto& k : drop) entries_.erase(k);
        totalBytes_ = 0;
        for (const auto& kv : entries_) totalBytes_ += kv.second.sizeBytes;
        return;
    }

    if (totalBytes_ <= limitBytes) return;

    // Target 90% of limit to provide hysteresis and avoid evicting on every single track
    const std::uint64_t targetBytes = (limitBytes * 9ULL) / 10ULL;

    std::vector<const Entry*> candidates;
    candidates.reserve(entries_.size());
    for (const auto& kv : entries_) {
        if (kv.first == activeKey_ || (!protectKey.empty() && kv.first == protectKey)) continue;
        candidates.push_back(&kv.second);
    }

    // Eviction priority: Least Frequently Played (playCount ASC) -> Least Recently Played (lastPlayedAt ASC) -> Largest first
    std::sort(candidates.begin(), candidates.end(), [](const Entry* a, const Entry* b) {
        if (a->playCount != b->playCount) return a->playCount < b->playCount;
        if (a->lastPlayedAt != b->lastPlayedAt) return a->lastPlayedAt < b->lastPlayedAt;
        return a->sizeBytes > b->sizeBytes;
    });

    std::vector<std::string> evictedKeys;
    for (const Entry* cand : candidates) {
        if (totalBytes_ <= targetBytes) break;
        std::remove(datPathLocked(cand->key).c_str());
        totalBytes_ = (totalBytes_ >= cand->sizeBytes) ? (totalBytes_ - cand->sizeBytes) : 0;
        evictedKeys.push_back(cand->key);
    }
    for (const auto& k : evictedKeys) {
        entries_.erase(k);
    }
}

} // namespace folia
