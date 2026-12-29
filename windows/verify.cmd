@echo off
setlocal EnableExtensions
cd /d "%~dp0"
if exist h264.mp4 (echo Use a fresh test directory. & exit /b 1)
for %%f in (avcb.mp4 hevcb.mp4 uhd.mp4 caps.exe reader.exe reader32.exe textures.exe textures32.exe) do if not exist "%%f" (echo Missing %%f & exit /b 2)
where ffmpeg >nul || exit /b 3
call :tests > verified.log 2>&1
call :perf > speed.log 2>&1
findstr /i /c:"name:" /c:"SourceReader decoder" /c:"verified D3D11" /c:"failure" verified.log
echo Verification done
exit /b
:tests
echo BEGIN %date% %time%
caps.exe
for %%c in (h264 hevc) do (
ffmpeg -hide_banner -v verbose -y -f lavfi -i testsrc2=s=1280x720:r=24 -frames:v 96 -pix_fmt nv12 -c:v %%c_mf -hw_encoding 1 -b:v 4000k -g 48 -movflags faststart %%c.mp4 > %%c.log 2>&1
findstr /i /c:"failed" /c:"MFT name" /c:"Error while" /c:"could not" /c:"frames encoded" %%c.log
ffmpeg -v error -stats -i %%c.mp4 -pix_fmt nv12 -f rawvideo -y %%c.nv12
certutil -hashfile %%c.nv12 SHA256
)
reader.exe "%cd%\h264.mp4" avc2.out 2
certutil -hashfile avc2.out SHA256
reader.exe "%cd%\hevc.mp4" hevc2.out
certutil -hashfile hevc2.out SHA256
reader32.exe "%cd%\h264.mp4" avc2.out 2
certutil -hashfile avc2.out SHA256
reader32.exe "%cd%\hevc.mp4" hevc2.out
certutil -hashfile hevc2.out SHA256
textures.exe "%cd%\hevc.mp4" round.h264
echo dx1=%errorlevel%
textures.exe "%cd%\h264.mp4" round.hevc
echo dx2=%errorlevel%
for %%c in (h264 hevc) do if exist round.%%c ffmpeg -v error -stats -i round.%%c -f null -
ffmpeg -hide_banner -nostats -i hevc.mp4 -framerate 24 -i round.h264 -lavfi "[0:v]settb=1/24,setpts=N[a];[1:v]settb=1/24,setpts=N[b];[a][b]psnr" -f null - 2>&1 | findstr /i "psnr error frame="
ffmpeg -hide_banner -nostats -i h264.mp4 -framerate 24 -i round.hevc -lavfi "[0:v]settb=1/24,setpts=N[a];[1:v]settb=1/24,setpts=N[b];[a][b]psnr" -f null - 2>&1 | findstr /i "psnr error frame="
textures32.exe "%cd%\hevc.mp4" out32.h264
textures32.exe "%cd%\h264.mp4" out32.hevc
for %%c in (h264 hevc) do if exist out32.%%c ffmpeg -v error -stats -i out32.%%c -f null -
reader.exe "%cd%\avcb.mp4" a.out 2
certutil -hashfile a.out SHA256
reader.exe "%cd%\hevcb.mp4" b.out
ffmpeg -v error -s 1920x1088 -f rawvideo -pix_fmt nv12 -i b.out -vf "crop=1920:1080:0:0" -pix_fmt nv12 -f hash -hash sha256 -
reader.exe "%cd%\uhd.mp4" uhd.out
certutil -hashfile uhd.out SHA256
echo END %date% %time%
exit /b
:perf
echo default H264
reader.exe "%cd%\h264.mp4" NUL
for %%f in (h264 hevc avcb hevcb uhd) do (
call :bench %%f
)
exit /b
:bench
echo BEGIN %1 %time%
for /l %%r in (1,1,3) do (
if "%1"=="h264" ( reader.exe "%cd%\%1.mp4" NUL 2 ) else if "%1"=="avcb" ( reader.exe "%cd%\%1.mp4" NUL 2 ) else ( reader.exe "%cd%\%1.mp4" NUL )
)
echo END %1 %time%
exit /b
