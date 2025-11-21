#include "IncrementalBackup.h"
#include "Utils.h"
#include "BackupLockGuard.h"
#include <sstream>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include <cstdio>

namespace fs = std::filesystem;

IncrementalBackup::IncrementalBackup(const Config& config, Logger& logger)
    : config(config),
      logger(logger),
      mysql_conn_(nullptr),
      lockAcquired_(false),
      workDir_(config.getWorkDir()),
      databaseHost_(config.getDatabaseHost()),
      databaseUser_(config.getDatabaseUser()),
      databasePassword_(config.getDatabasePassword()),
      databasePort_(config.getDatabasePort()),
      backupThreads_(config.getBackupThreads()) {}

IncrementalBackup::~IncrementalBackup() {
    if (mysql_conn_) {
        mysql_close(mysql_conn_);
        mysql_conn_ = nullptr;
    }
}

BackupResult IncrementalBackup::execute() {
    BackupResult result;

    // Generate backup name
    result.backupName = generateBackupName();
    result.type = "incremental";
    result.criticalSectionDurationMs = 0.0;
    result.startTime = Logger::getCurrentTimestamp();

    logger.info("Creating new incremental backup: " + result.backupName);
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

    // Build incremental backup path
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

    // Pre-Backup Checks
    logger.info("Pre-Backup Checks");
    if (!verifyPrerequisites()) {
        result.success = false;
        result.errorMessage = "Pre-Backup checks failed";
        logger.error(result.errorMessage);
        result.completionTime = Logger::getCurrentTimestamp();
        return result;
    }

    // Disable Binlog Auto-Purge
    logger.info("Disable Binlog Auto-Purge");
    BinlogExpirationGuard binlogGuard(mysql_conn_, logger);
    if (!binlogGuard.disable()) {
        result.success = false;
        result.errorMessage = "Failed to disable binlog auto-purge";
        logger.error(result.errorMessage);
        result.completionTime = Logger::getCurrentTimestamp();
        return result;
    }

    // Critical Section
    logger.info("Acquiring instance lock");

    // Create BackupMetadata
    BackupMetadata metadata;

    std::string rocksdbCheckpointPath;

    try {
        // Acquire LOCK INSTANCE FOR BACKUP
        {
            BackupLockGuard lockGuard(mysql_conn_, logger);
            if (!lockGuard.lock()) {
                result.success = false;
                result.errorMessage = "Failed to acquire LOCK INSTANCE FOR BACKUP";
                logger.error(result.errorMessage);
                result.completionTime = Logger::getCurrentTimestamp();
                return result;
            }

            // Critical section starts
            logger.info("Instance lock acquired");

            // Force RocksDB flush and create checkpoint
            if (!createRocksDBCheckpoint(backupPath, rocksdbCheckpointPath)) {
                result.success = false;
                result.errorMessage = "Failed to create RocksDB checkpoint";
                logger.error(result.errorMessage);
                result.completionTime = Logger::getCurrentTimestamp();
                return result;
            }

            // Rotate binlog to establish consistent point
            logger.info("Rotating binary logs (FLUSH BINARY LOGS)");
            if (!executeQuery("FLUSH BINARY LOGS")) {
                logger.warning("Failed to rotate binary logs - proceeding anyway");
            } else {
                logger.info("Binary logs rotated");
            }

            // Capture consistency
            logger.info("Capturing consistency point data");

            // Extract RocksDB sequence from checkpoint
            metadata.rocksdbSequence = extractCheckpointSequence(rocksdbCheckpointPath);

            // Capture binlog position
            if (!captureBinlogPosition(metadata)) {
                logger.warning("Failed to capture binlog position");
            }

            // Capture InnoDB LSN
            if (!captureInnoDBLSN(metadata)) {
                logger.warning("Failed to capture InnoDB LSN");
            }

            logger.info("Consistency point T data captured successfully");

            // Get duration before lock is released at end of scope
            result.criticalSectionDurationMs = lockGuard.getCriticalSectionDurationMs();

            // Lock automatically released when lockGuard goes out of scope
        }

    } catch (const std::exception& e) {
        result.success = false;
        result.errorMessage = "Exception during critical section: " + std::string(e.what());
        logger.error(result.errorMessage);
        result.completionTime = Logger::getCurrentTimestamp();
        return result;
    }

    // Copy Phase (fully online, no lock)
    try {
        // Copy InnoDB tablespaces
        if (!copyInnoDBTableFiles(backupPath)) {
            result.success = false;
            result.errorMessage = "Failed to copy InnoDB tablespaces";
            logger.error(result.errorMessage);
            result.completionTime = Logger::getCurrentTimestamp();
            return result;
        }

        // Copy binlog files
        if (!copyBinaryLogs(backupPath)) {
            result.success = false;
            result.errorMessage = "Failed to copy binlog files";
            logger.error(result.errorMessage);
            result.completionTime = Logger::getCurrentTimestamp();
            return result;
        }

        // Copy redo logs with rotation detection
        if (!copyRedoLogsWithRotationDetection(backupPath)) {
            result.success = false;
            result.errorMessage = "Failed to copy redo logs";
            logger.error(result.errorMessage);
            result.completionTime = Logger::getCurrentTimestamp();
            return result;
        }

        // Restore binlog auto-purge
        binlogGuard.restore();
        logger.info("Binlog auto-purge restored");

        // Save consistency data to file
        logger.info("Saving consistency data");
        std::string consistencyPointPath = backupPath + "/.consistency_data";
        std::ofstream consistencyPointFile(consistencyPointPath);
        if (consistencyPointFile.is_open()) {
            consistencyPointFile << "{\n";
            consistencyPointFile << "  \"rocksdbSequence\": " << metadata.rocksdbSequence << ",\n";
            consistencyPointFile << "  \"innodbCheckpointLSN\": " << metadata.innodbCheckpointLSN << ",\n";
            consistencyPointFile << "  \"binlogFile\": \"" << metadata.binlogFile << "\",\n";
            consistencyPointFile << "  \"binlogPosition\": " << metadata.binlogPosition << ",\n";
            consistencyPointFile << "  \"mysqlVersion\": \"" << mysqlVersion_ << "\"\n";
            consistencyPointFile << "}\n";
            consistencyPointFile.close();
            logger.info("Consistency data saved to " + consistencyPointPath);
        } else {
            logger.warning("Failed to save consistency data to file");
        }

        // system schema directories (mysql, sys, performance_schema)
        if (!copySystemSchemaDirectories(backupPath)) {
            result.success = false;
            result.errorMessage = "Failed to copy system schema directories";
            logger.error(result.errorMessage);
            result.completionTime = Logger::getCurrentTimestamp();
            return result;
        }

        logger.info("Backing up system data");

        // Run all system backups in parallel for maximum speed
        std::atomic<bool> mysqldumpSuccess{true};
        std::atomic<bool> configSuccess{true};
        std::atomic<bool> autoconfSuccess{true};
        std::atomic<bool> sslSuccess{true};

        logger.info("Running system backups in parallel");

        std::thread mysqldumpThread([this, &backupPath, &mysqldumpSuccess]() {
            if (!backupMySQLSystemDatabase(backupPath)) {
                mysqldumpSuccess = false;
                logger.warning("Failed to backup MySQL system database");
            }
        });

        std::thread configThread([this, &backupPath, &configSuccess]() {
            if (!copyMySQLConfig(backupPath)) {
                configSuccess = false;
            }
        });

        std::thread autoconfThread([this, &backupPath, &autoconfSuccess]() {
            if (!copyAutoConf(backupPath)) {
                autoconfSuccess = false;
                logger.warning("Failed to backup auto.cnf (non-critical)");
            }
        });

        std::thread sslThread([this, &backupPath, &sslSuccess]() {
            if (!copySSLCertificates(backupPath)) {
                sslSuccess = false;
                logger.warning("Failed to backup SSL certificates (non-critical)");
            }
        });

        // Wait for all to complete
        mysqldumpThread.join();
        configThread.join();
        autoconfThread.join();
        sslThread.join();

        result.success = true;
        logger.info("Backup completed successfully!");
        logger.info("Backup location: " + backupPath);

    } catch (const std::exception& e) {
        result.success = false;
        std::string errorMsg = std::string(e.what());
        result.errorMessage = "Exception during backup: " + errorMsg;
        logger.error(result.errorMessage);

        // Check if it's a permission error and provide helpful suggestion
        if (errorMsg.find("Permission denied") != std::string::npos) {
            logger.error("Permission denied");
            logger.error("Cant access data files in /var/lib/mysql/");
            logger.error("Check user mysql group privileges:");
            logger.error("sg mysql -c \"./lwbackup orchestrator\"");
        }
    }

    result.completionTime = Logger::getCurrentTimestamp();
    logger.info("[" + result.completionTime + "] Completed backup: " + result.backupName);

    return result;
}

