#include "Utils.h"
#include <array>
#include <stdexcept>
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <cstdio>
#include <regex>
#include <chrono>
#include <thread>
#include <sys/wait.h>
#include <mysql/mysql.h>

std::string Utils::executeCommand(const std::string& command) {
    std::string output;
    executeCommandWithStatus(command, output);
    return output;
}

int Utils::executeCommandWithStatus(const std::string& command, std::string& output) {
    std::array<char, 128> buffer;
    output.clear();

    FILE* pipe = popen(command.c_str(), "r");
    if (!pipe) {
        throw std::runtime_error("popen() failed!");
    }

    while (fgets(buffer.data(), buffer.size(), pipe) != nullptr) {
        output += buffer.data();
    }

    int status = pclose(pipe);
    return WEXITSTATUS(status);
}

fs::path Utils::findLatestDirectory(const fs::path& basePath, const std::string& pattern) {
    std::vector<fs::path> results;

    if (!fs::exists(basePath) || !fs::is_directory(basePath)) {
        return fs::path();
    }

    std::regex regexPattern(pattern);

    try {
        for (const auto& entry : fs::directory_iterator(basePath)) {
            if (entry.is_directory()) {
                std::string dirName = entry.path().filename().string();
                if (std::regex_match(dirName, regexPattern) ||
                    dirName.find(pattern) != std::string::npos) {
                    results.push_back(entry.path());
                }
            }
        }
    } catch (const std::exception& e) {
        return fs::path();
    }

    // Sort in reverse order (latest first)
    std::sort(results.begin(), results.end(), std::greater<fs::path>());

    if (!results.empty()) {
        return results[0];
    }
    return fs::path();
}

time_t Utils::getLatestFileTimestamp(const fs::path& directory) {
    time_t latestTime = 0;

    try {
        if (fs::exists(directory) && fs::is_directory(directory)) {
            for (const auto& entry : fs::recursive_directory_iterator(directory)) {
                if (entry.is_regular_file()) {
                    auto ftime = fs::last_write_time(entry.path());
                    auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                        ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now()
                    );
                    time_t cftime = std::chrono::system_clock::to_time_t(sctp);

                    if (cftime > latestTime) {
                        latestTime = cftime;
                    }
                }
            }
        }
    } catch (const std::exception& e) {
        return 0;
    }

    return latestTime;
}

time_t Utils::getCurrentTimestamp() {
    return std::time(nullptr);
}

std::string Utils::formatTimestamp(const std::string& format) {
    auto now = std::time(nullptr);
    struct tm tm_buf;
    struct tm* tm_ptr = localtime_r(&now, &tm_buf);
    if (!tm_ptr) {
        return "INVALID_TIME";
    }
    std::ostringstream oss;
    oss << std::put_time(tm_ptr, format.c_str());
    return oss.str();
}

bool Utils::createDirectories(const fs::path& path) {
    try {
        return fs::create_directories(path);
    } catch (const std::exception& e) {
        return false;
    }
}

bool Utils::directoryExists(const fs::path& path) {
    return fs::exists(path) && fs::is_directory(path);
}

size_t Utils::getDirectorySize(const fs::path& path) {
    size_t size = 0;
    try {
        for (const auto& entry : fs::recursive_directory_iterator(path)) {
            if (entry.is_regular_file()) {
                size += fs::file_size(entry.path());
            }
        }
    } catch (const std::exception& e) {
        return 0;
    }
    return size;
}

std::string Utils::trim(const std::string& str) {
    size_t first = str.find_first_not_of(" \t\n\r");
    if (first == std::string::npos) {
        return "";
    }
    size_t last = str.find_last_not_of(" \t\n\r");
    return str.substr(first, last - first + 1);
}

bool Utils::startsWith(const std::string& str, const std::string& prefix) {
    return str.size() >= prefix.size() &&
           str.compare(0, prefix.size(), prefix) == 0;
}

