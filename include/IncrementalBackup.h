#ifndef INCREMENTAL_BACKUP_H
#define INCREMENTAL_BACKUP_H

#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <filesystem>
#include <mysql/mysql.h>
#include "Config.h"
#include "Logger.h"

namespace fs = std::filesystem;

struct BackupResult {
    std::string backupName;
    std::string startTime;
    std::string completionTime;
    bool success;
    std::string errorMessage;
};

class IncrementalBackup {
public:
    IncrementalBackup(const Config& config, Logger& logger);
    ~IncrementalBackup();

    BackupResult execute();

private:
    const Config& config;
    Logger& logger;
    MYSQL* mysql_conn_;
    bool lockAcquired_;
    std::string mysqlDataDir_;  // Cached MySQL data directory (set at runtime)

    // Cached config values
    const std::string workDir_;
    const std::string databaseHost_;
    const std::string databaseUser_;
    const std::string databasePassword_;
    const int databasePort_;
    const int backupThreads_;

    // Existing methods
    std::string generateBackupName();
    bool initializeMySQLConnection();
    bool executeQuery(const std::string& query);
    std::string getRocksDBDataDir();
    bool createRocksDBCheckpoint(const std::string& backupPath);

    // InnoDB backup methods
    bool backupInnoDBDataFiles(const std::string& backupPath);
    bool acquireBackupLock();
    void releaseBackupLock();
    bool copyInnoDBSystemFiles(const std::string& srcDir, const std::string& backupPath);
    bool copyInnoDBTableFiles(const std::string& srcDir, const std::string& backupPath);
    bool backupSystemDirectories(const std::string& backupPath);

    // System database backup
    bool backupMySQLSystemDatabase(const std::string& backupPath);

    // Metadata methods
    bool recordBinaryLogPosition(const std::string& backupPath);
    bool copyMySQLConfig(const std::string& backupPath);
    bool copyAutoConf(const std::string& backupPath);
    bool copySSLCertificates(const std::string& backupPath);
    bool copyBinaryLogs(const std::string& backupPath);

    // Helper methods
    std::string getMySQLDataDir();

    // Parallel file copy helper
    struct CopyTask {
        fs::path source;
        fs::path destination;
        size_t size;
    };

    bool copyFileWithErrorHandling(const fs::path& src, const fs::path& dst,
                                   std::atomic<bool>& hasError,
                                   std::mutex& errorMutex,
                                   std::string& errorMsg);
};

#endif // INCREMENTAL_BACKUP_H
