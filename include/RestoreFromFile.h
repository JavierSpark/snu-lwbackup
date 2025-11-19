#ifndef RESTORE_FROM_FILE_H
#define RESTORE_FROM_FILE_H

#include <string>
#include <filesystem>
#include "Config.h"
#include "Logger.h"
#include "BackupManifest.h"

namespace fs = std::filesystem;

class RestoreFromFile {
public:
    RestoreFromFile(const Config& config, Logger& logger);

    bool execute(const std::string& jsonFilePath);

private:
    const Config& config;
    Logger& logger;

    // Cached config values
    const std::string backupDir_;
    const std::string workDir_;
    const std::string mysqlDataDir_;
    const std::string databaseHost_;
    const int databasePort_;
    const std::string databaseUser_;
    const std::string databasePassword_;
    const int restoreThreads_;

    // Legacy methods (for downloading/extracting backup to dev directory)
    bool downloadTarFile(const BackupManifest& manifest, const fs::path& restoreDir);
    bool extractTarFile(const std::string& backupName, const fs::path& restoreDir);
    bool downloadSSTFiles(const BackupManifest& manifest, const fs::path& restoreDir);

    // Phase 1: Pre-restore validation
    bool validateBackupExists(const BackupManifest& manifest);
    bool checkMySQLVersionCompatibility(const BackupManifest& manifest);
    std::string getCurrentMySQLVersion();
    bool stopMySQLAndVerify();
    bool checkDiskSpaceAvailable(const BackupManifest& manifest);

    // Phase 2: Safety backup
    bool createSafetyBackup(fs::path& safetyBackupPath);

    // Phase 3: Restore files
    bool restoreToMySQLDataDir(const BackupManifest& manifest, const fs::path& extractedBackupDir);
    bool restoreInnoDBFiles(const fs::path& extractedBackupDir);
    bool restoreSSTFiles(const BackupManifest& manifest, const fs::path& extractedBackupDir);
    bool restoreAdditionalFiles(const fs::path& extractedBackupDir);
    bool restoreRedoLogs(const fs::path& extractedBackupDir);
    bool restoreBinlogFiles(const fs::path& extractedBackupDir);

    // Phase 4: MySQL integration
    bool startMySQLAndWait();
    bool importSystemDatabase(const fs::path& extractedBackupDir);

    // Phase 5: Verification and rollback
    bool verifyRestore();
    bool verifyConsistencyPoint(const BackupManifest& manifest);
    bool rollbackToSafetyBackup(const fs::path& safetyBackupPath);
};

#endif // RESTORE_FROM_FILE_H
