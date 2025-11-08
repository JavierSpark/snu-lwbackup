#ifndef LOGGER_H
#define LOGGER_H

#include <string>
#include <fstream>
#include <iostream>
#include <mutex>
#include <ctime>
#include <iomanip>
#include <sstream>

class Logger {
public:
    enum class Level {
        INFO,
        WARNING,
        ERROR,
        DEBUG
    };

    Logger();
    explicit Logger(const std::string& logFilePath);
    ~Logger();

    void setLogFile(const std::string& logFilePath);
    void log(const std::string& message, Level level = Level::INFO);
    void info(const std::string& message);
    void warning(const std::string& message);
    void error(const std::string& message);
    void debug(const std::string& message);

    static std::string getCurrentTimestamp();

private:
    std::string logFilePath;
    std::ofstream logFile;
    std::mutex logMutex;
    bool fileEnabled;

    void writeToFile(const std::string& message);
    void writeToConsole(const std::string& message, Level level);
    std::string levelToString(Level level) const;
    void ensureLogDirectory();
};

#endif // LOGGER_H
