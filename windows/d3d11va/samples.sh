#!/bin/bash
# Create a new directory. All samples use local FFmpeg test patterns.
set -euo pipefail
mkdir -- "${1:?supply a new directory}"
cd -- "$1"
while read -r name size frames profile b slices extra; do
  opts=()
  if [[ $profile != auto ]]; then
    opts=(-profile:v "$profile" -x264-params "slices=$slices$extra")
  fi
  ffmpeg -v error -nostdin -n -f lavfi -i "testsrc2=s=$size:r=24" -frames:v "$frames" \
    -c:v libx264 -preset veryfast -threads "$([[ $profile == auto ]] && echo 2 || echo 3)" \
    -bf "$b" "${opts[@]}" -g 24 -movflags faststart "$name.mp4"
  hash=$(ffmpeg -nostdin -v error -xerror -threads 2 -i "$name.mp4" -pix_fmt nv12 -f hash -hash sha256 -)
  printf '%s %s %s %s\n' "$name" "$size" "$frames" "${hash#SHA256=}" >> reference.txt
done <<'CLIPS'
tiny 320x192 8 auto 0 1
avc 1280x720 48 auto 3 1
fhd 1920x1080 24 auto 3 1
base 640x360 60 baseline 0 1
crop 854x478 49 main 2 2
scale 640x368 48 high 3 2 :cqm=jvt
many 1280x720 144 high 3 6
long 1920x1080 240 high 3 4
CLIPS
