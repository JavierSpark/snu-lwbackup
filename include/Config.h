#ifndef CONFIG_H
#define CONFIG_H

#include <string>
#include <map>
#include <fstream>
#include <sstream>
#include <stdexcept>

class Config {
public:
    Config();
    explicit Config(const std::string& configPath);

    void load(const std::string& configPath);
    std::string get(const std::string& key) const;
    std::string get(const std::string& key, const std::string& defaultValue) const;
    int getInt(const std::string& key, int defaultValue = 0) const;
    bool exists(const std::string& key) const;

    // Convenience accessors for known config values
    std::string getBackupDir() const { return get("BACKUP_DIR"); }
    std::string getWorkDir() const { return get("WORK_DIR"); }
    std::string getDevDir() const { return get("DEV_DIR"); }
    std::string getLogFile() const { return get("LOG_FILE"); }
    std::string getDatabaseUser() const { return get("DATABASE_USER"); }
    std::string getDatabasePassword() const { return get("DATABASE_PASSWORD"); }
    std::string getDatabaseHost() const { return get("DATABASE_HOST", "localhost"); }
    int getDatabasePort() const { return getInt("DATABASE_PORT", 3306); }
    int getDefaultBackupTime() const { return getInt("DEFAULT_BACKUP_TIME"); }
    int getBackupThreads() const { return getInt("BACKUP_THREADS", 8); }

    // Restore configuration accessors
    std::string getMySQLDataDir() const { return get("MYSQL_DATA_DIR", "/var/lib/mysql"); }
    std::string getRocksDBDataDir() const { return get("ROCKSDB_DATA_DIR", "/var/lib/mysql/.rocksdb"); }
    int getRestoreThreads() const { return getInt("RESTORE_THREADS", 8); }
    bool getCreateSafetyBackup() const {
        std::string value = get("CREATE_SAFETY_BACKUP", "true");
        return value == "true" || value == "1" || value == "yes";
    }
    std::string getSafetyBackupDir() const { return get("SAFETY_BACKUP_DIR", "/var/lib"); }

private:
    std::map<std::string, std::string> configData;
    void parseLine(const std::string& line);
    std::string trim(const std::string& str) const;
    std::string removeQuotes(const std::string& str) const;
};

#endif // CONFIG_H
