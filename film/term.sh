#!/usr/bin/env bash
# usage: film/term.sh <script.sh> <out.mp4> [cols] [rows]  : real pty capture (asciinema) -> agg -> 1920x1080 mp4
set -e
S=$1; O=$2; C=${3:-100}; Rw=${4:-22}
FF=/opt/homebrew/opt/ffmpeg-full/bin/ffmpeg
asciinema rec --overwrite -q --window-size ${C}x${Rw} -c "bash $S" ${O%.mp4}.cast >/dev/null 2>&1
agg --idle-time-limit ${IDLE:-5} --font-size ${FONT:-32} --theme 0b0f14,e6edf3,0b0f14,ff5c57,5af78e,f3f99d,57c7ff,ff6ac1,9aedfe,f1f1f0 ${O%.mp4}.cast ${O%.mp4}.gif >/dev/null 2>&1
$FF -y -v error -i ${O%.mp4}.gif -vf "scale=1920:1080:force_original_aspect_ratio=decrease,pad=1920:1080:(ow-iw)/2:(oh-ih)/2:color=0x0b0f14,format=yuv420p" -r 30 -c:v libx264 -crf 17 $O
echo $O
