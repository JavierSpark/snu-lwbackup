#include "BackupManifest.h"
#include "Utils.h"
#include <fstream>
#include <sstream>
#include <iostream>
#include <regex>

bool BackupManifest::writeToFile(const fs::path& jsonPath) const {
    std::ofstream file(jsonPath);
    if (!file.is_open()) {
        return false;
    }

    // Build SSTables JSON array
    std::ostringstream sstablesJson;
    sstablesJson << "[\n";
    for (size_t i = 0; i < sstables.size(); ++i) {
        const auto& sst = sstables[i];
        sstablesJson << "    {\n"
                     << "      \"name\": \"" << sst.name << "\",\n"
                     << "      \"fileSize\": " << sst.fileSize << ",\n"
                     << "      \"path\": \"" << sst.path << "\",\n"
                     << "      \"checksum\": \"" << sst.checksum << "\"\n"
                     << "    }";
        if (i < sstables.size() - 1) {
            sstablesJson << ",";
        }
        sstablesJson << "\n";
    }
    sstablesJson << "  ]";

    // Write JSON structure
    file << "{\n"
         << "  \"name\": \"" << name << "\",\n"
         << "  \"type\": \"" << type << "\",\n"
         << "  \"status\": \"" << status << "\",\n"
         << "  \"SSTables\": " << sstablesJson.str() << ",\n"
         << "  \"backupDirSize\": " << backupDirSize << ",\n"
         << "  \"SSTDeltaSize\": " << SSTDeltaSize << ",\n"
         << "  \"criticalSectionDurationMs\": " << criticalSectionDurationMs << ",\n"
         << "  \"startDate\": \"" << startDate << "\",\n"
         << "  \"completionDate\": \"" << completionDate << "\",\n"
         << "  \"backupMetadataPath\": \"" << backupMetadataPath << "\",\n"
         << "  \"MySQLVersion\": \"" << mysqlVersion << "\",\n"
         << "  \"consistencyData\": {\n"
         << "    \"rocksdbSequence\": " << rocksdbSequence << ",\n"
         << "    \"innodbCheckpointLSN\": " << innodbCheckpointLSN << ",\n"
         << "    \"binlogFile\": \"" << binlogFile << "\",\n"
         << "    \"binlogPosition\": " << binlogPosition << "\n"
         << "  }\n"
         << "}\n";

    file.close();
    return true;
}

