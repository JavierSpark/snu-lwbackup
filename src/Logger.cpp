#include "Logger.h"
#include <filesystem>

namespace fs = std::filesystem;

Logger::Logger() : fileEnabled(false) {}

Logger::Logger(const std::string& logFilePath) : logFilePath(logFilePath), fileEnabled(false) {
    setLogFile(logFilePath);
}

Logger::~Logger() {
    if (logFile.is_open()) {
        logFile.close();
    }
}

void Logger::setLogFile(const std::string& logFilePath) {
    std::lock_guard<std::mutex> lock(logMutex);

    this->logFilePath = logFilePath;

    if (logFile.is_open()) {
        logFile.close();
    }

    ensureLogDirectory();

    logFile.open(logFilePath, std::ios::app);
    if (logFile.is_open()) {
        fileEnabled = true;
    } else {
        std::cerr << "Warning: Could not open log file: " << logFilePath << std::endl;
        fileEnabled = false;
    }
}

void Logger::ensureLogDirectory() {
    try {
        fs::path logPath(logFilePath);
        fs::path logDir = logPath.parent_path();
        if (!logDir.empty() && !fs::exists(logDir)) {
            fs::create_directories(logDir);
        }
    } catch (const std::exception& e) {
        std::cerr << "Error creating log directory: " << e.what() << std::endl;
    }
}

void Logger::log(const std::string& message, Level level) {
    std::string timestamp = getCurrentTimestamp();
    std::ostringstream oss;
    oss << "[" << timestamp << "] " << message;

    std::string formattedMessage = oss.str();

    writeToConsole(formattedMessage, level);
    if (fileEnabled) {
        writeToFile(formattedMessage);
    }
}

void Logger::info(const std::string& message) {
    log(message, Level::INFO);
}

void Logger::warning(const std::string& message) {
    log(message, Level::WARNING);
}

void Logger::error(const std::string& message) {
    log(message, Level::ERROR);
}

void Logger::debug(const std::string& message) {
    log(message, Level::DEBUG);
}

void Logger::writeToFile(const std::string& message) {
    std::lock_guard<std::mutex> lock(logMutex);
    if (logFile.is_open()) {
        logFile << message << std::endl;
        logFile.flush();
    }
}

void Logger::writeToConsole(const std::string& message, Level level) {
    if (level == Level::ERROR) {
        std::cerr << message << std::endl;
    } else {
        std::cout << message << std::endl;
    }
}

std::string Logger::levelToString(Level level) const {
    switch (level) {
        case Level::INFO: return "INFO";
        case Level::WARNING: return "WARNING";
        case Level::ERROR: return "ERROR";
        case Level::DEBUG: return "DEBUG";
        default: return "UNKNOWN";
    }
}

std::string Logger::getCurrentTimestamp() {
    auto now = std::time(nullptr);
    struct tm tm_buf;
    struct tm* tm_ptr = localtime_r(&now, &tm_buf);
    if (!tm_ptr) {
        return "INVALID_TIME";
    }
    std::ostringstream oss;
    oss << std::put_time(tm_ptr, "%Y-%m-%d %H:%M:%S");
    return oss.str();
}
