#!/bin/bash
. "$(dirname "$0")/lib.sh"
Q="Is priority inheritance active on the target, and who holds the lock that a high priority thread is waiting on?"
say_cmd "claude -p \"$Q\""
SONDE_HOST=100.106.238.109 "$(dirname "$0")/ask.sh" "$Q"
sleep 4
