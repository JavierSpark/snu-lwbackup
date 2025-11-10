#ifndef CHECKSUMCACHE_H
#define CHECKSUMCACHE_H

#include <string>
#include <unordered_map>
#include <mutex>
#include <filesystem>

namespace fs = std::filesystem;

struct ChecksumEntry {
    std::string checksum;  // SHA256
    size_t size;           // File size (bytes)

    ChecksumEntry() : size(0) {}
    ChecksumEntry(const std::string& cs, size_t sz) : checksum(cs), size(sz) {}
};

class ChecksumCache {
public:
    explicit ChecksumCache(const fs::path& cacheFilePath);

    // Load cache from disk
    bool load();

    // Save cache to disk
    bool save();

    // Get checksum e
    std::string get(const std::string& filepath) const;

    // Check if checksum exists
    bool has(const std::string& filepath) const;

    // Add or update checksum
    void put(const std::string& filepath, const std::string& checksum, size_t size);

    // Get number of entries
    size_t size() const;

private:
    fs::path cacheFilePath_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, ChecksumEntry> cache_;

    // Parse a line from cache file
    bool parseLine(const std::string& line, std::string& filepath,
                   std::string& checksum, size_t& size);
};

#endif // CHECKSUMCACHE_H
