#ifndef COMPLETE_BACKUP_H
#define COMPLETE_BACKUP_H

#include <string>
#include <vector>
#include <mysql/mysql.h>
#include <filesystem>
#include "Config.h"
#include "Logger.h"
#include "IncrementalBackup.h"

namespace fs = std::filesystem;

class CompleteBackup {
public:
    CompleteBackup(const Config& config, Logger& logger);
    ~CompleteBackup();

    BackupResult execute();

private:
    const Config& config;
    Logger& logger;
    MYSQL* mysql_conn_;
    bool lockAcquired_;
    std::string mysqlDataDir_;  // Cached MySQL data directory (set at runtime)

    // Cached config values
    const std::string workDir_;
    const std::string backupDir_;
    const std::string databaseHost_;
    const std::string databaseUser_;
    const std::string databasePassword_;
    const int databasePort_;

    // Core methods
    std::string generateBackupName();
    bool initializeMySQLConnection();
    bool executeQuery(const std::string& query);
    std::string getRocksDBDataDir();
    std::string getMySQLDataDir();

    // Backup methods
    bool createRocksDBCheckpoint(const std::string& backupPath);
    bool copyMySQLDataDirectory(const std::string& backupPath);
    bool copyAdditionalFiles(const std::string& backupPath);
    bool backupMySQLSystemDatabase(const std::string& backupPath);

    // Lock management
    bool acquireBackupLock();
    void releaseBackupLock();

    // Metadata
    bool recordBinaryLogPosition(const std::string& backupPath);
    bool copyMySQLConfig(const std::string& backupPath);
    bool copyAutoConf(const std::string& backupPath);
    bool copySSLCertificates(const std::string& backupPath);
    bool copyBinaryLogs(const std::string& backupPath);
};

#endif // COMPLETE_BACKUP_H
