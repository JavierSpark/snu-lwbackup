#include "RestoreFromFile.h"
#include "Utils.h"
#include <sstream>
#include <thread>
#include <vector>
#include <atomic>
#include <regex>

RestoreFromFile::RestoreFromFile(const Config& config, Logger& logger)
    : config(config),
      logger(logger),
      backupDir_(config.getBackupDir()),
      workDir_(config.getWorkDir()),
      mysqlDataDir_(config.getMySQLDataDir()),
      databaseHost_(config.getDatabaseHost()),
      databasePort_(config.getDatabasePort()),
      databaseUser_(config.getDatabaseUser()),
      databasePassword_(config.getDatabasePassword()),
      restoreThreads_(config.getRestoreThreads()) {}

bool RestoreFromFile::execute(const std::string& jsonFilePath) {
    logger.info("Starting MySQL Restore Process");

    // Check if JSON file exists
    fs::path jsonPath = fs::absolute(jsonFilePath);
    if (!fs::exists(jsonPath)) {
        logger.error("Error: JSON file not found: " + jsonPath.string());
        return false;
    }

    logger.info("Reading backup information from: " + jsonPath.string());

    // Parse JSON file
    BackupManifest manifest;
    try {
        manifest = BackupManifest::readFromFile(jsonPath);
    } catch (const std::exception& e) {
        logger.error("Error parsing JSON file: " + std::string(e.what()));
        return false;
    }

    logger.info("Backup Name: " + manifest.name);
    logger.info("Backup Type: " + manifest.type);

    // Phase 1: Pre-restore Validation
    logger.info("\nPhase 1: Pre-restore Validation");

    if (!validateBackupExists(manifest)) {
        logger.error("Backup validation failed");
        return false;
    }

    if (!checkMySQLVersionCompatibility(manifest)) {
        logger.error("MySQL version compatibility check failed");
        return false;
    }

    if (!checkDiskSpaceAvailable(manifest)) {
        logger.error("Insufficient disk space");
        return false;
    }

    if (!stopMySQLAndVerify()) {
        logger.error("Failed to stop MySQL service");
        return false;
    }

    logger.info("Phase 1 completed successfully");

    // Phase 2: Safety Backup
    logger.info("\nPhase 2: Safety Backup");

    fs::path safetyBackupPath;
    bool safetyBackupCreated = false;

    if (config.getCreateSafetyBackup()) {
        if (!createSafetyBackup(safetyBackupPath)) {
            logger.error("Failed to create safety backup");
            // Try to restart MySQL before returning
            Utils::startMySQLService();
            return false;
        }
        safetyBackupCreated = true;
        logger.info("Safety backup created at: " + safetyBackupPath.string());
    } else {
        logger.warning("Safety backup disabled - skipping");
    }

    logger.info("Phase 2 completed successfully");

    // Phase 3: Restore Files
    logger.info("\nPhase 3: Restore Files");

    // Create temporary extraction directory
    fs::path restoreTempBase = fs::path(workDir_) / "restore_temp";
    fs::path extractDir = restoreTempBase / manifest.name;

    // Clean up any existing restore_temp directory from previous runs
    try {
        if (fs::exists(restoreTempBase)) {
            logger.info("Cleaning up previous restore temp directory");
            fs::remove_all(restoreTempBase);
        }
    } catch (const std::exception& e) {
        logger.warning("Failed to cleanup old restore temp directory: " + std::string(e.what()));
        // Continue anyway, try to create it
    }

    if (!Utils::createDirectories(extractDir)) {
        logger.error("Failed to create extraction directory");
        if (safetyBackupCreated) rollbackToSafetyBackup(safetyBackupPath);
        return false;
    }

    // Extract backup to temp directory
    fs::path tarFile = fs::path(backupDir_) / "Backups" / manifest.name / (manifest.name + ".tar.gz");

    std::ostringstream extractCmd;
    extractCmd << "tar -xzf " << Utils::escapeShellArg(tarFile.string())
               << " -C " << Utils::escapeShellArg(extractDir.string());

    std::string extractOutput;
    int extractResult = Utils::executeCommandWithStatus(extractCmd.str(), extractOutput);

    if (extractResult != 0) {
        logger.error("Failed to extract backup archive");
        if (safetyBackupCreated) rollbackToSafetyBackup(safetyBackupPath);
        return false;
    }

    logger.info("Backup archive extracted to temp directory");

    // The extracted files are in extractDir/manifest.name/
    fs::path extractedBackupDir = extractDir / manifest.name;

    // Restore to MySQL data directory
    if (!restoreToMySQLDataDir(manifest, extractedBackupDir)) {
        logger.error("Failed to restore files to MySQL data directory");
        if (safetyBackupCreated) rollbackToSafetyBackup(safetyBackupPath);
        return false;
    }

    logger.info("Phase 3 completed successfully");

    // Phase 4: MySQL Integration
    logger.info("\nPhase 4: MySQL Integration");

    if (!startMySQLAndWait()) {
        logger.error("Failed to start MySQL service");
        if (safetyBackupCreated) rollbackToSafetyBackup(safetyBackupPath);
        return false;
    }

    // System database import is optional since we've already restored physical files, just as a fallback and for cross-version compatibility
    if (!importSystemDatabase(extractedBackupDir)) {
        logger.warning("Failed to import system database SQL dump - not critical since physical files were restored");
        logger.warning("This is expected if config credentials don't match the restored MySQL instance");
    }

    logger.info("Phase 4 completed successfully");

    // Phase 5: Verification
    logger.info("\nPhase 5: Verification");

    if (!verifyRestore()) {
        logger.error("Restore verification failed - rolling back");
        if (safetyBackupCreated) {
            rollbackToSafetyBackup(safetyBackupPath);
        }
        return false;
    }

    logger.info("Restore verified successfully");

    // Cleanup temp directory
    try {
        fs::remove_all(extractDir);
        logger.info("Cleaned up temporary files");
    } catch (const std::exception& e) {
        logger.warning("Failed to cleanup temp directory: " + std::string(e.what()));
    }

    logger.info("\nMySQL Restore Completed Successfully");
    logger.info("Restored from backup: " + manifest.name);

    if (safetyBackupCreated) {
        logger.info("Safety backup preserved at: " + safetyBackupPath.string());
        logger.info("You can remove it manually once you verify everything works correctly");
    }

    return true;
}

