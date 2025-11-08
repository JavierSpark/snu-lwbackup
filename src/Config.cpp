#include "Config.h"

Config::Config() {}

Config::Config(const std::string& configPath) {
    load(configPath);
}

void Config::load(const std::string& configPath) {
    std::ifstream file(configPath);
    if (!file.is_open()) {
        throw std::runtime_error("Failed to open config file: " + configPath);
    }

    std::string line;
    while (std::getline(file, line)) {
        parseLine(line);
    }
    file.close();
}

void Config::parseLine(const std::string& line) {
    // Skip empty lines and comments
    std::string trimmedLine = trim(line);
    if (trimmedLine.empty() || trimmedLine[0] == '#') {
        return;
    }

    // Find the '=' separator
    size_t equalPos = trimmedLine.find('=');
    if (equalPos == std::string::npos) {
        return;
    }

    // Extract key and value
    std::string key = trim(trimmedLine.substr(0, equalPos));
    std::string value = trim(trimmedLine.substr(equalPos + 1));

    // Remove quotes from value
    value = removeQuotes(value);

    configData[key] = value;
}

std::string Config::trim(const std::string& str) const {
    size_t first = str.find_first_not_of(" \t\n\r");
    if (first == std::string::npos) {
        return "";
    }
    size_t last = str.find_last_not_of(" \t\n\r");
    return str.substr(first, last - first + 1);
}

std::string Config::removeQuotes(const std::string& str) const {
    if (str.length() >= 2) {
        if ((str.front() == '"' && str.back() == '"') ||
            (str.front() == '\'' && str.back() == '\'')) {
            return str.substr(1, str.length() - 2);
        }
    }
    return str;
}

std::string Config::get(const std::string& key) const {
    auto it = configData.find(key);
    if (it != configData.end()) {
        return it->second;
    }
    throw std::runtime_error("Config key not found: " + key);
}

std::string Config::get(const std::string& key, const std::string& defaultValue) const {
    auto it = configData.find(key);
    if (it != configData.end()) {
        return it->second;
    }
    return defaultValue;
}

int Config::getInt(const std::string& key, int defaultValue) const {
    try {
        std::string value = get(key, "");
        if (value.empty()) {
            return defaultValue;
        }
        return std::stoi(value);
    } catch (...) {
        return defaultValue;
    }
}

bool Config::exists(const std::string& key) const {
    return configData.find(key) != configData.end();
}
