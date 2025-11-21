#include "CompleteBackup.h"
#include "Utils.h"
#include <sstream>
#include <fstream>
#include <filesystem>

namespace fs = std::filesystem;

CompleteBackup::CompleteBackup(const Config& config, Logger& logger)
    : config(config),
      logger(logger),
      mysql_conn_(nullptr),
      lockAcquired_(false),
      workDir_(config.getWorkDir()),
      backupDir_(config.getBackupDir()),
      databaseHost_(config.getDatabaseHost()),
      databaseUser_(config.getDatabaseUser()),
      databasePassword_(config.getDatabasePassword()),
      databasePort_(config.getDatabasePort()) {}

CompleteBackup::~CompleteBackup() {
    if (mysql_conn_) {
        mysql_close(mysql_conn_);
        mysql_conn_ = nullptr;
    }
}

BackupResult CompleteBackup::execute() {
    BackupResult result;

    // Generate backup name
    result.backupName = generateBackupName();
    result.type = "full";
    result.criticalSectionDurationMs = 0.0;  // Full backups
    result.startTime = Logger::getCurrentTimestamp();

    logger.info("Creating new complete/full backup: " + result.backupName);
    logger.info("[" + result.startTime + "] Starting backup");

    // Initialize MySQL connection
    if (!initializeMySQLConnection()) {
        result.success = false;
        result.errorMessage = "Failed to initialize MySQL connection";
        logger.error(result.errorMessage);
        result.completionTime = Logger::getCurrentTimestamp();
        return result;
    }

    // Get directories and cache MySQL data dir for thread-safe access
    std::string rocksdbDir = getRocksDBDataDir();
    mysqlDataDir_ = getMySQLDataDir();

    if (rocksdbDir.empty()) {
        result.success = false;
        result.errorMessage = "Failed to get RocksDB data directory";
        logger.error(result.errorMessage);
        result.completionTime = Logger::getCurrentTimestamp();
        return result;
    }

    if (mysqlDataDir_.empty()) {
        result.success = false;
        result.errorMessage = "Failed to get MySQL data directory";
        logger.error(result.errorMessage);
        result.completionTime = Logger::getCurrentTimestamp();
        return result;
    }

    logger.info("RocksDB directory: " + rocksdbDir);
    logger.info("MySQL data directory: " + mysqlDataDir_);

    // Build full backup path
    std::string backupPath = workDir_ + "/" + result.backupName;

    // Create backup directory with secure permissions using ACLs
    try {
        fs::create_directories(backupPath);

        // Set restrictive base permissions (700 - owner only)
        fs::permissions(backupPath,
                       fs::perms::owner_all,
                       fs::perm_options::replace);

        // Use ACL to grant mysql user specific access
        std::string aclCmd = "setfacl -m u:mysql:rwx " + backupPath;
        int aclResult = system(aclCmd.c_str());

        if (aclResult != 0) {
            logger.warning("Failed to set ACL for mysql user. Trying fallback permissions");
            // Fallback: use group permissions if ACL fails
            fs::permissions(backupPath,
                           fs::perms::owner_all | fs::perms::group_all,
                           fs::perm_options::replace);
        } else {
            logger.info("Set ACL permissions for mysql user on: " + backupPath);
        }

        logger.info("Created backup directory: " + backupPath);
    } catch (const fs::filesystem_error& e) {
        result.success = false;
        result.errorMessage = "Failed to create backup directory: " + std::string(e.what());
        logger.error(result.errorMessage);
        result.completionTime = Logger::getCurrentTimestamp();
        return result;
    }

    try {
        // Acquire lock
        logger.info("Acquiring backup lock");
        if (!acquireBackupLock()) {
            result.success = false;
            result.errorMessage = "Failed to acquire backup lock";
            logger.error(result.errorMessage);
            result.completionTime = Logger::getCurrentTimestamp();
            return result;
        }

        // Create RocksDB checkpoint (SST files will stay in backup directory)
        logger.info("Creating RocksDB checkpoint");
        if (!createRocksDBCheckpoint(backupPath)) {
            result.success = false;
            result.errorMessage = "Failed to create RocksDB checkpoint";
            logger.error(result.errorMessage);
            releaseBackupLock();
            result.completionTime = Logger::getCurrentTimestamp();
            return result;
        }

        // Copy MySQL data directory (entire data dir)
        logger.info("Copying MySQL data directory");
        if (!copyMySQLDataDirectory(backupPath)) {
            result.success = false;
            result.errorMessage = "Failed to copy MySQL data directory";
            logger.error(result.errorMessage);
            releaseBackupLock();
            result.completionTime = Logger::getCurrentTimestamp();
            return result;
        }

        // Record binary log position
        logger.info("Recording binary log position");
        if (!recordBinaryLogPosition(backupPath)) {
            logger.warning("Failed to record binary log position");
        }

        // Release lock - critical operations done
        logger.info("Releasing backup lock");
        releaseBackupLock();

        // Copy additional files (can be done after unlock)
        logger.info("Copying additional files");
        if (!copyAdditionalFiles(backupPath)) {
            logger.warning("Failed to copy some additional files");
        }

        // Backup MySQL system database
        logger.info("Backing up MySQL system databases");
        if (!backupMySQLSystemDatabase(backupPath)) {
            logger.warning("Failed to backup MySQL system databases");
        }

        // Sync backup to backup directory
        logger.info("Syncing backup to backup directory");
        std::string destPath = backupDir_ + "/Backups/" + result.backupName;
        std::ostringstream rsyncCmd;
        rsyncCmd << "rsync -avrPcz "
                 << Utils::escapeShellArg(backupPath + "/") << " "
                 << Utils::escapeShellArg(destPath + "/");

        std::string rsyncOutput;
        int rsyncExitCode = Utils::executeCommandWithStatus(rsyncCmd.str(), rsyncOutput);
        if (rsyncExitCode != 0) {
            logger.error("Failed to sync backup to backup directory: exit code " + std::to_string(rsyncExitCode));
            if (!rsyncOutput.empty()) {
                logger.error("Rsync output: " + rsyncOutput);
            }
            result.success = false;
            result.errorMessage = "Failed to sync backup to backup directory";
        } else {
            logger.info("Backup synced successfully to: " + destPath);
            result.success = true;
            logger.info("Complete backup finished successfully");
        }

    } catch (const std::exception& e) {
        result.success = false;
        std::string errorMsg = std::string(e.what());
        result.errorMessage = "Exception during backup: " + errorMsg;
        logger.error(result.errorMessage);

        // Check if it's a permission error and provide helpful suggestion
        if (errorMsg.find("Permission denied") != std::string::npos) {
            logger.error("Permission denied - cannot access data files in /var/lib/mysql/");
            logger.error("Check user mysql group privileges:");
        }

        if (lockAcquired_) {
            releaseBackupLock();
        }
    }

    result.completionTime = Logger::getCurrentTimestamp();
    logger.info("[" + result.completionTime + "] Completed backup: " + result.backupName);

    return result;
}

