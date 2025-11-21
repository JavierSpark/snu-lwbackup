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
    std::string type;
    std::string startTime;
    std::string completionTime;
    double criticalSectionDurationMs;
    bool success;
    std::string errorMessage;
};


// Backup metadata structure for consistency data
struct BackupMetadata {
    uint64_t rocksdbSequence;
    uint64_t innodbCheckpointLSN;
    std::string binlogFile;
    uint64_t binlogPosition;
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
    std::string mysqlVersion_;

    // Cached config values
    const std::string workDir_;
    const std::string databaseHost_;
    const std::string databaseUser_;
    const std::string databasePassword_;
    const int databasePort_;
    const int backupThreads_;

    // RocksDB Core methods
    std::string generateBackupName();
    bool initializeMySQLConnection();
    bool executeQuery(const std::string& query);
    std::string getRocksDBDataDir();
    bool createRocksDBCheckpoint(const std::string& backupPath, std::string& checkpointPath);
    uint64_t extractCheckpointSequence(const std::string& checkpointPath);

    // InnoDB metadata backup methods
    bool backupMySQLSystemDatabase(const std::string& backupPath);
    bool copyMySQLConfig(const std::string& backupPath);
    bool copyAutoConf(const std::string& backupPath);
    bool copySSLCertificates(const std::string& backupPath);
    bool copyInnoDBTableFiles(const std::string& backupPath);
    bool copyRedoLogsWithRotationDetection(const std::string& backupPath);
    bool copyBinaryLogs(const std::string& backupPath);
    bool copySystemSchemaDirectories(const std::string& backupPath);
    void waitForRocksDBFlush();
    bool captureBinlogPosition(BackupMetadata& metadata);
    bool captureInnoDBLSN(BackupMetadata& metadata);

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

    // Pre-Backup checks
    bool verifyPrerequisites();
    bool checkMySQLVersion();
    bool checkRedoDirectory();
    bool checkRocksDBAvailable();
};

#endif // INCREMENTAL_BACKUP_H
