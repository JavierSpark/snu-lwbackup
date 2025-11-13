#include "IncrementalBackup.h"
#include "Utils.h"
#include <sstream>
#include <fstream>
#include <filesystem>
#include <algorithm>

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

    try {
        // Acquiere lock
        logger.info("Acquiring backup lock");

        if (!acquireBackupLock()) {
            result.success = false;
            result.errorMessage = "Failed to acquire backup lock";
            logger.error(result.errorMessage);
            result.completionTime = Logger::getCurrentTimestamp();
            return result;
        }

        // Back up
        logger.info("Backing up data (lock held)");

        // 1. RocksDB checkpoint
        logger.info("Creating RocksDB checkpoint");
        if (!createRocksDBCheckpoint(backupPath + "/.rocksdb")) {
            releaseBackupLock();
            result.success = false;
            result.errorMessage = "Failed to create RocksDB checkpoint";
            logger.error(result.errorMessage);
            result.completionTime = Logger::getCurrentTimestamp();
            return result;
        }

        // 2. InnoDB data files
        logger.info("Backing up InnoDB data files");
        if (!backupInnoDBDataFiles(backupPath)) {
            releaseBackupLock();
            result.success = false;
            result.errorMessage = "Failed to backup InnoDB data files";
            logger.error(result.errorMessage);
            result.completionTime = Logger::getCurrentTimestamp();
            return result;
        }

        // 3. MySQL system directories
        logger.info("Backing up MySQL system directories");
        if (!backupSystemDirectories(backupPath)) {
            releaseBackupLock();
            result.success = false;
            result.errorMessage = "Failed to backup MySQL system directories";
            logger.error(result.errorMessage);
            result.completionTime = Logger::getCurrentTimestamp();
            return result;
        }

        // 4. Record binary log position
        logger.info("Recording binary log position");
        recordBinaryLogPosition(backupPath);

        // Release lock
        logger.info("Releasing backup lock");
        releaseBackupLock();

        logger.info("Backing up system data");

        // Run all system backups in parallel for maximum speed
        std::atomic<bool> mysqldumpSuccess{true};
        std::atomic<bool> configSuccess{true};
        std::atomic<bool> autoconfSuccess{true};
        std::atomic<bool> sslSuccess{true};
        std::atomic<bool> binlogSuccess{true};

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

        std::thread binlogThread([this, &backupPath, &binlogSuccess]() {
            if (!copyBinaryLogs(backupPath)) {
                binlogSuccess = false;
                logger.warning("Failed to backup binary logs (non-critical)");
            }
        });

        // Wait for all to complete
        mysqldumpThread.join();
        configThread.join();
        autoconfThread.join();
        sslThread.join();
        binlogThread.join();

        result.success = true;
        logger.info("Backup completed successfully!");
        logger.info("Backup location: " + backupPath);

    } catch (const std::exception& e) {
        releaseBackupLock();  // Ensure lock is released on error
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

bool IncrementalBackup::createRocksDBCheckpoint(const std::string& backupPath) {
    // Create parent directory only (RocksDB will create the final directory)
    fs::path backup_path(backupPath);
    fs::path parent_path = backup_path.parent_path();

    try {
        if (!parent_path.empty() && !fs::exists(parent_path)) {
            fs::create_directories(parent_path);
        }
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to create parent directory: " + std::string(e.what()));
        return false;
    }

    // Check if target directory already exists (RocksDB requires it doesn't exist)
    if (fs::exists(backupPath)) {
        logger.error("Backup directory already exists: " + backupPath);
        return false;
    }

    // Escape single quotes in the path for MySQL
    std::string escaped_path = backupPath;
    size_t pos = 0;
    while ((pos = escaped_path.find("'", pos)) != std::string::npos) {
        escaped_path.replace(pos, 1, "\\'");
        pos += 2;
    }

    // Execute the RocksDB checkpoint command
    std::string query = "SET GLOBAL rocksdb_create_checkpoint = '" + escaped_path + "'";
    logger.info("Creating RocksDB checkpoint at: " + backupPath);

    if (!executeQuery(query)) {
        return false;
    }

    logger.info("RocksDB checkpoint created successfully");
    return true;
}

// Lock Management Methods

bool IncrementalBackup::acquireBackupLock() {
    logger.info("Acquiring Percona LOCK TABLES FOR BACKUP");

    if (!executeQuery("LOCK TABLES FOR BACKUP")) {
        logger.error("Failed to acquire LOCK TABLES FOR BACKUP");
        return false;
    }

    lockAcquired_ = true;
    logger.info("Backup lock acquired successfully");
    return true;
}

void IncrementalBackup::releaseBackupLock() {
    if (!lockAcquired_) {
        return;
    }

    logger.info("Releasing backup lock");
    executeQuery("UNLOCK TABLES");
    lockAcquired_ = false;
    logger.info("Backup lock released");
}

// Helper Methods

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

// InnoDB Backup Methods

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
        logger.info("Copied: " + src.filename().string() + " (" +
                   std::to_string(fs::file_size(src)) + " bytes)");
        return true;
    } catch (const fs::filesystem_error& e) {
        hasError = true;
        std::lock_guard<std::mutex> lock(errorMutex);
        errorMsg = "Failed to copy " + src.filename().string() + ": " + std::string(e.what());
        logger.error(errorMsg);
        return false;
    }
}

