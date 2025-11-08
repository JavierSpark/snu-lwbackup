#!/bin/bash
#
# Uninstallation script for LWBackup Systemd Service
#

set -e

echo "LWBackup Systemd Service Uninstaller"
echo ""

# Check if running as root
if [ "$EUID" -ne 0 ]; then
    echo "Error: This script must be run as root"
    echo "Please run: sudo $0"
    exit 1
fi

echo "Uninstalling LWBackup Systemd Service"
echo ""

# Step 1: Stop any running restore services
echo "[1/5] Stopping any running restore services"
systemctl stop 'lwbackup-restore@*' 2>/dev/null || true
echo "Services stopped"
echo ""

# Step 2: Remove systemd service file
echo "[2/5] Removing systemd service file"
if [ -f "/etc/systemd/system/lwbackup-restore@.service" ]; then
    rm -v "/etc/systemd/system/lwbackup-restore@.service"
    echo "Service file removed"
else
    echo "Service file not found"
fi
echo ""

# Step 3: Remove wrapper script
echo "[3/5] Removing wrapper script"
if [ -f "/usr/local/bin/lwbackup-restore-wrapper" ]; then
    rm -v "/usr/local/bin/lwbackup-restore-wrapper"
    echo "Wrapper script removed"
else
    echo "Wrapper script not found"
fi
echo ""

# Step 4: Remove binary
echo "[4/5] Removing lwbackup binary"
read -p "Do you want to remove /usr/local/bin/lwbackup? [y/N] " -n 1 -r
echo
if [[ $REPLY =~ ^[Yy]$ ]]; then
    if [ -f "/usr/local/bin/lwbackup" ]; then
        rm -v "/usr/local/bin/lwbackup"
        echo "Binary removed"
    fi
else
    echo "Binary kept"
fi
echo ""

# Step 5: Reload systemd
echo "[5/5] Reloading systemd daemon"
systemctl daemon-reload
systemctl reset-failed 2>/dev/null || true
echo "Systemd daemon reloaded"
echo ""

echo "Uninstallation completed!"
echo ""
echo "Note: Configuration files in /etc/lwbackup were preserved."
echo "      Remove them manually if needed: sudo rm -rf /etc/lwbackup"
echo ""
