#ifndef BACKUP_MANIFEST_H
#define BACKUP_MANIFEST_H

#include <string>
#include <vector>
#include <filesystem>

namespace fs = std::filesystem;

struct SSTFile {
    std::string name;
    size_t fileSize;
    std::string path;
    std::string checksum;
};

struct BackupManifest {
    std::string name;
    std::string type;
    std::string status;
    std::vector<SSTFile> sstables;
    size_t backupDirSize;
    size_t SSTDeltaSize;
    double criticalSectionDurationMs;
    std::string startDate;
    std::string completionDate;
    std::string backupMetadataPath;
    std::string mysqlVersion;

    // Consistency fields
    uint64_t rocksdbSequence;
    uint64_t innodbCheckpointLSN;
    std::string binlogFile;
    uint64_t binlogPosition;

    // Write manifest to JSON file
    bool writeToFile(const fs::path& jsonPath) const;

    // Read manifest from JSON file
    static BackupManifest readFromFile(const fs::path& jsonPath);

    // Generate manifest from backup directory
    static BackupManifest generateFromBackup(
        const std::string& backupName,
        const std::string& type,
        const std::string& startDate,
        const std::string& completionDate,
        const fs::path& workDir,
        const fs::path& backupDir,
        size_t SSTDeltaSize,
        double criticalSectionDurationMs
    );

private:
    static std::string extractMySQLVersion(const fs::path& backupPath);
    static std::vector<SSTFile> collectSSTFiles(const fs::path& rocksdbPath,
                                                  const fs::path& sstFilesDir);
};

#endif // BACKUP_MANIFEST_H
