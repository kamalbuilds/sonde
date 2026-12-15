#!/bin/bash
# Build the QNX 8.0 x86_64 QEMU image with sonded installed and started at boot (run in the qnx800 docker image).
set -euo pipefail
. ~/qnx800/qnxsdp-env.sh
WORK=${WORK:-$HOME/mcp-vm}
SONDE=${SONDE:-$HOME/sonde}
mkdir -p "$WORK/local/snippets"
cd "$WORK"
cat > local/snippets/data_files.custom <<EOF
[uid=0 gid=0 perms=0755] sonde/sonded = $SONDE/bin/qnx-x86_64/sonded
[uid=0 gid=0 perms=0755] sonde/rtdemo = $SONDE/bin/qnx-x86_64/rtdemo
EOF
cat > local/snippets/post_start.custom <<'EOF'
echo "sonde: starting target daemon"
on -d /data/sonde/rtdemo
on -d sh -c 'while true; do /data/sonde/sonded -w -p 7800; echo "sonde: sonded exited, restarting"; sleep 1; done'
EOF
mkqnximage --type=qemu --arch=x86_64 --hostname=sonde --ssh-ident=none --clean --build
echo "image built in $WORK/output"
