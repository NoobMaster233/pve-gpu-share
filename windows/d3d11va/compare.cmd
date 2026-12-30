@echo off
setlocal EnableExtensions
cd /d "%~dp0" || exit /b 2
if exist compare.log exit /b 3
set "D3D10UMD_YTTRIUM_NV12=1"
set "D3D10UMD_YTTRIUM_AVC=1"
set "D3D10UMD_YTTRIUM_HEVC=1"
if /i "%~1"=="play" goto :play
if /i not "%~1"=="decode" exit /b 4
set N6_AVC_TRACE=1
for %%m in (0 1 1 0) do (
  set "D3D10UMD_YTTRIUM_IVSHMEM=%%m"
  for %%c in (uhdlong movie) do (
    echo *** %%m %%c >>compare.log
    ffmpeg.exe -nostdin -hide_banner -nostats -loglevel verbose -benchmark -xerror -hwaccel d3d11va -hwaccel_output_format d3d11 -i %%c.mp4 -an -c:v wrapped_avframe -f null - >> compare.log 2>&1 || exit /b 8
  )
)
echo BENCH-DONE
exit /b 0
:play
set N6_AVC_TRACE=0
for %%m in (0 1 1 0) do (
 set "D3D10UMD_YTTRIUM_IVSHMEM=%%m"
 for %%c in (movie uhdlong) do (
  echo *** %%m %%c >>compare.log
  mpv.com --no-config --no-audio --vo=gpu --gpu-context=d3d11 --hwdec=auto --hwdec-software-fallback=no --profile=fast --scale=bilinear --dscale=bilinear --cscale=bilinear --dither-depth=no --deband=no --interpolation=no --geometry=854x480 --osd-level=0 --term-status-msg="drops=${frame-drop-count} decoder=${decoder-frame-drop-count} frames=${estimated-frame-number}" %%c.mp4 >>compare.log 2>&1 || exit /b 3
 )
)
echo PLAY-DONE
exit /b 0
