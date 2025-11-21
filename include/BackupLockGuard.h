#ifndef BACKUP_LOCK_GUARD_H
#define BACKUP_LOCK_GUARD_H

#include <mysql/mysql.h>
#include <string>
#include "Logger.h"

// RAII guard for LOCK INSTANCE FOR BACKUP
class BackupLockGuard {
public:
    explicit BackupLockGuard(MYSQL* conn, Logger& logger);
    ~BackupLockGuard();

    BackupLockGuard(const BackupLockGuard&) = delete;
    BackupLockGuard& operator=(const BackupLockGuard&) = delete;
    BackupLockGuard(BackupLockGuard&&) = delete;
    BackupLockGuard& operator=(BackupLockGuard&&) = delete;

    bool lock();

    void unlock();

    bool isLocked() const;

    // Get critical section duration, milliseconds
    double getCriticalSectionDurationMs() const;

private:
    MYSQL* conn_;
    Logger& logger_;
    bool locked_;
    std::chrono::steady_clock::time_point lockAcquireTimePoint_;
    std::chrono::steady_clock::time_point lockReleaseTimePoint_;
};


// RAII guard for disabling binlog expiration
class BinlogExpirationGuard {
public:
    explicit BinlogExpirationGuard(MYSQL* conn, Logger& logger);
    ~BinlogExpirationGuard();

    // Delete copy/move
    BinlogExpirationGuard(const BinlogExpirationGuard&) = delete;
    BinlogExpirationGuard& operator=(const BinlogExpirationGuard&) = delete;
    BinlogExpirationGuard(BinlogExpirationGuard&&) = delete;
    BinlogExpirationGuard& operator=(BinlogExpirationGuard&&) = delete;

    bool disable();

    void restore();

    bool isDisabled() const;

    // Original binlog_expire_logs_seconds value
    uint64_t getOriginalValue() const;

private:
    MYSQL* conn_;
    Logger& logger_;
    uint64_t originalValue_;
    bool disabled_;
};

#endif // BACKUP_LOCK_GUARD_H