std::string CompleteBackup::generateBackupName() {
    return Utils::generateBackupName("full");
}

bool CompleteBackup::initializeMySQLConnection() {
    mysql_conn_ = mysql_init(nullptr);
    if (!mysql_conn_) {
        logger.error("Failed to initialize MySQL connection");
        return false;
    }

    if (!mysql_real_connect(mysql_conn_, databaseHost_.c_str(), databaseUser_.c_str(),
                           databasePassword_.c_str(), nullptr, databasePort_, nullptr, 0)) {
        std::string error = "MySQL connection failed: " + std::string(mysql_error(mysql_conn_));
        logger.error(error);
        return false;
    }

    logger.info("Connected to MySQL at " + databaseHost_ + ":" + std::to_string(databasePort_));
    return true;
}

bool CompleteBackup::executeQuery(const std::string& query) {
    if (!mysql_conn_) {
        logger.error("MySQL connection not initialized");
        return false;
    }

    if (mysql_query(mysql_conn_, query.c_str())) {
        std::string error = "Query failed: " + std::string(mysql_error(mysql_conn_));
        logger.error(error);
        return false;
    }

    return true;
}

std::string CompleteBackup::getRocksDBDataDir() {
    if (!mysql_conn_) {
        return "";
    }

    const char* query = "SELECT @@rocksdb_datadir";
    if (mysql_query(mysql_conn_, query)) {
        logger.error("Failed to query rocksdb_datadir: " + std::string(mysql_error(mysql_conn_)));
        return "";
    }

    MYSQL_RES* result = mysql_store_result(mysql_conn_);
    if (!result) {
        logger.error("Failed to store result: " + std::string(mysql_error(mysql_conn_)));
        return "";
    }

    MYSQL_ROW row = mysql_fetch_row(result);
    std::string rocksdbDir = row ? row[0] : "";
    mysql_free_result(result);

    return rocksdbDir;
}

std::string CompleteBackup::getMySQLDataDir() {
    if (!mysql_conn_) {
        return "";
    }

    const char* query = "SELECT @@datadir";
    if (mysql_query(mysql_conn_, query)) {
        logger.error("Failed to query datadir: " + std::string(mysql_error(mysql_conn_)));
        return "";
    }

    MYSQL_RES* result = mysql_store_result(mysql_conn_);
    if (!result) {
        logger.error("Failed to store result: " + std::string(mysql_error(mysql_conn_)));
        return "";
    }

    MYSQL_ROW row = mysql_fetch_row(result);
    std::string dataDir = row ? row[0] : "";
    mysql_free_result(result);

    return dataDir;
}

