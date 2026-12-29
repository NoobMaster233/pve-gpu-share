@echo off
setlocal EnableExtensions
cd /d "%~dp0" || exit /b 2
if exist avc-check.log (echo Use a new test directory. & exit /b 3)
set "D3D10UMD_YTTRIUM_NV12=1"
set "D3D10UMD_YTTRIUM_AVC=1"
set "N6_AVC_TRACE=1"
for %%v in (tiny avc fhd base crop scale many long) do (
    if not exist %%v.mp4 exit /b 4
    echo *** %%v>>avc-check.log
    ffmpeg.exe -nostdin -hide_banner -nostats -loglevel verbose -xerror -hwaccel d3d11va -hwaccel_output_format d3d11 -i %%v.mp4 -an -vf "hwdownload,format=nv12" -f hash -hash sha256 - >> avc-check.log 2>&1 || exit /b 5
)
echo DONE>>avc-check.log
exit /b 0