bool IncrementalBackup::copyInnoDBSystemFiles(const std::string& srcDir, const std::string& backupPath) {
    // Critical InnoDB files that must be copied
    std::vector<std::string> systemFiles = {
        "ibdata1",           // Shared tablespace (data dictionary, undo, etc.)
        "ib_buffer_pool",    // Buffer pool dump (optional but useful)
        "undo_001",          // Undo tablespace
        "undo_002"           // Undo tablespace
    };

    // Build list of files that exist
    std::vector<CopyTask> tasks;
    for (const auto& file : systemFiles) {
        fs::path srcPath = fs::path(srcDir) / file;
        if (!fs::exists(srcPath)) {
            logger.warning("InnoDB file not found: " + file + " (may not exist in this installation)");
            continue;
        }

        fs::path dstPath = fs::path(backupPath) / file;
        tasks.push_back({srcPath, dstPath, static_cast<size_t>(fs::file_size(srcPath))});
    }

    if (tasks.empty()) {
        logger.warning("No InnoDB system files found - database may not have InnoDB tables");
        return true;
    }

    // Parallel copy using one thread per file
    std::vector<std::thread> threads;
    std::atomic<bool> hasError{false};
    std::mutex errorMutex;
    std::string errorMsg;

    logger.info("Copying " + std::to_string(tasks.size()) + " InnoDB system files in parallel");

    for (const auto& task : tasks) {
        threads.emplace_back([this, &task, &hasError, &errorMutex, &errorMsg]() {
            copyFileWithErrorHandling(task.source, task.destination, hasError, errorMutex, errorMsg);
        });
    }

    // Wait for all threads to complete
    for (auto& thread : threads) {
        thread.join();
    }

    return !hasError;
}

