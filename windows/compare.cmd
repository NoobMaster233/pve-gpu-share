@echo off
setlocal EnableExtensions
cd /d "%~dp0" || exit /b 1
if not "%D3D10UMD_YTTRIUM_NV12%"=="1" (echo Requires a patched x64 UMD and opt-in. & exit /b 2)
for %%f in (textures.exe nv12.exe avc.mp4 ten.mp4) do if not exist "%%f" exit /b 3
for %%f in (comparison.log nv.h264 nv.hevc bg.h264 bg.hevc) do if exist "%%f" exit /b 4
nv12.exe native || exit /b 5
call :run > comparison.log 2>&1
exit /b %errorlevel%
:run
echo WARMUP
call :pair nv || exit /b 6
call :pair bg || exit /b 6
echo BEGIN
for %%m in (nv bg bg nv nv bg bg nv) do call :pair %%m || exit /b 7
echo END
exit /b 0
:pair
set "D3D10UMD_YTTRIUM_NV12="
set "extra="
if "%1"=="nv" (
  set "D3D10UMD_YTTRIUM_NV12=1"
  set "extra=nv12"
)
echo start %1 %time%
textures.exe "%cd%\ten.mp4" %1.h264 %extra% || exit /b 1
echo first %1 0 %time%
textures.exe "%cd%\avc.mp4" %1.hevc %extra% || exit /b 1
echo second %1 0 %time%
exit /b 0
