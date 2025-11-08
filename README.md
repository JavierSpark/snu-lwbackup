# LWBackup C++ - Lightweight rapid backups

## Building

### Requirements

- CMake 3.14 or higher
- C++17 compatible compiler (GCC 7+, Clang 5+)

### Build Instructions

```bash
mkdir -p build
cd build
cmake ..
make
```

## Installation (Optional)

```bash
cd build
sudo make install
```

## Cron Setup

Add to crontab for automated backups:

```bash
crontab -e
```

Add this line (runs every 12 hours):
```cron
0 */12 * * * /usr/local/bin/lwbackup orchestrator >> /var/log/lwbackup.log 2>&1
```

Or from build directory

## Configuration

Edit `config/app.conf` to set folder and backup parameters:

## Usage

### Run Backup Orchestrator

Automatically determines if a backup is needed based on `DEFAULT_BACKUP_TIME`:

```bash
./lwbackup orchestrator
```

### Create Full Backup

```bash
./lwbackup full-backup
```

### Create Incremental Backup

```bash
./lwbackup incremental-backup
```

### Restore from Backup File

```bash
./lwbackup restore-file /path/to/backup.json
```

## Architecture

### Core Components

1. **Config**: Parses and manages configuration from app.conf
2. **Logger**: Thread-safe logging to file and console
3. **Utils**: File system operations, command execution, and utilities
4. **BackupManifest**: JSON manifest parser and generator

### Backup Modules

1. **CompleteBackup**: Creates full MySQL backups
2. **IncrementalBackup**: Creates incremental backups
3. **Orchestrator**: Main orchestration logic

### Restore Modules

1. **RestoreFromFile**: Restores from JSON manifest

