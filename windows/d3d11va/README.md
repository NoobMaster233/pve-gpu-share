# Windows H.264 原生 D3D11VA 实验

原版 FFmpeg 和 mpv 可以通过 Windows 的 [Direct3D 11 视频解码接口](https://learn.microsoft.com/en-us/windows/win32/medfound/supporting-direct3d-11-video-decoding-in-media-foundation) 调用 PVE 上的 Intel 核显。测试组合为 N6000、iHD 25.2.3、Windows 10 LTSC 2021 x64、Yttrium 和专用 TAP。驱动和服务两端都需要安装，功能默认关闭。

## 数据流

1. [来宾用户态驱动](https://github.com/NoobMaster233/virtio-win-mesa/tree/336dff99a519cef82cadd32baa3df5a3bb3b3378/src/gallium/frontends/d3d10umd) 通过 `ppfnRetrieveSubObject` 提供 [D3D11.1 视频功能表](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/ns-d3d10umddi-d3d11_1ddi_videodevicefuncs)。仅公布 H.264 VLD、NV12 和短切片模式。Windows 负责维护解码器、输出视图和四类动态输入缓冲区。
2. 每个解码器建立一条连接。[宿主进程](host.cpp) 把图像参数、量化矩阵和短切片转换为 VA-API 提交，维护 32 个解码表面并调用 iHD。切片载荷直接交给硬件，宿主进程只链接 libva 和 libva-drm。
3. 宿主将完整 NV12 帧传回。驱动把亮度和色度写入对应的纹理数组层。应用可取回帧做校验，也可交给 D3D11 渲染。两端之间仍存在同步、内存拷贝与传输成本。

仅验证了 x64、非加密逐行 H.264 8 位 4:2:0，编码尺寸最大 1920×1088，单帧一次提交，最多 32 个数组层。未实现视频处理器、隔行视频、受保护媒体或 HEVC 解码 DDI。H.264 和 HEVC 的编码以及 HEVC 硬解继续使用 [Media Foundation 组件](../)。程序是否自动使用硬解取决于各自的解码器选择。

## 复测结果

- 原版 Windows FFmpeg 9.1 严格使用 D3D11VA，八段合成视频共 621 帧。逐段核对全部 NV12 字节的 SHA-256、Windows 纹理回传、宿主解码帧数和视频引擎计数，全部通过。[每段结果](../../results/d3d11va-avc.json) 包含 Baseline、Main、High、B 帧、非整宏块的裁切、每帧 6 个切片和自定义量化表。
- 1080p 的 10 秒样片在含回读和计算哈希的测试中用时 6.26 秒。另一次 mpv 测试使用 `--hwdec=auto`，关闭软件回退，选中 `d3d11va` 并通过 GPU 输出 `d3d11[nv12]`。暂停约 95 秒后，原解码会话完成全部 240 帧。
- Windows 播放同一段 1080p 视频时，飞牛影视的 FFmpeg 同时将 240 帧 HEVC Main10 硬解、缩放并编码为 720p H.264，回读得到 240 帧。
- 原版 FFmpeg 在同一进程中用 D3D11VA 解码 48 帧 720p H.264，接入硬件 MFT。HEVC 和 H.264 两次编码均输出 48 帧，回读 PSNR 分别为 50.46 和 49.71 dB。
- 启用与关闭开关各做一次 240 帧 [D3D11 呈现测试](../../tools/present.c)，每次三组像素回读全部匹配。游戏、浏览器和其他 GPU 仍需单独测试。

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

如果 iHD 在独立目录，两个单元都要设置实际的库和驱动目录。每次虚拟机开机、基础服务完成 `link start` 后执行 `systemctl start n6000-win-avc.service`。宿主需要支持 `VA_DEC_SLICE_MODE_BASE`。用 `journalctl -u n6000-win-avc` 观察创建会话和解码结果。实验时也用过独立的临时私有网卡服务替代基础单元，共享网络命名空间的方法相同。

## 构建 Windows 实验驱动

使用单独的可丢弃虚拟机，保留原系统盘、EFI 和显卡驱动。先按 [Yttrium 上游说明](https://github.com/arehnman/yttrium-virtio-gpu) 确认基础渲染能运行，保留独立管理通道。此处仅提供源码，跨版本替换显示驱动可能导致无法进入桌面。

Linux 交叉编译实测使用 MinGW-w64 GCC 10.3 POSIX、Meson 1.13.1、Ninja、Windows SDK 和 WDK 10.0.26100.3323。以下步骤从空工作目录开始，先复制本目录的 [cross.ini](cross.ini)。编译修复与视频功能分支分别维护。

```sh
git clone https://github.com/NoobMaster233/virtio-win-mesa.git mesa
git -C mesa switch --detach 336dff99a519cef82cadd32baa3df5a3bb3b3378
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

从主仓库根目录执行 `bash windows/d3d11va/samples.sh build/avc-samples`。复制 8 个 MP4、[verify.cmd](verify.cmd) 和支持 D3D11VA 的 x64 FFmpeg 到 Windows 的新测试目录。保持宿主无其他 AVC 测试任务，记下开始时间。运行 `verify.cmd`，取回 `avc-check.log`。该脚本只对自身子进程设置开关。

```sh
journalctl -u n6000-win-avc --since "$START" -o cat >host.log
python3 windows/d3d11va/check.py build/avc-samples/reference.txt avc-check.log host.log
```

手动验证可使用以下命令。在新窗口中运行，退出窗口后开关失效。

```bat
set "D3D10UMD_YTTRIUM_NV12=1"
set "D3D10UMD_YTTRIUM_AVC=1"
mpv.com --no-config --no-audio --vo=gpu --gpu-context=d3d11 --hwdec=auto --hwdec-software-fallback=no long.mp4
ffmpeg.exe -n -xerror -hwaccel d3d11va -hwaccel_output_format d3d11 -i avc.mp4 -an -vf "hwdownload,format=nv12" -c:v hevc_mf -hw_encoding 1 -b:v 4M -g 24 out.mp4
```

第二条命令依赖已安装的 HEVC 硬件 MFT。将编码器换成 `h264_mf` 并更换输出文件名可测 H.264。撤回时关闭媒体程序，停止 `n6000-win-avc.service`，恢复原驱动或丢弃实验来宾。此实验分支与上游正在审查的 [NV12 补丁](https://github.com/arehnman/virtio-win-mesa/pull/3) 分开维护。