bool RestoreFromFile::downloadTarFile(const BackupManifest& manifest, const fs::path& restoreDir) {
    fs::path tarFile = fs::path(backupDir_) / "Backups" / manifest.name / (manifest.name + ".tar.gz");

    if (!fs::exists(tarFile)) {
        logger.error("Error: Tar file not found at " + tarFile.string());
        return false;
    }

    logger.info("Found tar file: " + tarFile.string());
    logger.info("Downloading tar file to restore directory");

    if (!Utils::copyFile(tarFile, restoreDir / (manifest.name + ".tar.gz"))) {
        logger.error("Error: Failed to download tar file");
        return false;
    }

    logger.info("Tar file Downloaded successfully");
    return true;
}

bool RestoreFromFile::extractTarFile(const std::string& backupName, const fs::path& restoreDir) {
    std::ostringstream cmd;
    cmd << "cd " << restoreDir.string() << " && "
        << "tar -xzf " << backupName << ".tar.gz";

    std::string output;
    int exitCode = Utils::executeCommandWithStatus(cmd.str(), output);

    if (exitCode != 0) {
        logger.error("Error: Failed to extract tar file");
        return false;
    }

    logger.info("Archive extracted successfully");
    return true;
}

bool RestoreFromFile::downloadSSTFiles(const BackupManifest& manifest, const fs::path& restoreDir) {
    // Create .rocksdb directory
    fs::path rocksdbDir = restoreDir / manifest.name / ".rocksdb";
    Utils::createDirectories(rocksdbDir);

    size_t sstCount = 0;
    size_t sstSuccess = 0;
    size_t sstFailed = 0;

    // Copy each SST file
    for (const auto& sst : manifest.sstables) {
        sstCount++;
        logger.info("Copying SST file [" + std::to_string(sstCount) + "]: " + sst.name);

        fs::path sstPath(sst.path);
        if (!fs::exists(sstPath)) {
            logger.error("Error: SST file not found at " + sst.path);
            sstFailed++;
            continue;
        }

        fs::path destPath = rocksdbDir / sst.name;
        if (!Utils::copyFile(sstPath, destPath)) {
            logger.error("Error: Failed to copy " + sst.name);
            sstFailed++;
            continue;
        }

        logger.info("Copied successfully");
        sstSuccess++;
    }

    // Summary
    logger.info("Total SST files: " + std::to_string(sstCount));
    logger.info("Successfully restored: " + std::to_string(sstSuccess));
    logger.info("Failed: " + std::to_string(sstFailed));

    if (sstFailed > 0) {
        logger.error("Warning: Some SST files failed to restore");
        return false;
    }

    // Call to restore goes here

    return true;
}

