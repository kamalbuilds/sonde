#!/bin/bash
. "$(dirname "$0")/lib.sh"
say_cmd "uname -a; pidin -p rtdemo        # native tools, serial console of the QNX VM"
ssh newmini-ts "(sleep 1; printf 'uname -a; pidin -p rtdemo\n'; sleep 3) | nc 127.0.0.1 5580" | tr -d '\r' | grep -v '^$' | grep -v 'uname -a; pidin' | grep -v '^#$' | cut -c1-100
sleep 5
