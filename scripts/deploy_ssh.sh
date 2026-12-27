#!/bin/sh
# deploy_ssh.sh — LMPC-safe SSH deployment for NBT EVO Android Auto.
#
# Follows nbt-evo-toolkit/docs/staging-files-over-ssh.md:
#   - Streams tarball via bsdtar into /tmp/aa_stage
#   - Remounts /fs/sda0 read-write, creates NEW loose files ONLY under
#     /fs/sda0/opt/hmi/ID5/data/ro/Plugins/AAPlugin/ (never modifies stock files!)
#   - Optionally stages hu.crt / hu.key into /var/nbtevo_aa/
#   - Restores /fs/sda0 read-only (mount -ur /fs/sda0)
#   - Triggers detached HMI restart (OnOffDSICommander appreset)
#
# Usage:
#   ./scripts/deploy_ssh.sh <dev-ip> stage0
#   ./scripts/deploy_ssh.sh <dev-ip> full [certs_dir]

set -eu
DEV_IP="${1:-}"
MODE="${2:-stage0}"
CERTS_DIR="${3:-}"

if [ -z "$DEV_IP" ]; then
    echo "Usage: $0 <nbtevo-dev-ip> <stage0|full> [certs_dir]" >&2
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
SSH_OPTS="-o HostKeyAlgorithms=+ssh-rsa -o StrictHostKeyChecking=accept-new"

if [ "$MODE" = "stage0" ]; then
    TARBALL="$ROOT_DIR/out/qnx/nbtevo-aa-stage0.tar"
elif [ "$MODE" = "full" ]; then
    TARBALL="$ROOT_DIR/out/qnx/nbtevo-aa-full.tar"
else
    echo "Mode must be 'stage0' or 'full'" >&2
    exit 1
fi

if [ ! -f "$TARBALL" ]; then
    echo "Tarball not found: $TARBALL (run python3 tools/build.py --target qnx first)" >&2
    exit 1
fi

echo "1) Streaming $TARBALL to root@${DEV_IP}:/tmp/aa_stage..."
ssh $SSH_OPTS "root@${DEV_IP}" 'rm -rf /tmp/aa_stage && mkdir -p /tmp/aa_stage && cd /tmp/aa_stage && bsdtar -xf -' < "$TARBALL"

if [ -n "$CERTS_DIR" ] && [ -f "$CERTS_DIR/hu.crt" ] && [ -f "$CERTS_DIR/hu.key" ]; then
    echo "2) Pushing hu.crt and hu.key to /var/nbtevo_aa/..."
    tar -cf - -C "$CERTS_DIR" hu.crt hu.key | \
        ssh $SSH_OPTS "root@${DEV_IP}" 'mkdir -p /var/nbtevo_aa && cd /var/nbtevo_aa && bsdtar -xf - && chmod 600 hu.key'
fi

echo "3) Installing loose files under /fs/sda0/opt/hmi/ID5/data/ro/Plugins/AAPlugin/ + appreset..."
ssh $SSH_OPTS "root@${DEV_IP}" '
set -e
DEST="/fs/sda0/opt/hmi/ID5/data/ro/Plugins/AAPlugin"
mount -uw /fs/sda0
mkdir -p "$DEST" /var/nbtevo_aa
cp /tmp/aa_stage/* "$DEST/"
chmod 755 "$DEST/libAAPlugin.so"
for b in nbtevo_aa nbtevo_aa_display nbtevo_aa_audio nbtevo_aa_ctl; do
    [ -f "$DEST/$b" ] && chmod 755 "$DEST/$b"
done
sync
mount -ur /fs/sda0
ls -la "$DEST"
rm -rf /tmp/aa_stage
touch /tmp/aa_pre_reset
LD_LIBRARY_PATH=/opt/car/lib on -d /opt/car/bin/OnOffDSICommander appreset
'

echo "Deployed ($MODE). Wait ~20-30s for HmiMain3D to respawn, then verify:"
echo "  ssh $SSH_OPTS root@${DEV_IP} 'ls -l /tmp/aaplugin_loaded /tmp/aaplugin_created; sloginfo | grep -i aa'"