bool CompleteBackup::acquireBackupLock() {
    if (!executeQuery("FLUSH TABLES WITH READ LOCK")) {
        return false;
    }

    lockAcquired_ = true;
    logger.info("Backup lock acquired (FLUSH TABLES WITH READ LOCK)");
    return true;
}

void CompleteBackup::releaseBackupLock() {
    if (lockAcquired_ && mysql_conn_) {
        executeQuery("UNLOCK TABLES");
        lockAcquired_ = false;
        logger.info("Backup lock released");
    }
}

bool CompleteBackup::createRocksDBCheckpoint(const std::string& backupPath) {
    std::string checkpointDir = backupPath + "/.rocksdb";

    std::ostringstream query;
    query << "SET GLOBAL rocksdb_create_checkpoint = '" << checkpointDir << "'";

    if (!executeQuery(query.str())) {
        logger.error("Failed to create RocksDB checkpoint");
        return false;
    }

    logger.info("RocksDB checkpoint created at: " + checkpointDir);
    logger.info("All SST files are included in the backup directory (self-contained)");
    return true;
}

bool CompleteBackup::copyMySQLDataDirectory(const std::string& backupPath) {
    std::string destDir = backupPath + "/mysql_data";

    // Create destination directory
    if (!Utils::createDirectories(fs::path(destDir))) {
        logger.error("Failed to create mysql_data directory");
        return false;
    }

    // Copy entire MySQL data directory
    // Exclude socket files and the .rocksdb directory (already checkpointed separately)
    std::ostringstream cmd;
    cmd << "rsync -a --delete "
        << "--exclude='*.sock' "
        << "--exclude='.rocksdb' "
        << "--exclude='mysql.sock.lock' "
        << "--exclude='auto.cnf' "
        << Utils::escapeShellArg(mysqlDataDir_) << "/ "
        << Utils::escapeShellArg(destDir) << "/";

    logger.info("Copying MySQL data directory");

    std::string output;
    int exitCode = Utils::executeCommandWithStatus(cmd.str(), output);

    if (exitCode != 0) {
        logger.error("Failed to copy MySQL data directory");
        logger.error("Rsync exit code: " + std::to_string(exitCode));
        if (!output.empty()) {
            logger.error("Output: " + output);
        }
        return false;
    }

    logger.info("MySQL data directory copied successfully");
    return true;
}

bool CompleteBackup::copyAdditionalFiles(const std::string& backupPath) {
    bool success = true;

    // Copy auto.cnf
    if (!copyAutoConf(backupPath)) {
        logger.warning("Failed to copy auto.cnf");
        success = false;
    }

    // Copy MySQL config
    if (!copyMySQLConfig(backupPath)) {
        logger.warning("Failed to copy MySQL config");
        success = false;
    }

    // Copy SSL certificates
    if (!copySSLCertificates(backupPath)) {
        logger.warning("Failed to copy SSL certificates");
        success = false;
    }

    // Copy binary logs
    if (!copyBinaryLogs(backupPath)) {
        logger.warning("Failed to copy binary logs");
        success = false;
    }

    return success;
}

bool CompleteBackup::recordBinaryLogPosition(const std::string& backupPath) {
    if (!mysql_conn_) {
        return false;
    }

    const char* query = "SHOW MASTER STATUS";
    if (mysql_query(mysql_conn_, query)) {
        logger.error("Failed to get binary log position: " + std::string(mysql_error(mysql_conn_)));
        return false;
    }

    MYSQL_RES* result = mysql_store_result(mysql_conn_);
    if (!result) {
        logger.error("Failed to store result: " + std::string(mysql_error(mysql_conn_)));
        return false;
    }

    MYSQL_ROW row = mysql_fetch_row(result);
    if (!row) {
        mysql_free_result(result);
        logger.warning("No binary log position found (binary logging might be disabled)");
        return true;
    }

    std::string binlogFile = row[0] ? row[0] : "";
    std::string binlogPos = row[1] ? row[1] : "";
    mysql_free_result(result);

    // Write to file
    std::string infoFile = backupPath + "/binlog_info.txt";
    std::ofstream ofs(infoFile);
    if (!ofs) {
        logger.error("Failed to create binlog_info.txt");
        return false;
    }

    ofs << "Binlog File: " << binlogFile << "\n";
    ofs << "Binlog Position: " << binlogPos << "\n";
    ofs << "Backup Time: " << Logger::getCurrentTimestamp() << "\n";
    ofs.close();

    logger.info("Binary log position recorded: " + binlogFile + ":" + binlogPos);
    return true;
}

