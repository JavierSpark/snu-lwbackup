#!/bin/bash
#
# Installation script for LWBackup Systemd Service
#

set -e

echo "LWBackup Systemd Service Installer"
echo ""

# Check if running as root
if [ "$EUID" -ne 0 ]; then
    echo "Error: This script must be run as root"
    echo "Please run: sudo $0"
    exit 1
fi

# Get the directory where this script is located
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(dirname "$SCRIPT_DIR")"
BUILD_DIR="$PROJECT_ROOT/build"

echo "Project root: $PROJECT_ROOT"
echo "Build directory: $BUILD_DIR"
echo ""

# Check if lwbackup binary exists
if [ ! -f "$BUILD_DIR/lwbackup" ]; then
    echo "Error: lwbackup binary not found at: $BUILD_DIR/lwbackup"
    echo "Please build the project first: cd build && make"
    exit 1
fi

# Installation paths
BIN_DIR="/usr/local/bin"
SYSTEMD_DIR="/etc/systemd/system"
CONFIG_DIR="/etc/lwbackup"

echo "Installing LWBackup Systemd Service"
echo ""

# Step 1: Install lwbackup binary
echo "[1/5] Installing lwbackup binary"
cp -v "$BUILD_DIR/lwbackup" "$BIN_DIR/lwbackup"
chmod 755 "$BIN_DIR/lwbackup"
echo "Binary installed to $BIN_DIR/lwbackup"
echo ""

# Step 2: Install wrapper script
echo "[2/5] Installing wrapper script"
cp -v "$SCRIPT_DIR/lwbackup-restore-wrapper" "$BIN_DIR/lwbackup-restore-wrapper"
chmod 755 "$BIN_DIR/lwbackup-restore-wrapper"
echo "Wrapper installed to $BIN_DIR/lwbackup-restore-wrapper"
echo ""

# Step 3: Install systemd service file
echo "[3/5] Installing systemd service file"
cp -v "$SCRIPT_DIR/lwbackup-restore@.service" "$SYSTEMD_DIR/lwbackup-restore@.service"
chmod 644 "$SYSTEMD_DIR/lwbackup-restore@.service"
echo "Service file installed to $SYSTEMD_DIR/lwbackup-restore@.service"
echo ""

# Step 4: Install configuration
echo "[4/5] Installing configuration"
mkdir -p "$CONFIG_DIR"
if [ -f "$PROJECT_ROOT/config/app.conf" ]; then
    cp -v "$PROJECT_ROOT/config/app.conf" "$CONFIG_DIR/app.conf"
    echo "Configuration installed to $CONFIG_DIR/app.conf"
else
    echo "Configuration file not found, skipping"
fi
echo ""

# Step 5: Reload systemd
echo "[5/5] Reloading systemd daemon"
systemctl daemon-reload
echo "Systemd daemon reloaded"
echo ""

echo "Installation completed successfully!"
echo ""
echo "Usage:"
echo "  Start a restore:"
echo "    systemctl start lwbackup-restore@<backup-name>"
echo ""
echo "  Check restore status:"
echo "    systemctl status lwbackup-restore@<backup-name>"
echo ""
echo "  View restore logs:"
echo "    journalctl -u lwbackup-restore@<backup-name> -f"
echo ""
echo "Example:"
echo "  systemctl start lwbackup-restore@full_2025-11-06_13-01-47"
echo ""
echo "Note: The systemd service runs as root automatically."
echo "      No sudo password is required when using systemctl."
echo ""