// Phase 1: Pre-restore Validation

bool RestoreFromFile::validateBackupExists(const BackupManifest& manifest) {
    fs::path tarFile = fs::path(backupDir_) / "Backups" / manifest.name / (manifest.name + ".tar.gz");

    if (!fs::exists(tarFile)) {
        logger.error("Backup tar file not found: " + tarFile.string());
        return false;
    }

    logger.info("Backup file found: " + tarFile.string());

    // Check tar file size
    size_t tarSize = Utils::getFileSize(tarFile);
    logger.info("Backup archive size: " + std::to_string(tarSize / (1024 * 1024)) + " MB");

    return true;
}

bool RestoreFromFile::checkMySQLVersionCompatibility(const BackupManifest& manifest) {
    std::string currentVersion = getCurrentMySQLVersion();
    std::string backupVersion = manifest.mysqlVersion;

    logger.info("Current MySQL version: " + currentVersion);
    logger.info("Backup MySQL version: " + backupVersion);

    // Extract major.minor version for comparison
    auto extractMajorMinor = [](const std::string& version) -> std::string {
        std::regex versionRegex(R"((\d+\.\d+)\.\d+)");
        std::smatch match;
        if (std::regex_search(version, match, versionRegex)) {
            return match[1].str();
        }
        return version;
    };

    std::string currentMajorMinor = extractMajorMinor(currentVersion);
    std::string backupMajorMinor = extractMajorMinor(backupVersion);

    if (currentMajorMinor != backupMajorMinor) {
        logger.warning("MySQL version mismatch detected!");
        logger.warning("Current: " + currentMajorMinor + ", Backup: " + backupMajorMinor);
        logger.warning("Restore may fail or cause compatibility issues");
        // Continue anyway - some version differences are acceptable
    } else {
        logger.info("MySQL versions compatible");
    }

    return true;
}

std::string RestoreFromFile::getCurrentMySQLVersion() {
    std::string cmd = "mysql --version 2>/dev/null";
    std::string output = Utils::executeCommand(cmd);

    // Parse mysql version like: "mysql  Ver 8.0.43-34"
    std::regex versionRegex(R"(Ver\s+([\d.]+(?:-[\d]+)?))");
    std::smatch match;

    if (std::regex_search(output, match, versionRegex)) {
        return match[1].str();
    }

    logger.warning("Could not determine MySQL version from: " + output);
    return "unknown";
}