std::string Utils::escapeShellArg(const std::string& arg) {
    std::string escaped;
    escaped.reserve(arg.size() + 2);
    escaped += "'";

    for (char c : arg) {
        if (c == '\'') {
            // Handle single quote: end quote, escaped quote, start quote
            escaped += "'\\''";
        } else {
            escaped += c;
        }
    }

    escaped += "'";
    return escaped;
}

std::string Utils::calculateChecksum(const fs::path& filePath) {
    // Use sha256sum command for simplicity
    std::string command = "sha256sum " + escapeShellArg(filePath.string()) + " 2>/dev/null | awk '{print $1}'";
    std::string checksum = executeCommand(command);
    return trim(checksum);
}

bool Utils::copyFile(const fs::path& source, const fs::path& destination) {
    try {
        fs::copy_file(source, destination, fs::copy_options::overwrite_existing);
        return true;
    } catch (const std::exception& e) {
        return false;
    }
}

size_t Utils::getFileSize(const fs::path& filePath) {
    try {
        return fs::file_size(filePath);
    } catch (const std::exception& e) {
        return 0;
    }
}

std::string Utils::generateBackupName(const std::string& type) {
    return type + "_" + formatTimestamp();
}

// MySQL Service Management

bool Utils::stopMySQLService(const std::string& serviceName) {
    std::string cmd = "systemctl stop " + serviceName;
    std::string output;
    int exitCode = executeCommandWithStatus(cmd, output);
    return exitCode == 0;
}

bool Utils::startMySQLService(const std::string& serviceName) {
    std::string cmd = "systemctl start " + serviceName;
    std::string output;
    int exitCode = executeCommandWithStatus(cmd, output);
    return exitCode == 0;
}

bool Utils::verifyMySQLStopped(const std::string& serviceName, int maxWaitSeconds) {
    for (int i = 0; i < maxWaitSeconds; ++i) {
        std::string cmd = "systemctl is-active " + serviceName;
        std::string output;
        int exitCode = executeCommandWithStatus(cmd, output);

        // is-active returns 0 if service is active, non-zero if not
        if (exitCode != 0) {
            return true;  // Service is stopped
        }

        // Wait 1 second before checking again
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return false;  // Timeout - service still running
}

bool Utils::waitForMySQL(const std::string& host, int port, const std::string& user, const std::string& password, int maxWaitSeconds) {
    for (int i = 0; i < maxWaitSeconds; ++i) {
        // Try to connect to MySQL using native MySQL C API
        MYSQL* conn = mysql_init(nullptr);
        if (!conn) {
            // Wait and retry
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }

        // Attempt connection
        if (mysql_real_connect(conn, host.c_str(), user.c_str(), password.c_str(),
                              nullptr, port, nullptr, 0)) {
            // Successfully connected, MySQL ready
            mysql_close(conn);
            return true;
        }

        // Connection failed
        mysql_close(conn);

        // Wait 1 second before trying again
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return false;  // Timeout - MySQL not responding
}

// Restore Helper Methods

bool Utils::checkDiskSpace(const fs::path& path, size_t requiredBytes) {
    try {
        fs::space_info space = fs::space(path);
        return space.available >= requiredBytes;
    } catch (const fs::filesystem_error& e) {
        return false;
    }
}

bool Utils::setMySQLOwnership(const fs::path& path, bool recursive) {
    std::string cmd;
    if (recursive) {
        cmd = "chown -R mysql:mysql " + escapeShellArg(path.string());
    } else {
        cmd = "chown mysql:mysql " + escapeShellArg(path.string());
    }

    std::string output;
    int exitCode = executeCommandWithStatus(cmd, output);
    return exitCode == 0;
}

bool Utils::moveDirectory(const fs::path& source, const fs::path& destination) {
    try {
        // Use rename for instant move (only works if on same filesystem)
        fs::rename(source, destination);
        return true;
    } catch (const fs::filesystem_error& e) {
        // If rename fails (different filesystems), fall back to copy + remove
        try {
            fs::copy(source, destination, fs::copy_options::recursive);
            fs::remove_all(source);
            return true;
        } catch (const fs::filesystem_error& e2) {
            return false;
        }
    }
}
