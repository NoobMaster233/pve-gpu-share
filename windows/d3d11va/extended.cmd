@echo off
setlocal EnableExtensions
cd /d "%~dp0" || exit /b 2
if exist extended.log (echo Use a new test directory. & exit /b 3)
set "D3D10UMD_YTTRIUM_NV12=1"
set "D3D10UMD_YTTRIUM_AVC=1"
set "D3D10UMD_YTTRIUM_HEVC=1"
set "N6_AVC_TRACE=1"
for %%v in (he ten hdb hds full avc4 uhd movie medium movie8) do (
    call :decode %%v || exit /b 5
)
echo DONE>>extended.log
exit /b 0

:decode
if not exist %1.mp4 exit /b 4
set "fmt=nv12"
for %%t in (ten hds full uhd movie medium) do if "%%t"=="%1" set "fmt=p010le"
echo *** %1>>extended.log
ffmpeg.exe -nostdin -hide_banner -nostats -loglevel verbose -benchmark -xerror -hwaccel d3d11va -hwaccel_output_format d3d11 -i %1.mp4 -an -vf "hwdownload,format=%fmt%" -f hash -hash sha256 - >> extended.log 2>&1 || exit /b 5
exit /b 0