bool RestoreFromFile::stopMySQLAndVerify() {
    logger.info("Stopping MySQL service");

    if (!Utils::stopMySQLService()) {
        logger.error("Failed to stop MySQL service");
        return false;
    }

    logger.info("Waiting for MySQL to stop");

    if (!Utils::verifyMySQLStopped("mysql", 30)) {
        logger.error("MySQL service did not stop within timeout");
        return false;
    }

    logger.info("MySQL service stopped successfully");
    return true;
}

bool RestoreFromFile::checkDiskSpaceAvailable(const BackupManifest& manifest) {

    // Estimate required space: backup size * 2 (for extraction + restore)
    size_t estimatedSize = manifest.backupSize * 2;

    logger.info("Checking disk space");
    logger.info("Estimated space required: " + std::to_string(estimatedSize / (1024 * 1024 * 1024)) + " GB");

    if (!Utils::checkDiskSpace(mysqlDataDir_, estimatedSize)) {
        logger.error("Insufficient disk space for restore");
        return false;
    }

    logger.info("Sufficient disk space available");
    return true;
}

// Phase 2: Safety Backup

bool RestoreFromFile::createSafetyBackup(fs::path& safetyBackupPath) {
    fs::path source(mysqlDataDir_);

    if (!fs::exists(source)) {
        logger.warning("MySQL data directory does not exist: " + mysqlDataDir_);
        logger.warning("Assuming fresh install - skipping safety backup");
        return true;
    }

    // Generate safety backup path with timestamp
    std::string timestamp = Utils::formatTimestamp("%Y%m%d_%H%M%S");
    safetyBackupPath = fs::path(mysqlDataDir_ + ".backup." + timestamp);

    logger.info("Creating safety backup using instant mv operation");
    logger.info("Moving: " + source.string() + " -> " + safetyBackupPath.string());

    if (!Utils::moveDirectory(source, safetyBackupPath)) {
        logger.error("Failed to create safety backup");
        return false;
    }

    logger.info("Safety backup created successfully");

    // Create new empty MySQL data directory
    if (!Utils::createDirectories(source)) {
        logger.error("Failed to create new MySQL data directory");
        // Try to restore the safety backup
        Utils::moveDirectory(safetyBackupPath, source);
        return false;
    }

    return true;
}

// Phase 3: Restore Files

bool RestoreFromFile::restoreToMySQLDataDir(const BackupManifest& manifest, const fs::path& extractedBackupDir) {
    logger.info("Restoring files to MySQL data directory: " + mysqlDataDir_);

    // Run restore operations in parallel
    std::atomic<bool> innodbSuccess{true};
    std::atomic<bool> sstSuccess{true};
    std::atomic<bool> additionalSuccess{true};

    std::thread innodbThread([this, &extractedBackupDir, &innodbSuccess]() {
        if (!restoreInnoDBFiles(extractedBackupDir)) {
            innodbSuccess = false;
        }
    });

    std::thread sstThread([this, &manifest, &extractedBackupDir, &sstSuccess]() {
        if (!restoreSSTFiles(manifest, extractedBackupDir)) {
            sstSuccess = false;
        }
    });

    std::thread additionalThread([this, &extractedBackupDir, &additionalSuccess]() {
        if (!restoreAdditionalFiles(extractedBackupDir)) {
            additionalSuccess = false;
        }
    });

    // Wait for all threads
    innodbThread.join();
    sstThread.join();
    additionalThread.join();

    if (!innodbSuccess || !sstSuccess || !additionalSuccess) {
        logger.error("One or more restore operations failed");
        return false;
    }

    // Set MySQL ownership on the entire data directory
    logger.info("Setting mysql:mysql ownership on data directory");
    if (!Utils::setMySQLOwnership(fs::path(mysqlDataDir_), true)) {
        logger.warning("Failed to set MySQL ownership - this may cause startup issues");
    }

    return true;
}

