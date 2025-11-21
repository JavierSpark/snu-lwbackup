#include "Orchestrator.h"
#include "Utils.h"
#include "BackupManifest.h"
#include "SSTFileManager.h"
#include <sstream>

Orchestrator::Orchestrator(const Config& config, Logger& logger)
    : config(config),
      logger(logger),
      backupDir_(config.getBackupDir()),
      workDir_(config.getWorkDir()),
      defaultBackupTime_(config.getDefaultBackupTime()) {}

void Orchestrator::run() {
    // Ensure the backup directory exists
    if (!Utils::directoryExists(backupDir_)) {
        logger.error("Error: Backup directory " + backupDir_ + " not found.");
        return;
    }

    if (isBackupNeeded()) {
        logger.info("Backup needed. Running the backup logic script");
        performBackup();
    } else {
        logger.info("No backup needed at this time.");
    }
}

bool Orchestrator::isBackupNeeded() {
    // Get the timestamp of the most recent backup file
    time_t lastBackupTimestamp = Utils::getLatestFileTimestamp(backupDir_);

    // Get current time
    time_t currentTimestamp = Utils::getCurrentTimestamp();

    // Calculate time difference
    time_t timeDifference = currentTimestamp - lastBackupTimestamp;

    logger.info("Last backup was " + std::to_string(timeDifference) + " seconds ago.");

    return timeDifference > defaultBackupTime_;
}

void Orchestrator::performBackup() {
    logger.info("Running incremental backup");

    // Create and run backup
    IncrementalBackup backup(config, logger);
    BackupResult result = backup.execute();

    if (!result.success || result.backupName.empty()) {
        logger.error("Error: Failed to get backup name from incremental_backup");
        return;
    }

    logger.info("Incremental backup finished. Backup name: " + result.backupName);

    // Post-process backup
    postProcessBackup(result);
}

void Orchestrator::postProcessBackup(const BackupResult& result) {
    logger.info("Starting tar archive, send STT files, and JSON generation in parallel");

    bool isIncremental = (result.type == "incremental");
    size_t SSTDeltaSize = 0;

    std::thread tarThread([this, &result]() {
        this->createMetadataFile(result.backupName);
    });

    std::thread rsyncThread([this, &result, &SSTDeltaSize, isIncremental]() {
        if (isIncremental) {
            SSTDeltaSize = this->backupSSTFilesDelta(result.backupName);
        }
    });

    // Wait for all threads to complete
    logger.info("Waiting for tar, send STT files, and JSON to complete");

    tarThread.join();
    rsyncThread.join();
    this->generateAndSyncJSON(result, SSTDeltaSize);

    logger.info("All post-processing tasks completed.");
}

void Orchestrator::createMetadataFile(const std::string& backupName) {
    std::ostringstream cmd;
    cmd << "cd " << Utils::escapeShellArg(workDir_) << " && "
        << "tar --exclude='*/.rocksdb/*.sst' -czf "
        << Utils::escapeShellArg(backupName + ".tar.gz") << " "
        << Utils::escapeShellArg(backupName);

    logger.info("Creating tar archive");
    std::string output;
    int exitCode = Utils::executeCommandWithStatus(cmd.str(), output);

    if (exitCode == 0) {
        logger.info("Tar archive created successfully: " + workDir_ + "/" + backupName + ".tar.gz");

        // Rsync tar file to backup directory
        std::ostringstream rsyncCmd;
        rsyncCmd << "rsync -avrPcz "
                 << Utils::escapeShellArg(workDir_ + "/" + backupName + ".tar.gz") << " "
                 << Utils::escapeShellArg(backupDir_ + "/Backups/" + backupName + "/");

        std::string rsyncOutput;
        int rsyncExitCode = Utils::executeCommandWithStatus(rsyncCmd.str(), rsyncOutput);
        if (rsyncExitCode != 0) {
            logger.error("Failed to rsync tar file: exit code " + std::to_string(rsyncExitCode));
            if (!rsyncOutput.empty()) {
                logger.error("Rsync output: " + rsyncOutput);
            }
        } else {
            logger.info("Tar file synced successfully to backup directory");
        }
    } else {
        logger.error("Warning: Tar archive creation failed with exit code " + std::to_string(exitCode));
    }
}

