#!/bin/bash
. "$(dirname "$0")/lib.sh"
printf '\n'
printf '\033[1;38;5;80m   sonde\033[0m   MCP tools served by the QNX target\n\n'
for t in qnx_threads qnx_priority_analysis qnx_processes qnx_resmgrs qnx_slog qnx_sysinfo qnx_exec qnx_signal qnx_read_file; do printf '     %s\n' "$t"; sleep 0.35; done
printf '\n   \033[38;5;80mgithub.com/kamalbuilds/sonde\033[0m\n\n   QNX 8.0 x86_64  |  qcc gcc 12.2  |  MIT\n'
sleep 5
