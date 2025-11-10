#include "SSTFileManager.h"
#include "Utils.h"
#include <thread>
#include <unordered_set>
#include <algorithm>

SSTFileManager::SSTFileManager(const std::string& cacheFilePath,
                               int numThreads,
                               Logger& logger)
    : cache_(cacheFilePath),
      numThreads_(numThreads),
      logger_(logger),
      cacheHits_(0),
      cacheMisses_(0) {

    // Load existing cache
    if (!cache_.load()) {
        logger_.warning("Could not load checksum cache, starting fresh");
    } else {
        logger_.info("Loaded checksum cache with " + std::to_string(cache_.size()) + " entries");
    }
}

std::vector<SSTFileInfo> SSTFileManager::getSSTFiles(const fs::path& directory) {
    std::vector<SSTFileInfo> files;

    if (!fs::exists(directory) || !fs::is_directory(directory)) {
        logger_.warning("Directory does not exist: " + directory.string());
        return files;
    }

    // Collect all .sst files
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (entry.is_regular_file() && entry.path().extension() == ".sst") {
            size_t size = Utils::getFileSize(entry.path());
            files.emplace_back(entry.path().string(), "", size);
        }
    }

    logger_.info("Found " + std::to_string(files.size()) + " SST files in " + directory.string());

    // Calculate checksums
    calculateChecksums(files);

    return files;
}

std::vector<SSTFileInfo> SSTFileManager::computeDelta(
    const std::vector<SSTFileInfo>& checkpointFiles,
    const std::vector<SSTFileInfo>& poolFiles) {

    // Build a set of pool checksums for O(1) lookup
    std::unordered_set<std::string> poolChecksums;
    for (const auto& file : poolFiles) {
        poolChecksums.insert(file.checksum);
    }

    logger_.info("Pool contains " + std::to_string(poolChecksums.size()) + " unique SST files");

    // Find delta: files in checkpoint not in pool
    std::vector<SSTFileInfo> delta;
    for (const auto& file : checkpointFiles) {
        if (poolChecksums.find(file.checksum) == poolChecksums.end()) {
            delta.push_back(file);
        }
    }

    logger_.info("Delta contains " + std::to_string(delta.size()) + " new/changed SST files");

    return delta;
}

bool SSTFileManager::saveCache() {
    if (!cache_.save()) {
        logger_.error("Failed to save checksum cache");
        return false;
    }

    // Log cache size
    size_t cacheSize;
    {
        std::shared_lock lock(cacheMutex_);
        cacheSize = cache_.size();
    }

    logger_.info("Saved checksum cache with " + std::to_string(cacheSize) + " entries");
    return true;
}

std::string SSTFileManager::getChecksum(const fs::path& filePath) {
    std::string filename = filePath.filename().string();

    // Concurrent reads
    {
        std::shared_lock lock(cacheMutex_);
        if (cache_.has(filename)) {
            cacheHits_++;
            return cache_.get(filename);
        }
        cacheMisses_++;
    }

    // Cache miss - calculate checksum
    std::string checksum = Utils::calculateChecksum(filePath);
    size_t size = Utils::getFileSize(filePath);

    // Serialized write
    {
        std::unique_lock lock(cacheMutex_);

        if (cache_.has(filename)) {
            return cache_.get(filename);
        }

        cache_.put(filename, checksum, size);
    }

    return checksum;
}

void SSTFileManager::calculateChecksums(std::vector<SSTFileInfo>& files) {
    if (files.empty()) {
        return;
    }

    logger_.info("Calculating checksums for " + std::to_string(files.size()) + " files...");

    // Thread distribution (round robin)
    int numThreads = std::min(numThreads_, static_cast<int>(files.size()));
    std::vector<std::thread> threads;

    logger_.info("Using " + std::to_string(numThreads) + " threads for checksum calculation");

    // Launch threads
    for (int threadId = 0; threadId < numThreads; ++threadId) {
        threads.emplace_back([this, threadId, numThreads, &files]() {
            // Each thread processes every Nth file (load balancing)
            for (size_t i = threadId; i < files.size(); i += numThreads) {
                files[i].checksum = this->getChecksum(files[i].filepath);
            }
        });
    }

    // Wait for all threads to complete
    for (auto& thread : threads) {
        thread.join();
    }

    logger_.info("Checksum calculation complete. Cache hits: " +
                 std::to_string(cacheHits_.load()) + ", misses: " +
                 std::to_string(cacheMisses_.load()));
}
