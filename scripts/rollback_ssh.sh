#!/bin/sh
# rollback_ssh.sh — Clean, LMPC-safe rollback of AAPlugin on BMW NBT EVO.
#
# Per nbt-evo-toolkit/docs/staging-files-over-ssh.md:
# Moves the plugin directory out of Plugins/ before restarting the HMI (never unlink a
# currently-loaded .so out from under a running HmiMain3D), triggers appreset, and restores RO.
#
# Usage: ./scripts/rollback_ssh.sh <dev-ip>

set -eu
DEV_IP="${1:-}"
if [ -z "$DEV_IP" ]; then
    echo "Usage: $0 <nbtevo-dev-ip>" >&2
    exit 1
fi

SSH_OPTS="-o HostKeyAlgorithms=+ssh-rsa -o StrictHostKeyChecking=accept-new"

ssh $SSH_OPTS "root@${DEV_IP}" '
set -e
slay -f nbtevo_aa nbtevo_aa_display nbtevo_aa_audio 2>/dev/null || true
mount -uw /fs/sda0
PLUG="/fs/sda0/opt/hmi/ID5/data/ro/Plugins/AAPlugin"
OLD="/fs/sda0/opt/hmi/ID5/data/ro/AAPlugin.removed"
rm -rf "$OLD"
if [ -d "$PLUG" ]; then
    mv "$PLUG" "$OLD"
fi
sync
mount -ur /fs/sda0
LD_LIBRARY_PATH=/opt/car/lib on -d /opt/car/bin/OnOffDSICommander appreset
echo "Moved AAPlugin out of Plugins/ and triggered appreset."
echo "After HMI restarts, optionally remove $OLD under mount -uw /fs/sda0."
'
