# Windows 原生 D3D11VA 硬解实验

原版 FFmpeg 和 mpv 可以通过 Windows 的 [Direct3D 11 视频解码接口](https://learn.microsoft.com/en-us/windows/win32/medfound/supporting-direct3d-11-video-decoding-in-media-foundation) 调用 PVE 上的 Intel 核显。测试组合为 N6000、iHD 25.2.3、Windows 10 LTSC 2021 x64、Yttrium 和专用 TAP。驱动和服务两端都需要安装，功能默认关闭。

[共享帧可选路径](shared.md) 已支持 IVSHMEM 和宿主 VideoProc 直接写入。下文介绍基础传输、构建和验收。

## 数据流

1. [来宾用户态驱动](https://github.com/NoobMaster233/virtio-win-mesa/tree/cf36dfe8babd2dd280b0530adf7bfc588c0f551e/src/gallium/frontends/d3d10umd) 通过 `ppfnRetrieveSubObject` 提供 [D3D11.1 视频功能表](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/ns-d3d10umddi-d3d11_1ddi_videodevicefuncs)。按开关公布 H.264 VLD、HEVC Main 和 Main10。Windows 管理解码器、输出视图、图像参数、切片和压缩数据。HEVC 只在需要缩放列表时提交量化表。
2. 每个解码器建立一条连接。[宿主进程](host.cpp) 按需创建参考表面并调用 iHD。H.264 使用短切片。实测本机 iHD 的 HEVC Main 和 Main10 只接受普通切片模式。[HEVC 转换代码](hevc.h) 结合 DXVA 的参考帧集合与切片头，生成 VA-API 所需的长格式切片参数。压缩图像数据交给视频引擎解码。
3. 默认经 TCP 传回完整的 NV12 或 P010 帧。启用共享后只发完成通知，驱动从共享区读取。驱动把亮度和色度写入对应的纹理数组层。应用可取回帧做校验，也可交给 D3D11 渲染。两端之间仍存在同步、内存拷贝与传输成本。

适用范围为 x64、逐行、非加密 4:2:0、单帧一次提交，纹理上限为 3840×2176、32 层，单帧压缩数据上限 4 MiB。HEVC 支持 8 位 Main 和 10 位 Main10，暂不接收 tiles、依赖切片、PCM 或长期参考图像。FFmpeg 可能把 1920×1080 的图像放进 1920×1152 的 HEVC 纹理。宿主只读取编码区域，补齐的行列置零。应用仍要处理可见区域裁切。

视频处理器查询返回空能力，驱动不提供视频处理、受保护播放和原生编码接口。硬件编码走 [Media Foundation 组件](../)。按进程启用实验开关，避免影响其他程序。

## 基础 TCP 路径实测

- Windows 10 LTSC 2021 x64，4 vCPU、3 GiB 来宾内存，1280×720 无头桌面，FFmpeg 9.1。原有 [8 段 H.264](../../results/d3d11va-avc.json) 共 621 帧。[新增 10 段](../../results/d3d11va-extended.json) 共 988 帧，含 B 帧、多切片、裁切、缩放列表以及 4K H.264 和 HEVC Main10。18 段的原始帧 SHA-256、纹理回传次数、解码器完成数和宿主视频引擎计数全部通过。
- [D3D11 纹理测试](../nv12.cpp) 的 NV12、P010 各 3,225,600 像素，Y、U、V 和透明度差异均为零。两种格式共 24 个上传、区域拷贝、区域更新和映射读写检查通过。开启和关闭实验功能各呈现 240 帧，三次像素回读各匹配 54,280 个采样点。
- mpv 自动选中 D3D11VA，禁用软件回退。基于 24 fps、10 秒样片，720p Main10、1080p Main、1080p Main10 的解码器各交付 240 帧，显示环节分别丢 11、32、28 帧。4K Main10 短片的 16 帧全部解码，显示丢 7 帧。4K 每次跨机回传约 25 MB，现阶段更适合验证正确性。
- Edge 95 的默认视频叠加路径在实验中报 VDA Error 4。独立配置目录加 `--disable-direct-composition-video-overlays` 后，浏览器能调用本驱动解码 1080p H.264。一次前台测试中宿主完成 240 帧，页面报告丢 67 帧。这项兼容性验证只覆盖上述旧版浏览器和本地合成视频。
- 同一 FFmpeg 进程将 48 帧 1080p HEVC Main10 交给 D3D11VA 解码，经 CPU 回读和转换为 8 位 NV12，再分别送到 H.264、HEVC 硬件 MFT。两次均编码 48 帧，回读零解码错误。对照转为 8 位的原片，PSNR 分别为 48.07 和 49.09 dB。

[播放计数](../../results/d3d11va-playback.json) 来自 mpv v0.42.0-269-gafd386480 和 Edge 95.0.1020.44。mpv 选项见下方。第一组加 `--hwdec-extra-frames=0`。第二组使用默认额外帧数和下列轻量设置，保持原始解码尺寸，缩小显示窗口。720p Main10 和 1080p Main10 的显示丢帧分别为 2、10。两组各测一次，多项设置有变化，实际效果还受宿主负载影响。

```bat
mpv.com --no-config --no-audio --vo=gpu --gpu-context=d3d11 --hwdec=auto --hwdec-software-fallback=no --profile=fast --scale=bilinear --dscale=bilinear --cscale=bilinear --dither-depth=no --deband=no --interpolation=no --geometry=854x480 movie.mp4
```

在扩展测试的 4K Main10 片段中，宿主逐帧准备和解码平均 11.3 ms，回读整理 24.0 ms，发送 38.8 ms。Windows 从提交到接收平均 79.5 ms，包含宿主的上述时间。另花 17.6 ms 写纹理。参见[共享后同机对照](shared.md)。

## 早期 H.264 分支的其他测试

- 1080p 的 10 秒样片在含回读和计算哈希的测试中用时 6.26 秒。另一次 mpv 测试使用 `--hwdec=auto`，关闭软件回退，选中 `d3d11va` 并通过 GPU 输出 `d3d11[nv12]`。暂停约 95 秒后，原解码会话完成全部 240 帧。
- Windows 播放同一段 1080p 视频时，飞牛影视的 FFmpeg 同时将 240 帧 HEVC Main10 硬解、缩放并编码为 720p H.264，回读得到 240 帧。
- 原版 FFmpeg 在同一进程中用 D3D11VA 解码 48 帧 720p H.264，接入硬件 MFT。HEVC 和 H.264 两次编码均输出 48 帧，回读 PSNR 分别为 50.46 和 49.71 dB。
- 启用与关闭开关各做一次 240 帧 [D3D11 呈现测试](../../tools/present.c)，每次三组像素回读全部匹配。其他 GPU 和游戏需单独验证。

## 构建宿主进程

按[基础服务说明](../)准备私有网卡、`n6000-win-mf.service` 和 iHD。专用网卡示例为 `n6media`，MAC 为 `02:00:00:00:42:42`，主机地址为 `169.254.42.1`。此服务使用同一网络命名空间中的独立端口 49162。仅供单台可信、可恢复的虚拟机使用。链路明文传输，禁止接入局域网或端口转发。[适用环境](../../SECURITY.md)

从本仓库根目录执行。先在独立环境使用当前版本的 `windows/server.py`，新版本保留原有默认行为，并新增 `--avc` 选项。

```sh
mkdir -p build
g++ -std=c++17 -O2 -Wall -Wextra -Werror windows/d3d11va/test-params.cpp -o build/test-params -lva-drm -lva
build/test-params
g++ -std=c++17 -O2 -Wall -Wextra -Werror windows/d3d11va/host.cpp -o build/avc-worker -lva-drm -lva
install -m 755 build/avc-worker /opt/n6000-win-mf/
install -m 644 windows/examples/n6000-win-avc.service.example /etc/systemd/system/n6000-win-avc.service
systemctl daemon-reload
```

如果 iHD 在独立目录，两个单元都要设置实际的库和驱动目录。每次虚拟机开机、基础服务完成 `link start` 后执行 `systemctl start n6000-win-avc.service`。当前握手要求 H.264 支持 `VA_DEC_SLICE_MODE_BASE`，HEVC 需要对应档次的 `VA_DEC_SLICE_MODE_NORMAL`。用 `journalctl -u n6000-win-avc` 观察创建会话和解码结果。实验时也用过独立的临时私有网卡服务替代基础单元，共享网络命名空间的方法相同。

## 构建 Windows 实验驱动

使用单独的可丢弃虚拟机，保留原系统盘、EFI 和显卡驱动。先按 [Yttrium 上游说明](https://github.com/arehnman/yttrium-virtio-gpu) 确认基础渲染能运行，保留独立管理通道。此处仅提供源码，跨版本替换显示驱动可能导致无法进入桌面。

Linux 交叉编译实测使用 MinGW-w64 GCC 10.3 POSIX、Meson 1.13.1、Ninja、Windows SDK 和 WDK 10.0.26100.3323。以下步骤从空工作目录开始，先复制本目录的 [cross.ini](cross.ini)。编译修复与视频功能分支分别维护。

```sh
git clone https://github.com/NoobMaster233/virtio-win-mesa.git mesa
git -C mesa switch --detach cf36dfe8babd2dd280b0530adf7bfc588c0f551e
git -C mesa cherry-pick --no-commit 5c66ad89886345b1a5ba5a23226e14e205b9008e
```

根据 `mesa/include/winddk/README.txt` 放置对应版本头文件，同时加入 `dxgicommon.h` 和 `d3d12TokenizedProgramFormat.hpp`。Linux 文件名区分大小写，保留 SDK 原有拼写并添加全小写别名。让 MinGW 的 C 和 C++ 编译器都能找到这些头文件。测试使用临时工具链的 include 目录，仅为缺失文件增加符号链接，保留工具链已有头文件。

```sh
meson setup build mesa --cross-file cross.ini \
    -Dbuildtype=release \
    -Db_ndebug=true \
    -Dplatforms=windows \
    -Dgallium-drivers=softpipe \
    -Dgallium-d3d10umd=true \
    -Dgallium-yttrium=true \
    -Dgallium-d3d10-dll-name=yt-test \
    -Dvulkan-drivers= \
    -Dllvm=disabled \
    -Dglx=disabled \
    -Degl=disabled \
    -Dgles1=disabled \
    -Dgles2=disabled \
    -Dopengl=false \
    -Dshared-glapi=disabled \
    -Dvideo-codecs= \
    -Dbuild-tests=false \
    -Dzstd=disabled \
    -Dzlib=disabled \
    -Dglvnd=disabled \
    -Dxmlconfig=disabled \
    -Dtools= \
    -Ddefault_library=static \
    -Dwrap_mode=nofallback
ninja -C build src/gallium/targets/d3d10umd/yt-test.dll
x86_64-w64-mingw32-strip -o avc.dll build/src/gallium/targets/d3d10umd/yt-test.dll
```

将 DLL 作为测试机对应 Yttrium 适配器的 x64 用户态组件随驱动部署，保留 x86 组件。运行时加载路径会缓存，冷启动后检查实际加载模块。测试环境使用独立文件名，只在临时系统盘内修改该适配器的 `UserModeDriverName`，保留原有多字符串项的数量和顺序。不同来宾的适配器编号会变化。

## 验收

从主仓库根目录执行 `bash windows/d3d11va/samples.sh build/avc-samples`。复制 8 个 MP4、[verify.cmd](verify.cmd) 和支持 D3D11VA 的 x64 FFmpeg 到 Windows 的新测试目录。保持宿主无其他 D3D11VA 测试任务，开始前在宿主执行 `START=$(date --iso-8601=seconds)`。运行 `verify.cmd`，取回 `avc-check.log`。该脚本只对自身子进程设置开关。

```sh
journalctl -u n6000-win-avc --since "$START" -o cat >host.log
python3 windows/d3d11va/check.py build/avc-samples/reference.txt avc-check.log host.log
```

扩展测试在第二个空目录执行。运行 `bash windows/d3d11va/extended.sh build/extended`，将新生成的 10 个 MP4、[extended.cmd](extended.cmd) 和 FFmpeg 放在同一目录。单独记录这次运行的宿主日志，按相同方法检查。

```sh
python3 windows/d3d11va/check.py build/extended/reference.txt extended.log host-extended.log
```

校验程序按 FFmpeg 的 H.264 16 像素、HEVC 128 像素对齐方式检查回传尺寸。用实际生成的参考文件校验，编码器版本变化可能改变参考哈希。

手动验证可使用以下命令。在新窗口中运行，退出窗口后开关失效。

```bat
set "D3D10UMD_YTTRIUM_NV12=1"
set "D3D10UMD_YTTRIUM_AVC=1"
set "D3D10UMD_YTTRIUM_HEVC=1"
mpv.com --no-config --no-audio --vo=gpu --gpu-context=d3d11 --hwdec=auto --hwdec-software-fallback=no --hwdec-extra-frames=0 movie.mp4
ffmpeg.exe -n -xerror -hwaccel d3d11va -hwaccel_output_format d3d11 -i full.mp4 -an -vf "hwdownload,format=p010le,format=nv12" -c:v hevc_mf -hw_encoding 1 -b:v 8M -g 24 out.mp4
```

前两个环境变量开启 H.264，第三个增加 HEVC。按[媒体组件构建步骤](../)生成 `nv12.exe`，分别用 `native` 和 `p010` 参数测试纹理。转码命令依赖已安装的 HEVC 硬件 MFT。确保驱动和媒体组件选用同一专用网卡。将编码器换成 `h264_mf` 并更换输出文件名可测 H.264。撤回时关闭媒体程序，停止 `n6000-win-avc.service`，恢复原驱动或丢弃实验来宾。此实验分支与上游正在审查的 [NV12 补丁](https://github.com/arehnman/virtio-win-mesa/pull/3) 分开维护。
