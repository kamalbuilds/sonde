#!/bin/bash
# Build sonded for QNX 8.0 x86_64 with qcc (run inside the qnx800 docker image, see README).
set -euo pipefail
. ~/qnx800/qnxsdp-env.sh
cd "$(dirname "$0")/.."
mkdir -p bin/qnx-x86_64
qcc -Vgcc_ntox86_64 -Wall -O2 -o bin/qnx-x86_64/sonded daemon/sonded.c -lsocket
qcc -Vgcc_ntox86_64 -Wall -O2 -o bin/qnx-x86_64/rtdemo daemon/rtdemo.c
file bin/qnx-x86_64/sonded || true
