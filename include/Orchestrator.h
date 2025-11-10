#ifndef ORCHESTRATOR_H
#define ORCHESTRATOR_H

#include <string>
#include <thread>
#include "Config.h"
#include "Logger.h"
#include "IncrementalBackup.h"

class Orchestrator {
public:
    Orchestrator(const Config& config, Logger& logger);

    void run();

private:
    const Config& config;
    Logger& logger;

    // Config values
    const std::string backupDir_;
    const std::string workDir_;
    const int defaultBackupTime_;

    bool isBackupNeeded();
    void performBackup();
    void postProcessBackup(const BackupResult& result);

    // Asynchronous post-processing tasks
    void createMetadataFile(const std::string& backupName);
    void backupSSTFilesDelta(const std::string& backupName);
    void generateAndSyncJSON(const std::string& backupName,
                             const std::string& startTime,
                             const std::string& completionTime);
};

#endif // ORCHESTRATOR_H