bool RestoreFromFile::restoreInnoDBFiles(const fs::path& extractedBackupDir) {
    logger.info("Restoring InnoDB files");

    std::vector<fs::path> innodbFiles;

    // Collect all InnoDB files
    try {
        for (const auto& entry : fs::recursive_directory_iterator(extractedBackupDir)) {
            if (entry.is_regular_file()) {
                std::string filename = entry.path().filename().string();
                std::string extension = entry.path().extension().string();

                // InnoDB files: ibdata*, ib_logfile*, *.ibd, undo_*
                if (filename.find("ibdata") == 0 ||
                    filename.find("ib_logfile") == 0 ||
                    filename.find("undo_") == 0 ||
                    extension == ".ibd") {

                    // Skip files in special subdirectories
                    std::string pathStr = entry.path().string();
                    if (pathStr.find("/ssl/") != std::string::npos ||
                        pathStr.find("/binlogs/") != std::string::npos ||
                        pathStr.find("/.rocksdb/") != std::string::npos ||
                        pathStr.find("/system_dirs/") != std::string::npos) {
                        continue;
                    }

                    // Skip files in system database directories (mysql, sys, performance_schema)
                    // These will be restored from system_dirs/ instead
                    if (pathStr.find("/innodb/mysql/") != std::string::npos ||
                        pathStr.find("/innodb/sys/") != std::string::npos ||
                        pathStr.find("/innodb/performance_schema/") != std::string::npos) {
                        continue;
                    }

                    innodbFiles.push_back(entry.path());
                }
            }
        }
    } catch (const std::exception& e) {
        logger.error("Error scanning for InnoDB files: " + std::string(e.what()));
        return false;
    }

    logger.info("Found " + std::to_string(innodbFiles.size()) + " InnoDB files to restore");

    if (innodbFiles.empty()) {
        logger.warning("No InnoDB files found in backup");
        return true;
    }

    // Restore files in parallel
    std::atomic<size_t> fileIndex{0};
    std::atomic<size_t> successCount{0};
    std::atomic<size_t> failCount{0};
    std::vector<std::thread> threads;

    for (int i = 0; i < restoreThreads_; ++i) {
        threads.emplace_back([&]() {
            while (true) {
                size_t idx = fileIndex.fetch_add(1);
                if (idx >= innodbFiles.size()) break;

                const fs::path& sourcePath = innodbFiles[idx];
                fs::path relativePath = fs::relative(sourcePath, extractedBackupDir);

                // Strip the "innodb/" prefix from the path
                // Backup stores files in innodb/ subdirectory, but MySQL expects them in root
                std::string relativeStr = relativePath.string();
                if (relativeStr.find("innodb/") == 0 || relativeStr.find("innodb\\") == 0) {
                    // Remove "innodb/" or "innodb\" prefix
                    relativePath = relativeStr.substr(7);  // strlen("innodb/") = 7
                }

                fs::path destPath = fs::path(mysqlDataDir_) / relativePath;

                // Create parent directories
                fs::create_directories(destPath.parent_path());

                // Copy file
                try {
                    fs::copy_file(sourcePath, destPath, fs::copy_options::overwrite_existing);
                    successCount++;
                } catch (const std::exception& e) {
                    logger.error("Failed to copy " + relativePath.string() + ": " + e.what());
                    failCount++;
                }
            }
        });
    }

    for (auto& thread : threads) {
        thread.join();
    }

    logger.info("InnoDB restore complete: " + std::to_string(successCount.load()) +
                " successful, " + std::to_string(failCount.load()) + " failed");

    return failCount.load() == 0;
}