bool IncrementalBackup::copyInnoDBTableFiles(const std::string& srcDir, const std::string& backupPath) {
    // Step 1: Scan directory and collect all .ibd files
    std::vector<CopyTask> tasks;

    try {
        for (const auto& entry : fs::recursive_directory_iterator(srcDir)) {
            if (entry.is_regular_file() && entry.path().extension() == ".ibd") {
                // Preserve directory structure: database_name/table_name.ibd
                fs::path relativePath = fs::relative(entry.path(), srcDir);
                fs::path dstPath = fs::path(backupPath) / relativePath;

                tasks.push_back({
                    entry.path(),
                    dstPath,
                    static_cast<size_t>(entry.file_size())
                });
            }
        }
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to scan InnoDB table files: " + std::string(e.what()));
        return false;
    }

    if (tasks.empty()) {
        logger.info("No InnoDB table files .ibd found");
        return true;
    }

    // Step 2: Sort by size (largest first) for better load balancing
    std::sort(tasks.begin(), tasks.end(), [](const CopyTask& a, const CopyTask& b) {
        return a.size > b.size;
    });

    // Step 3: Parallel copy using configurable thread count
    int numThreads = std::min(backupThreads_, static_cast<int>(tasks.size()));
    std::vector<std::thread> threads;
    std::atomic<bool> hasError{false};
    std::mutex errorMutex;
    std::string errorMsg;
    std::atomic<int> copiedCount{0};

    logger.info("Copying " + std::to_string(tasks.size()) + " InnoDB table files using " +
               std::to_string(numThreads) + " threads");

    // Distribute tasks across threads
    for (int threadId = 0; threadId < numThreads; ++threadId) {
        threads.emplace_back([this, threadId, numThreads, &tasks, &hasError, &errorMutex,
                             &errorMsg, &copiedCount]() {
            // Each thread processes every Nth task (round-robin for load balancing)
            for (size_t i = threadId; i < tasks.size(); i += numThreads) {
                if (hasError) break;  // Stop if any thread encountered an error

                if (copyFileWithErrorHandling(tasks[i].source, tasks[i].destination,
                                             hasError, errorMutex, errorMsg)) {
                    copiedCount++;
                }
            }
        });
    }

    // Wait for all threads to complete
    for (auto& thread : threads) {
        thread.join();
    }

    if (hasError) {
        return false;
    }

    logger.info("Copied " + std::to_string(copiedCount.load()) + " InnoDB table files");
    return true;
}

bool IncrementalBackup::backupInnoDBDataFiles(const std::string& backupPath) {
    std::string dataDir = getMySQLDataDir();
    if (dataDir.empty()) {
        logger.error("Failed to get MySQL data directory");
        return false;
    }

    logger.info("MySQL data directory: " + dataDir);

    std::string innodbBackupPath = backupPath + "/innodb";

    // Create InnoDB backup directory
    try {
        fs::create_directories(innodbBackupPath);
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to create InnoDB backup directory: " + std::string(e.what()));
        return false;
    }

    logger.info("Backing up InnoDB system files");

    // Copy InnoDB system files (must be done while lock is held)
    if (!copyInnoDBSystemFiles(dataDir, innodbBackupPath)) {
        return false;
    }

    logger.info("Backing up InnoDB table files");

    // Copy per-table .ibd files from all databases
    if (!copyInnoDBTableFiles(dataDir, innodbBackupPath)) {
        return false;
    }

    logger.info("InnoDB data files backed up successfully");
    return true;
}

bool IncrementalBackup::backupSystemDirectories(const std::string& backupPath) {
    std::string dataDir = getMySQLDataDir();
    if (dataDir.empty()) {
        logger.error("Failed to get MySQL data directory");
        return false;
    }

    logger.info("Backing up MySQL system directories");

    // List of critical system directories to backup
    std::vector<std::string> systemDirs = {
        "#innodb_redo",      // MySQL 8.0.30+ redo log directory (CRITICAL)
        "#innodb_temp",      // InnoDB temporary tablespace
        "mysql",             // System database physical files
        "performance_schema",// Performance schema
        "sys"                // Sys schema
    };

    std::string systemBackupPath = backupPath + "/system_dirs";

    // Create system directories backup path
    try {
        fs::create_directories(systemBackupPath);
    } catch (const fs::filesystem_error& e) {
        logger.error("Failed to create system directories backup path: " + std::string(e.what()));
        return false;
    }

    int copiedDirs = 0;
    int skippedDirs = 0;

    for (const std::string& dirName : systemDirs) {
        fs::path sourceDir = fs::path(dataDir) / dirName;
        fs::path destDir = fs::path(systemBackupPath) / dirName;

        if (!fs::exists(sourceDir)) {
            logger.warning("System directory not found, skipping: " + dirName);
            skippedDirs++;
            continue;
        }

        if (!fs::is_directory(sourceDir)) {
            logger.warning("Not a directory, skipping: " + dirName);
            skippedDirs++;
            continue;
        }

        try {
            // Copy entire directory recursively
            fs::copy(sourceDir, destDir,
                    fs::copy_options::recursive |
                    fs::copy_options::overwrite_existing);

            copiedDirs++;
            logger.info("Copied system directory: " + dirName);
        } catch (const fs::filesystem_error& e) {
            logger.error("Failed to copy system directory " + dirName + ": " + std::string(e.what()));
            return false;
        }
    }

    logger.info("System directories backup complete: " + std::to_string(copiedDirs) +
                " copied, " + std::to_string(skippedDirs) + " skipped");

    return true;
}

