#!/bin/bash
# Use a new directory. All clips are generated locally from testsrc2.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
mkdir -- "${1:?supply a new sample directory}"
cd -- "$1"
avc() {
    ffmpeg -v error -nostdin -n -f lavfi -i "testsrc2=s=$1:r=24:d=$2" -c:v libx264 \
        -preset veryfast -threads 2 -bf 3 -g 24 -movflags faststart "$3"
}
hevc() {
    ffmpeg -v error -nostdin -n -f lavfi -i "testsrc2=s=$1:r=24:d=$2,format=yuv420p10le" \
        -c:v libx265 -preset ultrafast -x265-params 'pools=2:frame-threads=1:bframes=3:keyint=24:log-level=error' \
        -tag:v hvc1 -movflags faststart "$3"
}
avc 1280x720 2 avc.mp4
hevc 1280x720 2 ten.mp4
avc 1920x1080 3 avcb.mp4
hevc 1920x1080 3 hevcb.mp4
hevc 3840x2160 1 uhd.mp4
python3 "$here/reference.py" avcb.mp4 hevcb.mp4 uhd.mp4 >reference.txt