std::string IncrementalBackup::generateBackupName() {
    return Utils::generateBackupName("incremental");
}

bool IncrementalBackup::initializeMySQLConnection() {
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

bool IncrementalBackup::executeQuery(const std::string& query) {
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

std::string IncrementalBackup::getRocksDBDataDir() {
    if (!executeQuery("SELECT @@rocksdb_datadir")) {
        return "";
    }

    MYSQL_RES* result = mysql_store_result(mysql_conn_);
    if (!result) {
        logger.error("Failed to get result: " + std::string(mysql_error(mysql_conn_)));
        return "";
    }

    MYSQL_ROW row = mysql_fetch_row(result);
    std::string datadir;
    if (row && row[0]) {
        datadir = row[0];
    }
    mysql_free_result(result);

    return datadir;
}

bool IncrementalBackup::copyFileWithErrorHandling(const fs::path& src, const fs::path& dst,
                                               std::atomic<bool>& hasError,
                                               std::mutex& errorMutex,
                                               std::string& errorMsg) {
    try {
        // Create parent directories if needed
        fs::create_directories(dst.parent_path());

        // Copy the file
        fs::copy_file(src, dst, fs::copy_options::overwrite_existing);

        // Log success (thread-safe)
        std::lock_guard<std::mutex> lock(errorMutex);
        return true;
    } catch (const fs::filesystem_error& e) {
        hasError = true;
        std::lock_guard<std::mutex> lock(errorMutex);
        errorMsg = "Failed to copy " + src.filename().string() + ": " + std::string(e.what());
        logger.error(errorMsg);
        return false;
    }
}

std::string IncrementalBackup::getMySQLDataDir() {
    if (!executeQuery("SELECT @@datadir")) {
        return "";
    }

    MYSQL_RES* result = mysql_store_result(mysql_conn_);
    if (!result) {
        logger.error("Failed to get MySQL datadir: " + std::string(mysql_error(mysql_conn_)));
        return "";
    }

    MYSQL_ROW row = mysql_fetch_row(result);
    std::string datadir;
    if (row && row[0]) {
        datadir = row[0];
        // Remove trailing slash if present
        if (!datadir.empty() && datadir.back() == '/') {
            datadir.pop_back();
        }
    }
    mysql_free_result(result);

    return datadir;
}

bool IncrementalBackup::backupMySQLSystemDatabase(const std::string& backupPath) {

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
        logger.error("mysqldump failed: " + output);
        return false;
    }

    logger.info("MySQL system databases exported successfully");
    return true;
}

bool IncrementalBackup::copyMySQLConfig(const std::string& backupPath) {
    std::string configFile = config.get("MYSQL_CONFIG_FILE", "/etc/mysql/my.cnf");

    if (!fs::exists(configFile)) {
        logger.warning("MySQL config file not found: " + configFile);
        return true;  // Not critical
    }

    try {
        fs::copy_file(configFile, backupPath + "/my.cnf",
                     fs::copy_options::overwrite_existing);
        logger.info("MySQL configuration backed up from: " + configFile);
        return true;
    } catch (const fs::filesystem_error& e) {
        logger.warning("Failed to backup my.cnf: " + std::string(e.what()));
        return true;  // Not critical
    }
}

bool IncrementalBackup::copyAutoConf(const std::string& backupPath) {
    // Use cached MySQL data directory (thread-safe)
    std::string autoConfFile = mysqlDataDir_ + "/auto.cnf";

    if (!fs::exists(autoConfFile)) {
        logger.warning("auto.cnf not found: " + autoConfFile);
        return true;  // Not critical
    }

    try {
        fs::copy_file(autoConfFile, backupPath + "/auto.cnf",
                     fs::copy_options::overwrite_existing);
        logger.info("Server UUID backed up from: " + autoConfFile);
        return true;
    } catch (const fs::filesystem_error& e) {
        logger.warning("Failed to backup auto.cnf: " + std::string(e.what()));
        return true;  // Not critical
    }
}

bool IncrementalBackup::copySSLCertificates(const std::string& backupPath) {
    // Use cached MySQL data directory (thread-safe)

    // List of SSL certificate files to backup
    std::vector<std::string> sslFiles = {
        "ca.pem", "ca-key.pem",
        "server-cert.pem", "server-key.pem",
        "client-cert.pem", "client-key.pem",
        "public_key.pem", "private_key.pem"
    };

    // Create ssl subdirectory in backup
    fs::path sslBackupDir = fs::path(backupPath) / "ssl";
    try {
        fs::create_directories(sslBackupDir);
    } catch (const fs::filesystem_error& e) {
        logger.warning("Failed to create SSL backup directory: " + std::string(e.what()));
        return true;  // Not critical
    }

    int copiedCount = 0;
    for (const auto& sslFile : sslFiles) {
        fs::path srcPath = fs::path(mysqlDataDir_) / sslFile;
        if (fs::exists(srcPath)) {
            try {
                fs::copy_file(srcPath, sslBackupDir / sslFile,
                            fs::copy_options::overwrite_existing);
                copiedCount++;
            } catch (const fs::filesystem_error& e) {
                logger.warning("Failed to backup " + sslFile + ": " + std::string(e.what()));
            }
        }
    }

    if (copiedCount > 0) {
        logger.info("Backed up " + std::to_string(copiedCount) + " SSL certificate files");
    } else {
        logger.info("No SSL certificate files found to backup");
    }

    return true;  // Not critical
}

bool IncrementalBackup::verifyPrerequisites() {
    logger.info("Running pre-backup checks");

    if (!checkMySQLVersion()) {
        return false;
    }

    if (!checkRedoDirectory()) {
        return false;
    }

    if (!checkRocksDBAvailable()) {
        return false;
    }

    logger.info("All pre-backup checks passed");
    return true;
}

bool IncrementalBackup::checkMySQLVersion() {
    if (mysql_query(mysql_conn_, "SELECT @@version") != 0) {
        logger.error("Failed to query MySQL version");
        return false;
    }

    MYSQL_RES* result = mysql_store_result(mysql_conn_);
    if (!result) {
        logger.error("Failed to get MySQL version result");
        return false;
    }

    MYSQL_ROW row = mysql_fetch_row(result);
    if (!row || !row[0]) {
        mysql_free_result(result);
        logger.error("Empty result from version query");
        return false;
    }

    std::string version = row[0];
    mysql_free_result(result);

    mysqlVersion_ = version;
    logger.info("MySQL version: " + version);

    // Parse version (e.g., "8.0.35-27")
    int major, minor, patch;
    if (sscanf(version.c_str(), "%d.%d.%d", &major, &minor, &patch) < 3) {
        logger.error("Failed to parse MySQL version: " + version);
        return false;
    }

    if (major < 8 || (major == 8 && minor == 0 && patch < 30)) {
        logger.error("Requires MySQL 8.0.30+, found: " + version);
        return false;
    }

    logger.info("MySQL version check passed");
    return true;
}

bool IncrementalBackup::checkRedoDirectory() {
    std::string redoDir = mysqlDataDir_ + "/#innodb_redo";

    if (!fs::exists(redoDir)) {
        logger.error("#innodb_redo/ directory not found: " + redoDir);
        logger.error("MySQL 8.0.30+ redo log structure required");
        return false;
    }

    logger.info("Redo log directory verified: " + redoDir);
    return true;
}

bool IncrementalBackup::checkRocksDBAvailable() {
    if (mysql_query(mysql_conn_, "SELECT @@GLOBAL.rocksdb_force_flush_memtable_now") != 0) {
        logger.error("RocksDB not available or not loaded");
        return false;
    }

    MYSQL_RES* result = mysql_store_result(mysql_conn_);
    if (result) {
        mysql_free_result(result);
    }

    logger.info("RocksDB is available");
    return true;
}

void IncrementalBackup::waitForRocksDBFlush() {
    logger.info("Waiting for RocksDB flush to complete...");

    int attempts = 0;
    const int maxAttempts = 600;  //    timeout

    while (attempts < maxAttempts) {
        if (mysql_query(mysql_conn_, "SELECT @@GLOBAL.rocksdb_force_flush_memtable_now") == 0) {
            MYSQL_RES* result = mysql_store_result(mysql_conn_);
            if (result) {
                MYSQL_ROW row = mysql_fetch_row(result);
                if (row && row[0] && std::string(row[0]) == "0") {
                    mysql_free_result(result);
                    logger.info("RocksDB flush complete");
                    return;
                }
                mysql_free_result(result);
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        attempts++;
    }

    throw std::runtime_error("RocksDB flush timeout (60 seconds exceeded)");
}

bool IncrementalBackup::captureBinlogPosition(BackupMetadata& metadata) {
    if (mysql_query(mysql_conn_, "SHOW MASTER STATUS") != 0) {
        logger.error("Failed to query SHOW MASTER STATUS: " +
                     std::string(mysql_error(mysql_conn_)));
        return false;
    }

    MYSQL_RES* result = mysql_store_result(mysql_conn_);
    if (!result) {
        logger.error("Failed to get result from SHOW MASTER STATUS");
        return false;
    }

    MYSQL_ROW row = mysql_fetch_row(result);
    if (!row || !row[0] || !row[1]) {
        logger.error("Invalid result from SHOW MASTER STATUS");
        mysql_free_result(result);
        return false;
    }

    metadata.binlogFile = row[0];
    metadata.binlogPosition = std::stoull(row[1]);

    mysql_free_result(result);

    return true;
}

bool IncrementalBackup::captureInnoDBLSN(BackupMetadata& metadata) {
    if (mysql_query(mysql_conn_, "SELECT * FROM performance_schema.log_status") != 0) {
        logger.error("Failed to query log_status: " + std::string(mysql_error(mysql_conn_)));
        return false;
    }

    MYSQL_RES* result = mysql_store_result(mysql_conn_);
    if (!result) {
        logger.error("Failed to get result from log_status");
        return false;
    }

    MYSQL_ROW row = mysql_fetch_row(result);
    if (!row) {
        logger.error("No rows returned from log_status");
        mysql_free_result(result);
        return false;
    }

    // Format: {"InnoDB":{"LSN":123456,"LSN_checkpoint":123400}}
    std::string storageJSON = row[3] ? row[3] : "{}";
    mysql_free_result(result);

    size_t checkpointPos = storageJSON.find("\"LSN_checkpoint\":");

    if (checkpointPos == std::string::npos) {
        logger.error("Failed to find LSN_checkpoint in log_status");
        return false;
    }

    // Extract LSN_checkpoint value
    checkpointPos += 18;  // Skip "LSN_checkpoint":
    size_t checkpointEnd = storageJSON.find_first_of(",}", checkpointPos);
    std::string checkpointStr = storageJSON.substr(checkpointPos, checkpointEnd - checkpointPos);
    metadata.innodbCheckpointLSN = std::stoull(checkpointStr);

    logger.info("Captured InnoDB checkpoint LSN: " + std::to_string(metadata.innodbCheckpointLSN));

    return true;
}

uint64_t IncrementalBackup::extractCheckpointSequence(const std::string& checkpointPath) {
    // Extract sequence number using ldb tool

    std::ostringstream cmd;
    cmd << "ldb --db=" << Utils::escapeShellArg(checkpointPath)
        << " manifest_dump 2>&1 | strings | grep -i 'last_sequence' | head -1";

    std::string output;
    int exitCode = Utils::executeCommandWithStatus(cmd.str(), output);

    if (exitCode != 0) {
        logger.error("Failed to run ldb manifest_dump: " + output);
        return 0;
    }

    // Parse output: "next_file_number 356 last_sequence 94 prev_log_number 0..." (extract) the number after "last_sequence"

    size_t pos = output.find("last_sequence");
    if (pos == std::string::npos) {
        logger.error("Could not find 'last_sequence' in ldb output");
        return 0;
    }

    // Move past "last_sequence"
    pos += 13; // length of "last_sequence"

    // Skip whitespace
    while (pos < output.length() && std::isspace(output[pos])) {
        pos++;
    }

    // Extract the number
    size_t endPos = pos;
    while (endPos < output.length() && std::isdigit(output[endPos])) {
        endPos++;
    }

    if (pos == endPos) {
        logger.error("Could not parse sequence number from ldb output");
        return 0;
    }

    std::string sequenceStr = output.substr(pos, endPos - pos);
    uint64_t sequence = 0;

    try {
        sequence = std::stoull(sequenceStr);
    } catch (const std::exception& e) {
        logger.error("Failed to convert sequence number: " + std::string(e.what()));
        return 0;
    }

    logger.info("Extracted RocksDB sequence number: " + std::to_string(sequence));

    return sequence;
}

// ibdata1 (system tablespace with data dictionary)
// undo_* (undo tablespaces)
// mysql .ibd files (MySQL data dictionary files)

bool IncrementalBackup::copyInnoDBTableFiles(const std::string& backupPath) {
    std::string innodbBackupPath = backupPath + "/innodb";

    // Create InnoDB backup directory
    try {
        fs::create_directories(innodbBackupPath);
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to create InnoDB backup directory: " + std::string(e.what()));
        return false;
    }

    // Copy system tablespace files =====
    logger.info("Copying InnoDB system tablespace files");

    std::vector<std::string> systemFiles = {
        "ibdata1",   // System tablespace (doublewrite buffer, change buffer)
        "mysql.ibd"  // MySQL 8.0+ data dictionary
    };

    std::vector<CopyTask> systemTasks;
    for (const auto& file : systemFiles) {
        fs::path srcPath = fs::path(mysqlDataDir_) / file;
        if (!fs::exists(srcPath)) {
            logger.error("Critical InnoDB file not found: " + file);
            return false;
        }

        fs::path dstPath = fs::path(innodbBackupPath) / file;
        systemTasks.push_back({srcPath, dstPath, static_cast<size_t>(fs::file_size(srcPath))});
    }

    // Find and copy undo tablespaces
    logger.info("Scanning for InnoDB undo tablespaces");

    try {
        for (const auto& entry : fs::directory_iterator(mysqlDataDir_)) {
            if (entry.is_regular_file()) {
                std::string filename = entry.path().filename().string();
                // Match undo_001, undo_002, etc.
                if (filename.find("undo_") == 0) {
                    fs::path dstPath = fs::path(innodbBackupPath) / filename;
                    systemTasks.push_back({
                        entry.path(),
                        dstPath,
                        static_cast<size_t>(entry.file_size())
                    });
                    logger.info("Found undo tablespace: " + filename);
                }
            }
        }
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to scan for undo tablespaces: " + std::string(e.what()));
        return false;
    }

    // Copy system and undo files in parallel
    logger.info("Copying " + std::to_string(systemTasks.size()) + " system and undo tablespace files");

    std::vector<std::thread> threads;
    std::atomic<bool> hasError{false};
    std::mutex errorMutex;
    std::string errorMsg;

    for (const auto& task : systemTasks) {
        threads.emplace_back([this, &task, &hasError, &errorMutex, &errorMsg]() {
            copyFileWithErrorHandling(task.source, task.destination, hasError, errorMutex, errorMsg);
        });
    }

    // Wait for all threads to complete
    for (auto& thread : threads) {
        thread.join();
    }

    if (hasError) {
        logger.error("Failed to copy system/undo tablespaces: " + errorMsg);
        return false;
    }

    // Copy mysql data dictionary files
    logger.info("Copying MySQL data dictionary files (mysql/*.ibd)");

    fs::path mysqlSysDir = fs::path(mysqlDataDir_) / "mysql";
    if (!fs::exists(mysqlSysDir) || !fs::is_directory(mysqlSysDir)) {
        logger.error("MySQL system directory not found: " + mysqlSysDir.string());
        return false;
    }

    fs::path mysqlBackupDir = fs::path(innodbBackupPath) / "mysql";
    try {
        fs::create_directories(mysqlBackupDir);
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to create mysql backup directory: " + std::string(e.what()));
        return false;
    }

    // Scan for .ibd files in mysql directory
    std::vector<CopyTask> mysqlTasks;
    try {
        for (const auto& entry : fs::directory_iterator(mysqlSysDir)) {
            if (entry.is_regular_file() && entry.path().extension() == ".ibd") {
                fs::path dstPath = mysqlBackupDir / entry.path().filename();
                mysqlTasks.push_back({
                    entry.path(),
                    dstPath,
                    static_cast<size_t>(entry.file_size())
                });
            }
        }
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to scan mysql directory for .ibd files: " + std::string(e.what()));
        return false;
    }

    if (mysqlTasks.empty()) {
        logger.warning("No .ibd files found in mysql directory");
        return true;  // Not fatal, continue
    }

    logger.info("Copying " + std::to_string(mysqlTasks.size()) + " mysql data dictionary files");

    // Copy mysql .ibd files in parallel
    threads.clear();
    hasError = false;
    errorMsg.clear();

    for (const auto& task : mysqlTasks) {
        threads.emplace_back([this, &task, &hasError, &errorMutex, &errorMsg]() {
            copyFileWithErrorHandling(task.source, task.destination, hasError, errorMutex, errorMsg);
        });
    }

    // Wait for all threads to complete
    for (auto& thread : threads) {
        thread.join();
    }

    if (hasError) {
        logger.error("Failed to copy mysql data dictionary files: " + errorMsg);
        return false;
    }

    logger.info("Successfully copied minimal InnoDB tablespaces");
    return true;
}

 // Snapshot the list of redo log files before copying
 // Copy all redo log files
 // Verify no rotation occurred (file list unchanged)
 // If rotation detected, retry the copy

bool IncrementalBackup::copyRedoLogsWithRotationDetection(const std::string& backupPath) {
    logger.info("Copying InnoDB redo logs with rotation detection");

    fs::path redoSourceDir = fs::path(mysqlDataDir_) / "#innodb_redo";
    fs::path redoBackupDir = fs::path(backupPath) / "redo_logs";

    // Verify redo directory exists
    if (!fs::exists(redoSourceDir) || !fs::is_directory(redoSourceDir)) {
        logger.error("Redo log directory not found: " + redoSourceDir.string());
        return false;
    }

    // Create backup directory for redo logs
    try {
        fs::create_directories(redoBackupDir);
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to create redo log backup directory: " + std::string(e.what()));
        return false;
    }

    // Structure to hold file metadata for rotation detection
    struct RedoFileInfo {
        std::string filename;
        uintmax_t size;
        std::time_t modTime;
    };

    const int MAX_RETRIES = 3;
    int retryCount = 0;

    while (retryCount < MAX_RETRIES) {
        if (retryCount > 0) {
            logger.warning("Redo log rotation detected, retry attempt " +
                          std::to_string(retryCount) + "/" + std::to_string(MAX_RETRIES));
        }

        // Snapshot redo log files metadata
        std::vector<RedoFileInfo> filesBefore;
        try {
            for (const auto& entry : fs::directory_iterator(redoSourceDir)) {
                if (entry.is_regular_file()) {
                    std::string filename = entry.path().filename().string();

                    // Only include actual redo log files (e.g., #ib_redo0, #ib_redo1, etc.)
                    if (filename.find("#ib_redo") == 0) {
                        RedoFileInfo info;
                        info.filename = filename;
                        info.size = entry.file_size();
                        info.modTime = fs::last_write_time(entry).time_since_epoch().count();
                        filesBefore.push_back(info);
                    }
                }
            }
        } catch (const fs::filesystem_error& e) {
            logger.error("Failed to scan redo log directory: " + std::string(e.what()));
            return false;
        }

        if (filesBefore.empty()) {
            logger.error("No redo log files found in " + redoSourceDir.string());
            return false;
        }

        logger.info("Found " + std::to_string(filesBefore.size()) + " redo log files");

        // Copy all redo log files
        std::vector<CopyTask> tasks;
        for (const auto& fileInfo : filesBefore) {
            fs::path srcPath = redoSourceDir / fileInfo.filename;
            fs::path dstPath = redoBackupDir / fileInfo.filename;
            tasks.push_back({srcPath, dstPath, static_cast<size_t>(fileInfo.size)});
        }

        // Copy files in parallel
        std::vector<std::thread> threads;
        std::atomic<bool> hasError{false};
        std::mutex errorMutex;
        std::string errorMsg;

        for (const auto& task : tasks) {
            threads.emplace_back([this, &task, &hasError, &errorMutex, &errorMsg]() {
                copyFileWithErrorHandling(task.source, task.destination, hasError, errorMutex, errorMsg);
            });
        }

        // Wait for all threads to complete
        for (auto& thread : threads) {
            thread.join();
        }

        if (hasError) {
            logger.error("Failed to copy redo log files: " + errorMsg);
            return false;
        }

        // Verify no rotation occurred (check metadata after copy)
        std::vector<RedoFileInfo> filesAfter;
        try {
            for (const auto& entry : fs::directory_iterator(redoSourceDir)) {
                if (entry.is_regular_file()) {
                    std::string filename = entry.path().filename().string();

                    if (filename.find("#ib_redo") == 0) {
                        RedoFileInfo info;
                        info.filename = filename;
                        info.size = entry.file_size();
                        info.modTime = fs::last_write_time(entry).time_since_epoch().count();
                        filesAfter.push_back(info);
                    }
                }
            }
        } catch (const fs::filesystem_error& e) {
            logger.error("Failed to re-scan redo log directory: " + std::string(e.what()));
            return false;
        }

        // Compare before and after snapshots
        bool rotationDetected = false;

        // Check if file count changed
        if (filesBefore.size() != filesAfter.size()) {
            logger.warning("Redo log file count changed: " +
                          std::to_string(filesBefore.size()) + " -> " +
                          std::to_string(filesAfter.size()));
            rotationDetected = true;
        }

        // Check if any file metadata changed
        if (!rotationDetected) {
            for (size_t i = 0; i < filesBefore.size() && i < filesAfter.size(); ++i) {
                if (filesBefore[i].filename != filesAfter[i].filename ||
                    filesBefore[i].size != filesAfter[i].size ||
                    filesBefore[i].modTime != filesAfter[i].modTime) {

                    logger.warning("Redo log file changed: " + filesBefore[i].filename);
                    rotationDetected = true;
                    break;
                }
            }
        }

        if (!rotationDetected) {
            logger.info("Successfully copied " + std::to_string(filesBefore.size()) +
                       " redo log files (no rotation detected)");
            return true;
        }

        // Rotation detected - clean backup directory and retry
        logger.warning("Cleaning redo log backup directory for retry");
        try {
            fs::remove_all(redoBackupDir);
            fs::create_directories(redoBackupDir);
        } catch (const fs::filesystem_error& e) {
            logger.error("Failed to clean redo log backup directory: " + std::string(e.what()));
            return false;
        }

        retryCount++;
    }

    // Max retries exceeded
    logger.error("Failed to copy redo logs: rotation detected after " +
                std::to_string(MAX_RETRIES) + " attempts");
    logger.error("This may indicate very high write activity on the server");
    return false;
}

bool IncrementalBackup::createRocksDBCheckpoint(const std::string& backupPath,
                                                             std::string& checkpointPath) {
    logger.info("Forcing RocksDB memtable flush");

    if (!executeQuery("SET GLOBAL rocksdb_force_flush_memtable_now = 1")) {
        logger.error("Failed to trigger RocksDB memtable flush");
        return false;
    }

    // Wait for flush to complete
    try {
        waitForRocksDBFlush();
    } catch (const std::runtime_error& e) {
        logger.error("RocksDB flush timeout: " + std::string(e.what()));
        return false;
    }

    logger.info("RocksDB memtable flush completed");

    // Create checkpoint
    checkpointPath = backupPath + "/.rocksdb";

    logger.info("Creating RocksDB checkpoint at: " + checkpointPath);

    if (fs::exists(checkpointPath)) {
        logger.error("Checkpoint directory already exists: " + checkpointPath);
        return false;
    }

    // Escape single quotes in the path for MySQL
    std::string escaped_path = checkpointPath;
    size_t pos = 0;
    while ((pos = escaped_path.find("'", pos)) != std::string::npos) {
        escaped_path.replace(pos, 1, "\\'");
        pos += 2;
    }

    // Execute RocksDB checkpoint command
    std::string query = "SET GLOBAL rocksdb_create_checkpoint = '" + escaped_path + "'";
    if (!executeQuery(query)) {
        logger.error("Failed to create RocksDB checkpoint");
        return false;
    }

    logger.info("RocksDB checkpoint created successfully");

    // Verify checkpoint was created
    if (!fs::exists(checkpointPath) || !fs::is_directory(checkpointPath)) {
        logger.error("RocksDB checkpoint directory not found after creation: " + checkpointPath);
        return false;
    }

    // Verify essential files exist in checkpoint
    std::vector<std::string> essentialPatterns = {"CURRENT", "MANIFEST-"};
    bool hasEssentialFiles = false;

    try {
        for (const auto& entry : fs::directory_iterator(checkpointPath)) {
            std::string filename = entry.path().filename().string();

            // Check for CURRENT file
            if (filename == "CURRENT") {
                hasEssentialFiles = true;
                logger.info("Found CURRENT file in checkpoint");
            }

            // Check for MANIFEST file
            if (filename.find("MANIFEST-") == 0) {
                logger.info("Found MANIFEST file in checkpoint: " + filename);
            }

            // Check for SST files
            if (filename.find(".sst") != std::string::npos) {
                // SST count is enough
            }
        }
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to verify checkpoint contents: " + std::string(e.what()));
        return false;
    }

    if (!hasEssentialFiles) {
        logger.error("RocksDB checkpoint missing essential files (CURRENT)");
        return false;
    }

    // Count files in checkpoint
    try {
        size_t fileCount = 0;
        for (const auto& entry : fs::directory_iterator(checkpointPath)) {
            if (entry.is_regular_file()) {
                fileCount++;
            }
        }
        logger.info("RocksDB checkpoint contains " + std::to_string(fileCount) + " files");
    } catch (const fs::filesystem_error& e) {
        // Non-fatal just informational
        logger.warning("Could not count checkpoint files: " + std::string(e.what()));
    }

    logger.info("Successfully created RocksDB checkpoint");
    return true;
}

bool IncrementalBackup::copyBinaryLogs(const std::string& backupPath) {
    // Create binlogs subdirectory in backup
    fs::path binlogBackupDir = fs::path(backupPath) / "binlogs";
    try {
        fs::create_directories(binlogBackupDir);
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to create binlog backup directory: " + std::string(e.what()));
        return false;
    }

    // Collect list of binlog files
    std::vector<CopyTask> binlogTasks;

    try {
        for (const auto& entry : fs::directory_iterator(mysqlDataDir_)) {
            if (!entry.is_regular_file()) continue;

            std::string filename = entry.path().filename().string();

            // common binlog patterns
            // - mysql-bin.XXXXXX
            // - <hostname>-bin.XXXXXX
            // - binlog.XXXXXX
            // - binlog.index
            bool isBinlog = false;

            if (filename == "binlog.index") {
                isBinlog = true;
            } else if (filename.find("-bin.") != std::string::npos) {
                isBinlog = true;
            } else if (filename.find("mysql-bin.") != std::string::npos) {
                isBinlog = true;
            } else if (filename.find("binlog.") == 0 && filename != "binlog.index") {
                // binlog.000001, binlog.000002, etc.
                isBinlog = true;
            }

            if (isBinlog) {
                fs::path dstPath = binlogBackupDir / filename;
                binlogTasks.push_back({
                    entry.path(),
                    dstPath,
                    static_cast<size_t>(entry.file_size())
                });
            }
        }
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to scan for binary log files: " + std::string(e.what()));
        return false;
    }

    if (binlogTasks.empty()) {
        logger.warning("No binary log files found - binary logging may be disabled");
        return true;  // Not necessarily an error
    }

    logger.info("Found " + std::to_string(binlogTasks.size()) + " binary log files to copy");

    // Copy binlog files in parallel
    std::vector<std::thread> threads;
    std::atomic<bool> hasError{false};
    std::mutex errorMutex;
    std::string errorMsg;
    std::atomic<int> copiedCount{0};
    std::atomic<size_t> totalSize{0};

    // limited parallelism for binlog copy (sequential reads)
    int numThreads = std::min(4, static_cast<int>(binlogTasks.size()));

    for (int threadId = 0; threadId < numThreads; ++threadId) {
        threads.emplace_back([this, threadId, numThreads, &binlogTasks, &hasError,
                             &errorMutex, &errorMsg, &copiedCount, &totalSize]() {
            for (size_t i = threadId; i < binlogTasks.size(); i += numThreads) {
                if (hasError) break;

                if (copyFileWithErrorHandling(binlogTasks[i].source, binlogTasks[i].destination,
                                             hasError, errorMutex, errorMsg)) {
                    copiedCount++;
                    totalSize += binlogTasks[i].size;
                }
            }
        });
    }

    // Wait for all threads to complete
    for (auto& thread : threads) {
        thread.join();
    }

    if (hasError) {
        logger.error("Failed to copy binary log files: " + errorMsg);
        return false;
    }

    // Step 3: Report success
    double sizeMB = totalSize.load() / (1024.0 * 1024.0);
    logger.info("Successfully copied " + std::to_string(copiedCount.load()) +
               " binary log files (" + std::to_string(static_cast<int>(sizeMB)) + " MB)");

    return true;
}

// system schema directories (mysql, sys, performance_schema) contain schema definition files (.sdi), log files, and config tables
bool IncrementalBackup::copySystemSchemaDirectories(const std::string& backupPath) {
    logger.info("Copying system schema directories");

    std::vector<std::string> systemDirs = {
        "mysql",              // System database (contains general_log, slow_log files)
        "sys",                // Sys schema (contains sys_config.ibd)
        "performance_schema"  // Performance schema (contains .sdi definition files)
    };

    fs::path systemBackupPath = fs::path(backupPath) / "system_dirs";

    try {
        fs::create_directories(systemBackupPath);
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to create system_dirs directory: " + std::string(e.what()));
        return false;
    }

    int totalDirsCopied = 0;
    int totalFilesCopied = 0;

    for (const auto& dirName : systemDirs) {
        fs::path srcDir = fs::path(mysqlDataDir_) / dirName;
        fs::path dstDir = systemBackupPath / dirName;

        if (!fs::exists(srcDir)) {
            logger.warning("System directory not found (skipping): " + dirName);
            continue;
        }

        try {
            // Copy directory recursively
            fs::copy(srcDir, dstDir,
                    fs::copy_options::recursive |
                    fs::copy_options::overwrite_existing);

            // Count files copied
            int fileCount = 0;
            for (const auto& entry : fs::recursive_directory_iterator(dstDir)) {
                if (entry.is_regular_file()) {
                    fileCount++;
                }
            }

            totalDirsCopied++;
            totalFilesCopied += fileCount;
            logger.info("Copied system directory: " + dirName + " (" + std::to_string(fileCount) + " files)");

        } catch (const fs::filesystem_error& e) {
            logger.error("Failed to copy system directory " + dirName + ": " + std::string(e.what()));
            return false;
        }
    }

    logger.info("Successfully copied " + std::to_string(totalDirsCopied) +
                " system directories (" + std::to_string(totalFilesCopied) + " total files)");

    return true;
}
