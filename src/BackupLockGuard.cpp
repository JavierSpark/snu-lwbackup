#include "BackupLockGuard.h"
#include <stdexcept>
#include <chrono>

BackupLockGuard::BackupLockGuard(MYSQL* conn, Logger& logger)
    : conn_(conn), logger_(logger), locked_(false) {

    if (!conn_) {
        throw std::runtime_error("BackupLockGuard: Invalid MySQL connection");
    }
}

BackupLockGuard::~BackupLockGuard() {
    unlock();
}

bool BackupLockGuard::lock() {
    if (locked_) {
        logger_.warning("LOCK INSTANCE FOR BACKUP already held");
        return true;
    }

    logger_.info("Acquiring LOCK INSTANCE FOR BACKUP");

    if (mysql_query(conn_, "LOCK INSTANCE FOR BACKUP") != 0) {
        logger_.error("Failed to acquire LOCK INSTANCE FOR BACKUP: " +
                     std::string(mysql_error(conn_)));
        return false;
    }

    locked_ = true;
    lockAcquireTimePoint_ = std::chrono::steady_clock::now();
    logger_.info("LOCK INSTANCE FOR BACKUP acquired");
    return true;
}

void BackupLockGuard::unlock() {
    if (!locked_) {
        return;  // Already unlocked
    }

    logger_.info("Releasing LOCK INSTANCE FOR BACKUP");

    if (mysql_query(conn_, "UNLOCK INSTANCE") != 0) {
        logger_.error("Failed to release LOCK INSTANCE: " +
                     std::string(mysql_error(conn_)));
        // Don't throw in destructor, just log
    } else {
        lockReleaseTimePoint_ = std::chrono::steady_clock::now();
        double duration = getCriticalSectionDurationMs();
        logger_.info("LOCK INSTANCE FOR BACKUP released (held for " + std::to_string(duration) + " ms)");
    }

    locked_ = false;
}

bool BackupLockGuard::isLocked() const {
    return locked_;
}

double BackupLockGuard::getCriticalSectionDurationMs() const {
    if (lockAcquireTimePoint_.time_since_epoch().count() == 0) {
        return 0.0;
    }

    // release time if available, otherwise current time (lock still held)
    auto endPoint = (lockReleaseTimePoint_.time_since_epoch().count() == 0)
                    ? std::chrono::steady_clock::now()
                    : lockReleaseTimePoint_;

    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
        endPoint - lockAcquireTimePoint_
    );

    return static_cast<double>(duration.count());
}

BinlogExpirationGuard::BinlogExpirationGuard(MYSQL* conn, Logger& logger)
    : conn_(conn), logger_(logger), originalValue_(0), disabled_(false) {

    if (!conn_) {
        throw std::runtime_error("BinlogExpirationGuard: Invalid MySQL connection");
    }
}

BinlogExpirationGuard::~BinlogExpirationGuard() {
    restore();
}

bool BinlogExpirationGuard::disable() {
    if (disabled_) {
        logger_.warning("Binlog expiration already disabled");
        return true;
    }

    // 1. Save current value
    if (mysql_query(conn_, "SELECT @@GLOBAL.binlog_expire_logs_seconds") != 0) {
        logger_.error("Failed to query binlog_expire_logs_seconds: " +
                     std::string(mysql_error(conn_)));
        return false;
    }

    MYSQL_RES* result = mysql_store_result(conn_);
    if (!result) {
        logger_.error("Failed to get binlog_expire_logs_seconds result");
        return false;
    }

    MYSQL_ROW row = mysql_fetch_row(result);
    if (row && row[0]) {
        originalValue_ = std::stoull(row[0]);
    }
    mysql_free_result(result);

    logger_.info("Current binlog_expire_logs_seconds: " + std::to_string(originalValue_));

    // 2. Disable expiration (set to 0 = never expire)
    if (mysql_query(conn_, "SET GLOBAL binlog_expire_logs_seconds = 0") != 0) {
        logger_.error("Failed to disable binlog expiration: " +
                     std::string(mysql_error(conn_)));
        return false;
    }

    disabled_ = true;
    logger_.info("Binlog auto-purge disabled");

    return true;
}

void BinlogExpirationGuard::restore() {
    if (!disabled_) {
        return;  // Nothing to restore
    }

    logger_.info("Restoring binlog_expire_logs_seconds to " +
                std::to_string(originalValue_));

    std::string sql = "SET GLOBAL binlog_expire_logs_seconds = " +
                     std::to_string(originalValue_);

    if (mysql_query(conn_, sql.c_str()) != 0) {
        logger_.error("Failed to restore binlog_expire_logs_seconds: " +
                     std::string(mysql_error(conn_)));
        // Don't throw in destructor, just log
    } else {
        logger_.info("Binlog auto-purge restored");
    }

    disabled_ = false;
}

bool BinlogExpirationGuard::isDisabled() const {
    return disabled_;
}

uint64_t BinlogExpirationGuard::getOriginalValue() const {
    return originalValue_;
}
