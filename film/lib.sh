#!/bin/bash
# source me: typed-command effect for asciinema captures
cyan='\033[38;5;80m'; dim='\033[38;5;245m'; rst='\033[0m'
say_cmd() { printf "${cyan}sonde${rst} ${dim}~${rst} ${cyan}>${rst} "; local s="$1" i; for ((i=0;i<${#s};i++)); do printf '%s' "${s:i:1}"; sleep 0.03; done; sleep 0.4; printf '\n'; }
