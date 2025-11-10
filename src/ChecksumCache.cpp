#include "ChecksumCache.h"
#include <fstream>
#include <sstream>

ChecksumCache::ChecksumCache(const fs::path& cacheFilePath)
    : cacheFilePath_(cacheFilePath) {}

bool ChecksumCache::load() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (!fs::exists(cacheFilePath_)) {
        return true;
    }

    std::ifstream file(cacheFilePath_);
    if (!file.is_open()) {
        return false;
    }

    cache_.clear();
    std::string line;
    while (std::getline(file, line)) {
        std::string filepath, checksum;
        size_t size;

        if (parseLine(line, filepath, checksum, size)) {
            cache_[filepath] = ChecksumEntry(checksum, size);
        }
    }

    return true;
}

bool ChecksumCache::save() {
    std::lock_guard<std::mutex> lock(mutex_);

    // Create parent directory if needed
    if (cacheFilePath_.has_parent_path()) {
        fs::create_directories(cacheFilePath_.parent_path());
    }

    std::ofstream file(cacheFilePath_);
    if (!file.is_open()) {
        return false;
    }

    for (const auto& [filepath, entry] : cache_) {
        file << filepath << "|" << entry.checksum << "|" << entry.size << "\n";
    }

    return true;
}

std::string ChecksumCache::get(const std::string& filepath) const {
    std::lock_guard<std::mutex> lock(mutex_);

    auto it = cache_.find(filepath);
    if (it != cache_.end()) {
        return it->second.checksum;
    }
    return "";
}

bool ChecksumCache::has(const std::string& filepath) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cache_.find(filepath) != cache_.end();
}

void ChecksumCache::put(const std::string& filepath, const std::string& checksum, size_t size) {
    std::lock_guard<std::mutex> lock(mutex_);
    cache_[filepath] = ChecksumEntry(checksum, size);
}

size_t ChecksumCache::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cache_.size();
}

bool ChecksumCache::parseLine(const std::string& line, std::string& filepath,
                              std::string& checksum, size_t& size) {
    std::istringstream iss(line);
    std::string sizeStr;

    if (!std::getline(iss, filepath, '|')) return false;
    if (!std::getline(iss, checksum, '|')) return false;
    if (!std::getline(iss, sizeStr, '|')) return false;

    try {
        size = std::stoull(sizeStr);
    } catch (const std::invalid_argument&) {
        return false;
    } catch (const std::out_of_range&) {
        return false;
    }

    return !filepath.empty() && !checksum.empty();
}