// MySQL System Database Backup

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

// Metadata Methods

bool IncrementalBackup::recordBinaryLogPosition(const std::string& backupPath) {
    if (!executeQuery("SHOW MASTER STATUS")) {
        logger.warning("Failed to execute SHOW MASTER STATUS");
        return true;  // Not critical if binlog is disabled
    }

    MYSQL_RES* result = mysql_store_result(mysql_conn_);
    if (!result) {
        logger.warning("No binary log position available (binary logging may be disabled)");
        return true;  // Not critical
    }

    MYSQL_ROW row = mysql_fetch_row(result);
    if (row && row[0] && row[1]) {
        std::string binlogFile = row[0];
        std::string binlogPos = row[1];

        std::ofstream out(backupPath + "/binlog_info.txt");
        out << "File: " << binlogFile << "\n";
        out << "Position: " << binlogPos << "\n";
        out.close();

        logger.info("Binary log position: " + binlogFile + ":" + binlogPos);
    } else {
        logger.warning("Binary log position not available");
    }

    mysql_free_result(result);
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

bool IncrementalBackup::copyBinaryLogs(const std::string& backupPath) {
    // Use cached MySQL data directory (thread-safe)

    // Create binlogs subdirectory in backup
    fs::path binlogBackupDir = fs::path(backupPath) / "binlogs";
    try {
        fs::create_directories(binlogBackupDir);
    } catch (const fs::filesystem_error& e) {
        logger.warning("Failed to create binlog backup directory: " + std::string(e.what()));
        return true;  // Not critical
    }

    int copiedCount = 0;
    size_t totalSize = 0;

    try {
        // Iterate through MySQL data directory and find binary log files
        for (const auto& entry : fs::directory_iterator(mysqlDataDir_)) {
            if (!entry.is_regular_file()) continue;

            std::string filename = entry.path().filename().string();

            // Check if file is a binary log (ends with .0* or is binlog.index)
            if (filename.find("-bin.") != std::string::npos ||
                filename == "binlog.index" ||
                filename.find("mysql-bin.") != std::string::npos) {

                try {
                    fs::copy_file(entry.path(), binlogBackupDir / filename,
                                fs::copy_options::overwrite_existing);
                    copiedCount++;
                    totalSize += entry.file_size();
                } catch (const fs::filesystem_error& e) {
                    logger.warning("Failed to backup binlog " + filename + ": " + std::string(e.what()));
                }
            }
        }

        if (copiedCount > 0) {
            double sizeMB = totalSize / (1024.0 * 1024.0);
            logger.info("Backed up " + std::to_string(copiedCount) + " binary log files (" +
                       std::to_string(static_cast<int>(sizeMB)) + " MB)");
        } else {
            logger.info("No binary log files found to backup");
        }

    } catch (const fs::filesystem_error& e) {
        logger.warning("Error scanning for binary logs: " + std::string(e.what()));
    }

    return true;  // Not critical
}