BackupManifest BackupManifest::readFromFile(const fs::path& jsonPath) {
    BackupManifest manifest;

    std::ifstream file(jsonPath);
    if (!file.is_open()) {
        throw std::runtime_error("Failed to open JSON file: " + jsonPath.string());
    }

    std::string line;
    std::ostringstream content;
    while (std::getline(file, line)) {
        content << line << "\n";
    }
    file.close();

    std::string jsonContent = content.str();

    // Simple JSON parsing (not robust, but works for our specific format)
    std::regex nameRegex("\"name\":\\s*\"([^\"]+)\"");
    std::regex typeRegex("\"type\":\\s*\"([^\"]+)\"");
    std::regex metadataPathRegex("\"backupMetadataPath\":\\s*\"([^\"]+)\"");
    std::regex mysqlVersionRegex("\"MySQLVersion\":\\s*\"([^\"]+)\"");
    std::regex backupDirSizeRegex("\"backupDirSize\":\\s*(\\d+)");
    std::regex SSTDeltaSizeRegex("\"SSTDeltaSize\":\\s*(\\d+)");
    std::regex criticalSectionDurationRegex("\"criticalSectionDurationMs\":\\s*([\\d\\.]+)");
    std::regex startDateRegex("\"startDate\":\\s*\"([^\"]+)\"");
    std::regex completionDateRegex("\"completionDate\":\\s*\"([^\"]+)\"");

    // Consistency data fields
    std::regex rocksdbSeqRegex("\"rocksdbSequence\":\\s*(\\d+)");
    std::regex innodbLSNRegex("\"innodbCheckpointLSN\":\\s*(\\d+)");
    std::regex binlogFileRegex("\"binlogFile\":\\s*\"([^\"]+)\"");
    std::regex binlogPosRegex("\"binlogPosition\":\\s*(\\d+)");

    std::smatch match;

    if (std::regex_search(jsonContent, match, nameRegex)) {
        manifest.name = match[1];
    }
    if (std::regex_search(jsonContent, match, typeRegex)) {
        manifest.type = match[1];
    }
    if (std::regex_search(jsonContent, match, metadataPathRegex)) {
        manifest.backupMetadataPath = match[1];
    }
    if (std::regex_search(jsonContent, match, mysqlVersionRegex)) {
        manifest.mysqlVersion = match[1];
    }
    if (std::regex_search(jsonContent, match, backupDirSizeRegex)) {
        manifest.backupDirSize = std::stoull(match[1]);
    }
    if (std::regex_search(jsonContent, match, SSTDeltaSizeRegex)) {
        manifest.SSTDeltaSize = std::stoull(match[1]);
    }
    if (std::regex_search(jsonContent, match, criticalSectionDurationRegex)) {
        manifest.criticalSectionDurationMs = std::stod(match[1]);
    }
    if (std::regex_search(jsonContent, match, startDateRegex)) {
        manifest.startDate = match[1];
    }
    if (std::regex_search(jsonContent, match, completionDateRegex)) {
        manifest.completionDate = match[1];
    }

    // Parse consistency data fields
    if (std::regex_search(jsonContent, match, rocksdbSeqRegex)) {
        manifest.rocksdbSequence = std::stoull(match[1]);
    }
    if (std::regex_search(jsonContent, match, innodbLSNRegex)) {
        manifest.innodbCheckpointLSN = std::stoull(match[1]);
    }
    if (std::regex_search(jsonContent, match, binlogFileRegex)) {
        manifest.binlogFile = match[1];
    }
    if (std::regex_search(jsonContent, match, binlogPosRegex)) {
        manifest.binlogPosition = std::stoull(match[1]);
    }

    // Parse SST files only (metadata files are in the tar)
    std::regex sstRegex("\"name\":\\s*\"([^\"]+\\.sst)\"[^}]*\"fileSize\":\\s*(\\d+)[^}]*\"path\":\\s*\"([^\"]+)\"[^}]*\"checksum\":\\s*\"([^\"]+)\"");

    auto sstBegin = std::sregex_iterator(jsonContent.begin(), jsonContent.end(), sstRegex);
    auto sstEnd = std::sregex_iterator();

    for (std::sregex_iterator i = sstBegin; i != sstEnd; ++i) {
        std::smatch m = *i;
        SSTFile sst;
        sst.name = m[1];
        sst.fileSize = std::stoull(m[2]);
        sst.path = m[3];
        sst.checksum = m[4];
        manifest.sstables.push_back(sst);
    }

    manifest.status = "success";

    return manifest;
}