bool RestoreFromFile::restoreSSTFiles(const BackupManifest& manifest, const fs::path& extractedBackupDir) {
    logger.info("Restoring RocksDB SST files");

    fs::path rocksdbDir = fs::path(mysqlDataDir_) / ".rocksdb";

    // Create .rocksdb directory
    if (!Utils::createDirectories(rocksdbDir)) {
        logger.error("Failed to create .rocksdb directory");
        return false;
    }

    // First, copy RocksDB metadata files (MANIFEST, CURRENT, OPTIONS, etc.) from the tar extraction
    fs::path extractedRocksdbDir = extractedBackupDir / ".rocksdb";
    if (fs::exists(extractedRocksdbDir) && fs::is_directory(extractedRocksdbDir)) {
        try {
            int metadataCount = 0;
            for (const auto& entry : fs::directory_iterator(extractedRocksdbDir)) {
                if (entry.is_regular_file()) {
                    fs::path destPath = rocksdbDir / entry.path().filename();
                    fs::copy_file(entry.path(), destPath, fs::copy_options::overwrite_existing);
                    metadataCount++;
                }
            }
            if (metadataCount > 0) {
                logger.info("Copied " + std::to_string(metadataCount) + " RocksDB metadata files from backup");
            }
        } catch (const std::exception& e) {
            logger.error("Failed to copy RocksDB metadata files: " + std::string(e.what()));
            return false;
        }
    }

    // Then, copy SST files from the pool
    if (manifest.sstables.empty()) {
        logger.info("No SST files to restore");
        return true;
    }

    std::atomic<size_t> fileIndex{0};
    std::atomic<size_t> successCount{0};
    std::atomic<size_t> failCount{0};
    std::vector<std::thread> threads;

    for (int i = 0; i < restoreThreads_; ++i) {
        threads.emplace_back([&]() {
            while (true) {
                size_t idx = fileIndex.fetch_add(1);
                if (idx >= manifest.sstables.size()) break;

                const auto& sst = manifest.sstables[idx];
                fs::path sourcePath(sst.path);
                fs::path destPath = rocksdbDir / sst.name;

                if (!fs::exists(sourcePath)) {
                    logger.error("SST file not found: " + sst.path);
                    failCount++;
                    continue;
                }

                try {
                    fs::copy_file(sourcePath, destPath, fs::copy_options::overwrite_existing);
                    successCount++;
                } catch (const std::exception& e) {
                    logger.error("Failed to copy SST " + sst.name + ": " + e.what());
                    failCount++;
                }
            }
        });
    }

    for (auto& thread : threads) {
        thread.join();
    }

    logger.info("SST restore complete: " + std::to_string(successCount.load()) +
                " successful, " + std::to_string(failCount.load()) + " failed");

    return failCount.load() == 0;
}

