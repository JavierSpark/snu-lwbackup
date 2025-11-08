#include <iostream>
#include <string>
#include <filesystem>
#include "Config.h"
#include "Logger.h"
#include "Orchestrator.h"
#include "IncrementalBackup.h"
#include "CompleteBackup.h"
#include "RestoreFromFile.h"

namespace fs = std::filesystem;

void printUsage(const char* programName) {
    std::cout << "LWBackup - MySQL Backup System\n\n";
    std::cout << "Usage: " << programName << " [command] [options]\n\n";
    std::cout << "Commands:\n";
    std::cout << "  orchestrator          Run the backup orchestrator (checks if backup is needed)\n";
    std::cout << "  full-backup          Create a full backup\n";
    std::cout << "  incremental-backup   Create an incremental backup\n";
    std::cout << "  restore-file <json>  Restore from a backup JSON manifest file\n";
    std::cout << "  help                 Show this help message\n\n";
    std::cout << "Options:\n";
    std::cout << "  -c, --config <path>  Path to configuration file (default: ../config/app.conf)\n\n";
    std::cout << "Examples:\n";
    std::cout << "  " << programName << " orchestrator\n";
    std::cout << "  " << programName << " full-backup\n";
    std::cout << "  " << programName << " restore-file /path/to/backup.json\n";
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 1;
    }

    std::string command = argv[1];

    if (command == "help" || command == "--help" || command == "-h") {
        printUsage(argv[0]);
        return 0;
    }

    // Determine config file path
    std::string configPath = "../config/app.conf";

    // Check for custom config path
    for (int i = 2; i < argc - 1; ++i) {
        std::string arg = argv[i];
        if (arg == "-c" || arg == "--config") {
            configPath = argv[i + 1];
            break;
        }
    }

    // Try to find config relative to executable
    fs::path exePath = fs::canonical("/proc/self/exe");
    fs::path exeDir = exePath.parent_path();
    fs::path configFullPath = exeDir / configPath;

    if (!fs::exists(configFullPath)) {
        // Try other common locations
        configFullPath = fs::current_path() / "config" / "app.conf";
        if (!fs::exists(configFullPath)) {
            configFullPath = "/etc/lwbackup/app.conf";
            if (!fs::exists(configFullPath)) {
                std::cerr << "Error: Config file not found. Tried:\n";
                std::cerr << "  - " << (exeDir / configPath).string() << "\n";
                std::cerr << "  - " << (fs::current_path() / "config" / "app.conf").string() << "\n";
                std::cerr << "  - /etc/lwbackup/app.conf\n";
                return 1;
            }
        }
    }

    try {
        // Load configuration
        Config config(configFullPath.string());

        // Initialize logger
        Logger logger(config.getLogFile());

        // Execute command
        if (command == "orchestrator") {
            Orchestrator orchestrator(config, logger);
            orchestrator.run();

        } else if (command == "full-backup") {
            CompleteBackup backup(config, logger);
            BackupResult result = backup.execute();
            if (!result.success) {
                std::cerr << "Backup failed: " << result.errorMessage << std::endl;
                return 1;
            }

        } else if (command == "incremental-backup") {
            IncrementalBackup backup(config, logger);
            BackupResult result = backup.execute();
            if (!result.success) {
                std::cerr << "Backup failed: " << result.errorMessage << std::endl;
                return 1;
            }

        } else if (command == "restore-file") {
            if (argc < 3) {
                std::cerr << "Error: restore-file requires a JSON file path\n";
                printUsage(argv[0]);
                return 1;
            }

            std::string jsonFile = argv[2];
            RestoreFromFile restore(config, logger);
            if (!restore.execute(jsonFile)) {
                std::cerr << "Restore failed\n";
                return 1;
            }

        } else {
            std::cerr << "Error: Unknown command: " << command << "\n\n";
            printUsage(argv[0]);
            return 1;
        }

    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << std::endl;
        return 1;
    }

    return 0;
}
