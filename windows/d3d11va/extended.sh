#!/bin/bash
set -euo pipefail
mkdir -- "${1:?supply a new directory}"
cd -- "$1"
while read -r name size frames profile extra;do
  pix=nv12
  fmt=yuv420p
  if [[ $profile == main10 ]]; then pix=p010le;fmt=yuv420p10le;fi
  if [[ $profile == avc ]];then
    flags=(-c:v libx264 -threads 3 -preset veryfast -g 24 -bf 3)
  else
    flags=(-c:v libx265 -preset veryfast -x265-params "log-level=error:pools=2:frame-threads=1:bframes=3:keyint=24$extra" -tag:v hvc1)
  fi
  ffmpeg -v error -nostdin -n -f lavfi -i "testsrc2=s=$size:r=24,format=$fmt" -frames:v "$frames" "${flags[@]}" -movflags faststart "$name.mp4"
  hash=$(ffmpeg -nostdin -v error -xerror -threads 2 -i "$name.mp4" -pix_fmt "$pix" -f hash -hash sha256 -)
  printf '%s %s %s %s %s\n' "$name" "$size" "$frames" "$profile" "${hash#SHA256=}" >> reference.txt
done <<'CLIPS'
he 320x192 12 main
ten 640x360 32 main10
hdb 1280x720 96 main
hds 854x478 48 main10 :scaling-list=default
full 1920x1080 48 main10 :slices=3
avc4 3840x2160 16 avc
uhd 3840x2160 16 main10
movie 1920x1080 240 main10
medium 1280x720 240 main10
movie8 1920x1080 240 main
CLIPS