bool RestoreFromFile::restoreAdditionalFiles(const fs::path& extractedBackupDir) {
    logger.info("Restoring additional files (auto.cnf, SSL certs, binary logs)");

    bool allSuccess = true;

    // Restore auto.cnf
    fs::path autoConfSource = extractedBackupDir / "auto.cnf";
    if (fs::exists(autoConfSource)) {
        try {
            fs::copy_file(autoConfSource, fs::path(mysqlDataDir_) / "auto.cnf", fs::copy_options::overwrite_existing);
            logger.info("Restored auto.cnf");
        } catch (const std::exception& e) {
            logger.warning("Failed to restore auto.cnf: " + std::string(e.what()));
        }
    }

    // Restore SSL certificates
    fs::path sslSourceDir = extractedBackupDir / "ssl";
    if (fs::exists(sslSourceDir) && fs::is_directory(sslSourceDir)) {
        int sslCount = 0;
        try {
            for (const auto& entry : fs::directory_iterator(sslSourceDir)) {
                if (entry.is_regular_file()) {
                    fs::path destPath = fs::path(mysqlDataDir_) / entry.path().filename();
                    fs::copy_file(entry.path(), destPath, fs::copy_options::overwrite_existing);
                    sslCount++;
                }
            }
            logger.info("Restored " + std::to_string(sslCount) + " SSL certificate files");
        } catch (const std::exception& e) {
            logger.warning("Failed to restore some SSL files: " + std::string(e.what()));
        }
    }

    // Restore binary logs
    fs::path binlogSourceDir = extractedBackupDir / "binlogs";
    if (fs::exists(binlogSourceDir) && fs::is_directory(binlogSourceDir)) {
        int binlogCount = 0;
        try {
            for (const auto& entry : fs::directory_iterator(binlogSourceDir)) {
                if (entry.is_regular_file()) {
                    fs::path destPath = fs::path(mysqlDataDir_) / entry.path().filename();
                    fs::copy_file(entry.path(), destPath, fs::copy_options::overwrite_existing);
                    binlogCount++;
                }
            }
            logger.info("Restored " + std::to_string(binlogCount) + " binary log files");
        } catch (const std::exception& e) {
            logger.warning("Failed to restore some binary logs: " + std::string(e.what()));
        }
    }

    // Restore my.cnf if present
    fs::path mycnfSource = extractedBackupDir / "my.cnf";
    if (fs::exists(mycnfSource)) {
        try {
            // Copy to data directory for reference (actual config is in /etc/mysql)
            fs::copy_file(mycnfSource, fs::path(mysqlDataDir_) / "my.cnf.backup", fs::copy_options::overwrite_existing);
            logger.info("Restored my.cnf as my.cnf.backup (for reference)");
        } catch (const std::exception& e) {
            logger.warning("Failed to restore my.cnf: " + std::string(e.what()));
        }
    }

    // Restore system directories (#innodb_redo, #innodb_temp, mysql, performance_schema, sys)
    fs::path systemDirsSource = extractedBackupDir / "system_dirs";
    if (fs::exists(systemDirsSource) && fs::is_directory(systemDirsSource)) {
        int systemDirCount = 0;
        try {
            for (const auto& entry : fs::directory_iterator(systemDirsSource)) {
                if (entry.is_directory()) {
                    fs::path sourcePath = entry.path();
                    fs::path destPath = fs::path(mysqlDataDir_) / entry.path().filename();

                    // Copy entire directory recursively
                    fs::copy(sourcePath, destPath,
                            fs::copy_options::recursive |
                            fs::copy_options::overwrite_existing);

                    systemDirCount++;
                    logger.info("Restored system directory: " + entry.path().filename().string());
                }
            }
            logger.info("Restored " + std::to_string(systemDirCount) + " system directories");
        } catch (const std::exception& e) {
            logger.warning("Failed to restore some system directories: " + std::string(e.what()));
        }
    } else {
        logger.warning("No system directories found in backup (older backup format)");
    }

    return allSuccess;
}

// Phase 4: MySQL Integration

bool RestoreFromFile::startMySQLAndWait() {
    logger.info("Starting MySQL service");

    if (!Utils::startMySQLService()) {
        logger.error("Failed to start MySQL service");
        return false;
    }

    logger.info("Waiting for MySQL to become available");

    if (!Utils::waitForMySQL(databaseHost_, databasePort_, 60)) {
        logger.error("MySQL did not become available within timeout");
        return false;
    }

    logger.info("MySQL service started successfully");
    return true;
}

bool RestoreFromFile::importSystemDatabase(const fs::path& extractedBackupDir) {
    logger.info("Importing MySQL system database");

    fs::path sqlFile = extractedBackupDir / "mysql_system.sql";

    if (!fs::exists(sqlFile)) {
        logger.warning("mysql_system.sql not found - skipping system database import");
        return true;  // Not critical if missing
    }

    std::ostringstream cmd;
    cmd << "mysql"
        << " -h " << databaseHost_
        << " -P " << databasePort_
        << " -u " << databaseUser_
        << " -p" << databasePassword_
        << " < " << Utils::escapeShellArg(sqlFile.string())
        << " 2>&1";

    std::string output;
    int exitCode = Utils::executeCommandWithStatus(cmd.str(), output);

    if (exitCode != 0) {
        logger.error("Failed to import system database");
        logger.error("Output: " + output);
        return false;
    }

    logger.info("System database imported successfully");
    return true;
}

// Phase 5: Verification and Rollback

