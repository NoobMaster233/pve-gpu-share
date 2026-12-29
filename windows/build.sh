#!/bin/bash
# Run on Debian x86-64. Use a clean FFmpeg 7.1.3 source tree and both MinGW-w64 posix compilers.
set -euo pipefail
F=$(realpath "$1")
mkdir -p "$2"
out=$(realpath "$2")
cd "$(dirname "$0")"
if ! test -f "$F/config.h";then
  (cd "$F" && ./configure --disable-everything --disable-x86asm --disable-autodetect --disable-programs \
   --disable-network --disable-avdevice --disable-avformat --disable-avfilter --disable-postproc \
   --disable-swscale --disable-swresample --disable-debug --enable-vaapi --enable-libdrm \
   --enable-decoder=h264,hevc --enable-hwaccel=h264_vaapi,hevc_vaapi --enable-parser=h264,hevc \
   --enable-encoder=h264_vaapi,hevc_vaapi --enable-pic)
fi
make -C "$F" -j "${JOBS:-3}" libavcodec/libavcodec.a libavutil/libavutil.a
gcc -O3 -Wall -Werror -I"$F" worker.c "$F/libavcodec/libavcodec.a" "$F/libavutil/libavutil.a" \
   -lva-drm -lva -lm -ldrm -latomic -pthread -o "$out/mf-worker"
opts=(-O2 -Wall -std=c++17 -D_WIN32_WINNT=0x0a00 -DWINVER=0x0a00 -DNOMINMAX -DUNICODE -D_UNICODE -static -s)
libs=(-lmfreadwrite -lmfplat -lmfuuid -lole32 -loleaut32 -luuid -lws2_32 -liphlpapi -lsetupapi -ldxgi -ldxguid -ladvapi32 -ld3d11)
for arch in x86_64 i686;do
  cc=$arch-w64-mingw32-g++-posix
  suffix=""
  if [[ "$arch" == i686 ]];then suffix=32;fi
  "$cc" "${opts[@]}" -shared -Wl,--kill-at registry.cpp mft.cpp -o "$out/n6media$suffix.dll" "${libs[@]}"
  "$cc" "${opts[@]}" -municode reader.cpp -o "$out/reader$suffix.exe" "${libs[@]}"
  "$cc" "${opts[@]}" -municode textures.cpp -o "$out/textures$suffix.exe" "${libs[@]}"
done
x86_64-w64-mingw32-g++-posix "${opts[@]}" caps.cpp -o "$out/caps.exe" -ld3d12 "${libs[@]}"
x86_64-w64-mingw32-g++-posix "${opts[@]}" nv12.cpp -o "$out/nv12.exe" -ld3dcompiler "${libs[@]}"
(cd "$out";sha256sum mf-worker n6media*.dll reader*.exe textures*.exe caps.exe nv12.exe > SHA256SUMS)
(cd "$out"; sed -e "s/@HASH64@/$(sha256sum n6media.dll | cut -d' ' -f1)/" \
               -e "s/@HASH32@/$(sha256sum n6media32.dll | cut -d' ' -f1)/" \
               "$OLDPWD/install.cmd.in" | sed 's/$/\r/' > install.cmd)
