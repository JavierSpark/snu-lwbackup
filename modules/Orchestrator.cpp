#include "Orchestrator.h"
#include "Utils.h"
#include "BackupManifest.h"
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

    // Launch three parallel tasks
    std::thread tarThread([this, &result]() {
        this->createMetadataFile(result.backupName);
    });

    std::thread rsyncThread([this, &result]() {
        this->rsyncSSTFiles(result.backupName);
    });

    std::thread jsonThread([this, &result]() {
        this->generateAndSyncJSON(result.backupName, result.startTime, result.completionTime);
    });

    // Wait for all threads to complete
    logger.info("Waiting for tar, send STT files, and JSON to complete");

    tarThread.join();
    rsyncThread.join();
    jsonThread.join();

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

void Orchestrator::rsyncSSTFiles(const std::string& backupName) {
    std::ostringstream cmd;
    cmd << "sg mysql -c \"rsync -rlpcz --no-times --omit-dir-times --include='*.sst' --exclude='*' "
        << Utils::escapeShellArg(workDir_ + "/" + backupName + "/.rocksdb/") << " "
        << Utils::escapeShellArg(backupDir_ + "/SSTFiles/") << "\"";

    logger.info("Sending SST files via rsync");
    std::string output;
    int exitCode = Utils::executeCommandWithStatus(cmd.str(), output);

    if (exitCode == 0) {
        logger.info("SST Files sent successfully via rsync");
    } else {
        logger.error("Warning: Rsync failed with exit code " + std::to_string(exitCode));
    }
}

void Orchestrator::generateAndSyncJSON(const std::string& backupName,
                                        const std::string& startTime,
                                        const std::string& completionTime) {
    // Determine backup type
    std::string backupType = "full";
    if (Utils::startsWith(backupName, "inc_")) {
        backupType = "incremental";
    }

    logger.info("Generating backup manifest JSON");

    // Generate manifest
    BackupManifest manifest = BackupManifest::generateFromBackup(
        backupName,
        backupType,
        startTime,
        completionTime,
        workDir_,
        backupDir_
    );

    // Prepares and sends JSON file
    fs::path jsonPath = fs::path(workDir_) / (backupName + ".json");
    if (manifest.writeToFile(jsonPath)) {
        logger.info("JSON manifest created successfully: " + jsonPath.string());

        // Rsync JSON file to backup directory
        std::ostringstream cmd;
        cmd << "rsync -avrPcz "
            << Utils::escapeShellArg(jsonPath.string()) << " "
            << Utils::escapeShellArg(backupDir_ + "/Backups/" + backupName + "/");

        Utils::executeCommand(cmd.str());
        logger.info("JSON manifest synced to backup directory");
    } else {
        logger.error("Failed to create JSON manifest");
    }
}
