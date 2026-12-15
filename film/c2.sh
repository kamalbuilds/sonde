#!/bin/bash
. "$(dirname "$0")/lib.sh"
say_cmd "qcc -Vgcc_ntox86_64 -O2 -o sonded daemon/sonded.c -lsocket"
ssh newmini-ts 'bash dk.sh sonde/scripts/build-target.sh 2>&1' | grep -E "qcc|ELF" | cut -c1-110
sleep 1
say_cmd "nc 100.106.238.109 7800   # {\"op\":\"sysinfo\"}"
printf '{"op":"sysinfo"}\n' | nc -w 3 100.106.238.109 7800 | fold -w 104
sleep 4