size_t Orchestrator::backupSSTFilesDelta(const std::string& backupName) {
    logger.info("Starting delta-based SST file backup");

    // Init SSTFileManager
    std::string cacheFilePath = backupDir_ + "/.sst_checksums.cache";
    size_t numThreads = config.getBackupThreads();
    SSTFileManager sstManager(cacheFilePath, numThreads, logger);

    // Get  SST pool common files (from backupDir)
    fs::path poolDir = fs::path(backupDir_) / "SSTFiles";
    std::vector<SSTFileInfo> poolFiles = sstManager.getSSTFiles(poolDir);

    // Get checkpoint SST files (from backup in progress)
    fs::path checkpointDir = fs::path(workDir_) / backupName / ".rocksdb";
    std::vector<SSTFileInfo> checkpointFiles = sstManager.getSSTFiles(checkpointDir);

    // Compute delta (files in checkpoint not yet in pool)
    std::vector<SSTFileInfo> deltaFiles = sstManager.computeDelta(checkpointFiles, poolFiles);

    if (deltaFiles.empty()) {
        logger.info("No new SST files to transfer");
        sstManager.saveCache();
        return 0;
    }

    // Transfer delta files using rsync
    logger.info("Transferring " + std::to_string(deltaFiles.size()) + " delta SST files");

    // Create destination directory
    if (!fs::exists(poolDir)) {
        Utils::createDirectories(poolDir);
    }

    // Build list of files to transfer
    int successCount = 0;
    int failCount = 0;
    size_t totalNewSSTSize = 0;

    for (const auto& file : deltaFiles) {
        std::ostringstream cmd;
        cmd << "sg mysql -c \"rsync -rlpz --no-times "
            << Utils::escapeShellArg(file.filepath) << " "
            << Utils::escapeShellArg(poolDir.string() + "/") << "\"";

        std::string output;
        int exitCode = Utils::executeCommandWithStatus(cmd.str(), output);

        if (exitCode == 0) {
            successCount++;
            totalNewSSTSize += file.size;
        } else {
            failCount++;
            logger.error("Failed to transfer " + fs::path(file.filepath).filename().string() +
                        " (exit code: " + std::to_string(exitCode) + ")");
        }
    }

    logger.info("SST transfer complete. Success: " + std::to_string(successCount) +
                ", Failed: " + std::to_string(failCount) +
                ", Total size: " + std::to_string(totalNewSSTSize) + " bytes");

    // Save cache for next run
    sstManager.saveCache();

    // Log statistics
    logger.info("Cache statistics - Hits: " + std::to_string(sstManager.getCacheHits()) +
                ", Misses: " + std::to_string(sstManager.getCacheMisses()));

    return totalNewSSTSize;
}

void Orchestrator::generateAndSyncJSON(const BackupResult& result, size_t SSTDeltaSize) {
    logger.info("Generating backup manifest JSON");
    logger.info("Critical section duration: " + std::to_string(result.criticalSectionDurationMs) + " ms");

    // Generate manifest
    BackupManifest manifest = BackupManifest::generateFromBackup(
        result.backupName,
        result.type,
        result.startTime,
        result.completionTime,
        workDir_,
        backupDir_,
        SSTDeltaSize,
        result.criticalSectionDurationMs
    );

    // Prepares and sends JSON file
    fs::path jsonPath = fs::path(workDir_) / (result.backupName + ".json");
    if (manifest.writeToFile(jsonPath)) {
        logger.info("JSON manifest created successfully: " + jsonPath.string());

        // Rsync JSON file to backup directory
        std::ostringstream cmd;
        cmd << "rsync -avrPcz "
            << Utils::escapeShellArg(jsonPath.string()) << " "
            << Utils::escapeShellArg(backupDir_ + "/Backups/" + result.backupName + "/");

        Utils::executeCommand(cmd.str());
        logger.info("JSON manifest synced to backup directory");
    } else {
        logger.error("Failed to create JSON manifest");
    }
}