BackupManifest BackupManifest::generateFromBackup(
    const std::string& backupName,
    const std::string& type,
    const std::string& startDate,
    const std::string& completionDate,
    const fs::path& workDir,
    const fs::path& backupDir,
    size_t SSTDeltaSize,
    double criticalSectionDurationMs
) {
    BackupManifest manifest;

    manifest.name = backupName;
    manifest.type = type;
    manifest.status = "success";
    manifest.startDate = startDate;
    manifest.completionDate = completionDate;

    fs::path backupPath = workDir / backupName;
    manifest.backupMetadataPath = backupPath.string() + "/";

    // Extract MySQL version
    manifest.mysqlVersion = extractMySQLVersion(backupPath);

    // Calculate backup directory size
    fs::path tarPath = workDir / (backupName + ".tar.gz");
    manifest.backupDirSize = 0;
    if (fs::exists(tarPath)) {
        manifest.backupDirSize = Utils::getFileSize(tarPath);
    }

    // Store SST delta size and critical section duration
    manifest.SSTDeltaSize = SSTDeltaSize;
    manifest.criticalSectionDurationMs = criticalSectionDurationMs;

    // Collect SST files
    fs::path rocksdbPath = backupPath / ".rocksdb";
    fs::path sstFilesDir = backupDir / "SSTFiles";

    if (fs::exists(rocksdbPath) && fs::is_directory(rocksdbPath)) {
        manifest.sstables = collectSSTFiles(rocksdbPath, sstFilesDir);
    }

    // Read consistency data from file
    fs::path consistencyPointPath = backupPath / ".consistency_data";
    if (fs::exists(consistencyPointPath)) {
        std::ifstream consistencyPointFile(consistencyPointPath);
        if (consistencyPointFile.is_open()) {
            std::string line;
            std::ostringstream content;
            while (std::getline(consistencyPointFile, line)) {
                content << line << "\n";
            }
            consistencyPointFile.close();

            std::string pointContent = content.str();

            // Parse consistency fields using regex
            std::regex rocksdbSeqRegex("\"rocksdbSequence\":\\s*(\\d+)");
            std::regex innodbLSNRegex("\"innodbCheckpointLSN\":\\s*(\\d+)");
            std::regex binlogFileRegex("\"binlogFile\":\\s*\"([^\"]+)\"");
            std::regex binlogPosRegex("\"binlogPosition\":\\s*(\\d+)");

            std::smatch match;

            if (std::regex_search(pointContent, match, rocksdbSeqRegex)) {
                manifest.rocksdbSequence = std::stoull(match[1]);
            }
            if (std::regex_search(pointContent, match, innodbLSNRegex)) {
                manifest.innodbCheckpointLSN = std::stoull(match[1]);
            }
            if (std::regex_search(pointContent, match, binlogFileRegex)) {
                manifest.binlogFile = match[1];
            }
            if (std::regex_search(pointContent, match, binlogPosRegex)) {
                manifest.binlogPosition = std::stoull(match[1]);
            }
        }
    }

    return manifest;
}

std::string BackupManifest::extractMySQLVersion(const fs::path& backupPath) {
    // First try to get version from consistency data file (most reliable)
    fs::path consistencyFile = backupPath / ".consistency_data";
    if (fs::exists(consistencyFile)) {
        std::ifstream file(consistencyFile);
        if (file.is_open()) {
            std::string line;
            std::regex versionRegex("\"mysqlVersion\":\\s*\"([^\"]+)\"");
            while (std::getline(file, line)) {
                std::smatch match;
                if (std::regex_search(line, match, versionRegex)) {
                    return match[1];
                }
            }
        }
    }

    // Fallback: try mysql_system.sql
    fs::path infoFile = backupPath / "mysql_system.sql";
    if (fs::exists(infoFile)) {
        std::ifstream file(infoFile);
        if (file.is_open()) {
            std::string line;
            std::regex versionRegex("Server version\\s+([\\d\\.\\-]+)");
            while (std::getline(file, line)) {
                std::smatch match;
                if (std::regex_search(line, match, versionRegex)) {
                    return match[1];
                }
            }
        }
    }

    return "unknown";
}

std::vector<SSTFile> BackupManifest::collectSSTFiles(const fs::path& rocksdbPath,
                                                       const fs::path& sstFilesDir) {
    std::vector<SSTFile> sstFiles;

    try {
        for (const auto& entry : fs::directory_iterator(rocksdbPath)) {
            // Only collect .sst files for the manifest (metadata files go in the tar)
            if (entry.is_regular_file() && entry.path().extension() == ".sst") {
                SSTFile sst;
                sst.name = entry.path().filename().string();
                sst.fileSize = Utils::getFileSize(entry.path());
                sst.checksum = Utils::calculateChecksum(entry.path());
                sst.path = (sstFilesDir / sst.name).string();

                sstFiles.push_back(sst);
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "Error collecting SST files: " << e.what() << std::endl;
    }

    return sstFiles;
}
