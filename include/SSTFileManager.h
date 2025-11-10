#ifndef SSTFILEMANAGER_H
#define SSTFILEMANAGER_H

#include <string>
#include <vector>
#include <shared_mutex>
#include <atomic>
#include <filesystem>
#include "ChecksumCache.h"
#include "Logger.h"

namespace fs = std::filesystem;

struct SSTFileInfo {
    std::string filepath;
    std::string checksum;
    size_t size;

    SSTFileInfo() : size(0) {}
    SSTFileInfo(const std::string& path, const std::string& cs, size_t sz)
        : filepath(path), checksum(cs), size(sz) {}
};

class SSTFileManager {
public:
    SSTFileManager(const std::string& cacheFilePath, int numThreads, Logger& logger);

    // Get list of SST files with checksums from a directory
    std::vector<SSTFileInfo> getSSTFiles(const fs::path& directory);

    // Compare two sets of SST files and return delta
    std::vector<SSTFileInfo> computeDelta(
        const std::vector<SSTFileInfo>& checkpointFiles,
        const std::vector<SSTFileInfo>& poolFiles
    );

    // Save cache to disk
    bool saveCache();

    // Get statistics
    size_t getCacheHits() const { return cacheHits_.load(); }
    size_t getCacheMisses() const { return cacheMisses_.load(); }

private:
    ChecksumCache cache_;
    int numThreads_;
    Logger& logger_;

    // Statistics
    std::atomic<size_t> cacheHits_;
    std::atomic<size_t> cacheMisses_;

    // Thread synchronization
    mutable std::shared_mutex cacheMutex_;

    // Calculate checksum for a file
    std::string getChecksum(const fs::path& filePath);

    // Calculate checksums for multiple files(parallel)
    void calculateChecksums(std::vector<SSTFileInfo>& files);
};

#endif // SSTFILEMANAGER_H
