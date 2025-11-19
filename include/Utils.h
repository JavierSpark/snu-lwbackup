#ifndef UTILS_H
#define UTILS_H

#include <string>
#include <vector>
#include <filesystem>
#include <ctime>

namespace fs = std::filesystem;

class Utils {
public:
    // Execute shell command and return output
    static std::string executeCommand(const std::string& command);
    static int executeCommandWithStatus(const std::string& command, std::string& output);

    // File system operations
    static fs::path findLatestDirectory(const fs::path& basePath,
                                        const std::string& pattern);

    static time_t getLatestFileTimestamp(const fs::path& directory);
    static time_t getCurrentTimestamp();
    static std::string formatTimestamp(const std::string& format = "%Y-%m-%d_%H-%M-%S");

    // Directory operations
    static bool createDirectories(const fs::path& path);
    static bool directoryExists(const fs::path& path);
    static size_t getDirectorySize(const fs::path& path);

    // String operations
    static std::string trim(const std::string& str);
    static bool startsWith(const std::string& str, const std::string& prefix);
    static std::string escapeShellArg(const std::string& arg);

    // File operations
    static std::string calculateChecksum(const fs::path& filePath);
    static bool copyFile(const fs::path& source, const fs::path& destination);
    static size_t getFileSize(const fs::path& filePath);

    // Backup name generation
    static std::string generateBackupName(const std::string& type);

    // MySQL service management
    static bool stopMySQLService(const std::string& serviceName = "mysql");
    static bool startMySQLService(const std::string& serviceName = "mysql");
    static bool verifyMySQLStopped(const std::string& serviceName = "mysql", int maxWaitSeconds = 30);
    static bool waitForMySQL(const std::string& host, int port, const std::string& user = "", const std::string& password = "", int maxWaitSeconds = 30);

    // Restore helper methods
    static bool checkDiskSpace(const fs::path& path, size_t requiredBytes);
    static bool setMySQLOwnership(const fs::path& path, bool recursive = true);
    static bool moveDirectory(const fs::path& source, const fs::path& destination);
};

#endif // UTILS_H
