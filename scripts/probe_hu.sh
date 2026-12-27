#!/bin/sh
# probe_hu.sh — Read-only discovery script for an OPT_DEBUG BMW NBT EVO head unit.
#
# Runs in ONE SSH session (respects QNX inetd login rate cap!) and collects every
# target-specific fact needed to tune Android Auto on your car:
#   - HMI data root & existing Plugins/ directory
#   - USB stacks (OMAP /dev/io-usb vs Jacinto /net/hu-jacinto/dev/io-usb) + usb -v
#   - GENIVI LayerManagerControl screens & layers + Screen 0 CID resolution
#   - Audio devices (/dev/snd and /net/hu-jacinto/dev/snd)
#   - Presence of libdce.so.1, libscreen.so.1, libilmClient.gpp.so.1, libusbdi.so.2, libasound.so.2
#   - Writable persistent mount candidates (/var, /fs/sda1, etc.)
#
# Usage: ./scripts/probe_hu.sh <dev-ip> [output_file]

set -eu
DEV_IP="${1:-}"
OUT_FILE="${2:-hu_probe_$(date +%Y%m%d_%H%M%S).txt}"

if [ -z "$DEV_IP" ]; then
    echo "Usage: $0 <nbtevo-dev-ip> [output_file]" >&2
    exit 1
fi

echo "Probing NBT EVO at root@${DEV_IP} (read-only, single SSH session) -> ${OUT_FILE}"

ssh -o HostKeyAlgorithms=+ssh-rsa -o StrictHostKeyChecking=accept-new "root@${DEV_IP}" '
echo "=== UNAME / MOUNTS ==="
uname -a
mount
df -h 2>/dev/null || df

echo "=== HMI PATHS ==="
ls -ld /opt/hmi/data/ro /fs/sda0/opt/hmi/ID5/data/ro /fs/sda0/opt/hmi/ID5/data/ro/Plugins /fs/sda0/opt/hmi/ID5/data/ro/PluginsCoded 2>&1
ls -la /var /fs/sda1 2>&1

echo "=== QNET NODES ==="
ls -la /net 2>&1

echo "=== USB STACKS ==="
ls -la /dev/io-usb* /net/*/dev/io-usb* 2>&1
usb -v 2>&1 || true

echo "=== AUDIO DEVICES ==="
ls -la /dev/snd /net/*/dev/snd 2>&1

echo "=== LIBRARIES (OMAP) ==="
ls -la /usr/lib/libdce* /usr/lib/libscreen* /usr/lib/libilm* /usr/lib/libusbdi* /usr/lib/libasound* /opt/hmi/ID5/lib/libAppFramework* /opt/hmi/ID5/lib/libCoreFramework* /opt/hmi/ID5/lib/libdce* 2>&1

echo "=== GENIVI LAYER MANAGER ==="
/opt/sys/bin/LayerManagerControl get scene 2>&1 || true
/opt/sys/bin/LayerManagerControl get layers 2>&1 || true
/opt/sys/bin/LayerManagerControl get surfaces 2>&1 || true

echo "=== PROCESSES ==="
pidin -p HmiMain3D 2>&1 || true
pidin | grep -iE "usb|audio|screen|layer|dce|carplay|hmi" 2>&1 || true
' > "$OUT_FILE"

echo "Done! Saved probe output to ${OUT_FILE}"