bool CompleteBackup::copyMySQLConfig(const std::string& backupPath) {
    fs::path mycnfSource("/etc/mysql/my.cnf");

    if (!fs::exists(mycnfSource)) {
        mycnfSource = "/etc/my.cnf";
        if (!fs::exists(mycnfSource)) {
            logger.warning("MySQL config file not found at /etc/mysql/my.cnf or /etc/my.cnf");
            return false;
        }
    }

    try {
        fs::path dest = fs::path(backupPath) / "my.cnf.backup";
        fs::copy_file(mycnfSource, dest, fs::copy_options::overwrite_existing);
        logger.info("Copied MySQL config from: " + mycnfSource.string());
        return true;
    } catch (const std::exception& e) {
        logger.warning("Failed to copy MySQL config: " + std::string(e.what()));
        return false;
    }
}

bool CompleteBackup::copyAutoConf(const std::string& backupPath) {
    fs::path autoConfSource = fs::path(mysqlDataDir_) / "auto.cnf";

    if (!fs::exists(autoConfSource)) {
        logger.warning("auto.cnf not found");
        return false;
    }

    try {
        fs::path dest = fs::path(backupPath) / "auto.cnf";
        fs::copy_file(autoConfSource, dest, fs::copy_options::overwrite_existing);
        logger.info("Copied auto.cnf");
        return true;
    } catch (const std::exception& e) {
        logger.warning("Failed to copy auto.cnf: " + std::string(e.what()));
        return false;
    }
}

bool CompleteBackup::copySSLCertificates(const std::string& backupPath) {
    fs::path sslDir = fs::path(mysqlDataDir_);
    fs::path destDir = fs::path(backupPath) / "ssl";

    std::vector<std::string> sslFiles = {
        "ca.pem", "ca-key.pem",
        "server-cert.pem", "server-key.pem",
        "client-cert.pem", "client-key.pem",
        "private_key.pem", "public_key.pem"
    };

    bool anyCopied = false;

    try {
        for (const auto& filename : sslFiles) {
            fs::path source = sslDir / filename;
            if (fs::exists(source)) {
                if (!fs::exists(destDir)) {
                    fs::create_directories(destDir);
                }
                fs::path dest = destDir / filename;
                fs::copy_file(source, dest, fs::copy_options::overwrite_existing);
                anyCopied = true;
            }
        }
    } catch (const std::exception& e) {
        logger.warning("Failed to copy SSL certificates: " + std::string(e.what()));
        return false;
    }

    if (anyCopied) {
        logger.info("Copied SSL certificates");
    } else {
        logger.info("No SSL certificates found to copy");
    }

    return true;
}

bool CompleteBackup::copyBinaryLogs(const std::string& backupPath) {
    fs::path binlogDir = fs::path(mysqlDataDir_);
    fs::path destDir = fs::path(backupPath) / "binlogs";

    try {
        bool anyFound = false;
        for (const auto& entry : fs::directory_iterator(binlogDir)) {
            if (entry.is_regular_file()) {
                std::string filename = entry.path().filename().string();
                // Look for binary log files (typically mysql-bin.* or binlog.*)
                if (filename.find("mysql-bin.") == 0 || filename.find("binlog.") == 0) {
                    if (!fs::exists(destDir)) {
                        fs::create_directories(destDir);
                    }
                    fs::path dest = destDir / filename;
                    fs::copy_file(entry.path(), dest, fs::copy_options::overwrite_existing);
                    anyFound = true;
                }
            }
        }

        if (anyFound) {
            logger.info("Copied binary logs");
        } else {
            logger.info("No binary logs found to copy");
        }

        return true;
    } catch (const std::exception& e) {
        logger.warning("Failed to copy binary logs: " + std::string(e.what()));
        return false;
    }
}

bool CompleteBackup::backupMySQLSystemDatabase(const std::string& backupPath) {
    std::string dumpFile = backupPath + "/mysql_system.sql";

    std::ostringstream cmd;
    cmd << "mysqldump"
        << " --host=" << databaseHost_
        << " --port=" << databasePort_
        << " --user=" << databaseUser_
        << " --password=" << databasePassword_
        << " --single-transaction"
        << " --routines --triggers --events"
        << " --databases mysql sys"
        << " > " << dumpFile << " 2>/dev/null";

    logger.info("Exporting MySQL system databases (mysql, sys)");

    std::string output;
    int exitCode = Utils::executeCommandWithStatus(cmd.str(), output);

    if (exitCode != 0) {
        logger.error("Failed to backup MySQL system databases");
        logger.error("mysqldump exit code: " + std::to_string(exitCode));
        if (!output.empty()) {
            logger.error("Output: " + output);
        }
        return false;
    }

    logger.info("MySQL system databases backed up successfully");
    return true;
}
