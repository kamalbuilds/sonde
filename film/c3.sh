#!/bin/bash
. "$(dirname "$0")/lib.sh"
Q="Which threads on the target run above priority 50 and what are they blocked on?"
say_cmd "claude -p \"$Q\""
SONDE_HOST=100.106.238.109 "$(dirname "$0")/ask.sh" "$Q"
sleep 4