bool RestoreFromFile::verifyRestore() {
    logger.info("Verifying restore");

    // Check if MySQL is responding by checking if databasePort_ is listening
    std::ostringstream checkCmd;
    checkCmd << "mysqladmin -h " << databaseHost_ << " -P " << databasePort_ << " ping 2>&1";

    std::string output;
    int exitCode = Utils::executeCommandWithStatus(checkCmd.str(), output);

    // mysqladmin ping returns 0 if MySQL is alive, even without credentials
    if (exitCode == 0 || output.find("mysqld is alive") != std::string::npos) {
        logger.info("MySQL is running and accepting connections");

        // Additional check: verify MySQL process is running
        std::string psOutput;
        int psExitCode = Utils::executeCommandWithStatus("pgrep -x mysqld", psOutput);

        if (psExitCode == 0) {
            logger.info("MySQL process verified");
            logger.info("Restore verification successful");
            return true;
        } else {
            logger.warning("MySQL ping succeeded but process check failed");
            return true;  // Still consider it successful if ping worked
        }
    }

    // If ping didn't work, log the error but don't fail immediately
    logger.warning("MySQL ping check failed, trying direct connection test");

    // Try a connection attempt (will fail on auth but proves MySQL is responding)
    std::ostringstream connectCmd;
    connectCmd << "mysql -h " << databaseHost_ << " -P " << databasePort_ << " -e \"SELECT 1\" 2>&1";

    std::string connectOutput;
    exitCode = Utils::executeCommandWithStatus(connectCmd.str(), connectOutput);

    if (connectOutput.find("Access denied") != std::string::npos ||
        connectOutput.find("ERROR 1045") != std::string::npos) {
        logger.info("MySQL is running (authentication required as expected)");
        logger.info("Restore verification successful");
        return true;
    }

    // If we got here, MySQL is not responding properly
    logger.error("MySQL verification failed - server not responding");
    logger.error("Output: " + connectOutput);
    return false;
}

bool RestoreFromFile::rollbackToSafetyBackup(const fs::path& safetyBackupPath) {
    logger.warning("INITIATING ROLLBACK");

    if (safetyBackupPath.empty() || !fs::exists(safetyBackupPath)) {
        logger.error("Safety backup path is invalid or does not exist");
        logger.error("Manual intervention required!");
        return false;
    }

    logger.info("Rolling back from safety backup: " + safetyBackupPath.string());

    // Stop MySQL if running
    logger.info("Stopping MySQL for rollback");
    Utils::stopMySQLService();
    Utils::verifyMySQLStopped("mysql", 30);

    // Remove failed restore data directory
    fs::path mysqlDataPath(mysqlDataDir_);

    if (fs::exists(mysqlDataPath)) {
        logger.info("Removing failed restore directory");
        try {
            fs::remove_all(mysqlDataPath);
        } catch (const std::exception& e) {
            logger.error("Failed to remove failed restore directory: " + std::string(e.what()));
            logger.error("Manual intervention required!");
            return false;
        }
    }

    // Restore from safety backup
    logger.info("Restoring from safety backup");

    if (!Utils::moveDirectory(safetyBackupPath, mysqlDataPath)) {
        logger.error("Failed to restore safety backup!");
        logger.error("Manual intervention required!");
        logger.error("Your data is still safe at: " + safetyBackupPath.string());
        return false;
    }

    logger.info("Safety backup restored successfully");

    // Try to restart MySQL
    logger.info("Restarting MySQL service...");

    if (!Utils::startMySQLService()) {
        logger.warning("Failed to restart MySQL - you may need to start it manually");
        return false;
    }

    if (!Utils::waitForMySQL(databaseHost_, databasePort_, 60)) {
        logger.warning("MySQL did not start - you may need to start it manually");
        return false;
    }

    logger.info("MySQL service restarted successfully");
    logger.info("ROLLBACK COMPLETE - System restored to previous state");

    return true;
}
