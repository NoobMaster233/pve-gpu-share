# Windows 系统级视频编解码

Windows 应用可通过 [Media Foundation](https://learn.microsoft.com/en-us/windows/win32/medfound/media-foundation-transforms) 找到四个以 `N6000 VA-API` 开头的硬件组件。它们分别提供 H.264、HEVC 的解码和编码。应用把数据交给 Windows 中的异步 MFT，宿主进程调用 Intel iHD，结果通过来宾专用的 TAP 返回。方案适合自己管理的可信虚拟机。

| 应用接口 | 在 Windows 10 LTSC 2021 上的结果 |
| --- | --- |
| Media Foundation，x64 和 x86 | 可选择硬件编解码。Source Reader 启用硬件组件后会选用 HEVC 硬解。H.264 默认仍优先微软解码器，测试程序只在本进程优先选择硬件组件 |
| 内存帧 | NV12。HEVC Main10 解码取高 8 位，两个编码器均输出 8 位 |
| D3D11 纹理 | 默认 BGRA。实测 x64 用户态驱动补丁另支持 NV12，可省去两次色彩转换 |
| 只接受 D3D11VA、DXVA2 或 Intel QSV 的应用 | 这条媒体路径不提供这些接口。实测 D3D11 视频设备查询返回 `E_NOINTERFACE`，解码配置为 0 |

另外提供独立的 [H.264 / HEVC D3D11VA 驱动实验](d3d11va/)。它提供 H.264、HEVC Main 和 Main10 解码配置，需额外部署配套服务和 x64 用户态驱动。仅安装本页组件时仍按上表工作。

## 构建

在 Debian 12 x86-64 上准备 `build-essential pkg-config libva-dev libdrm-dev g++-mingw-w64-x86-64-posix g++-mingw-w64-i686-posix python3 ffmpeg`。从仓库根目录执行，使用独立的 FFmpeg 源码和输出目录。

```sh
mkdir -p build
cd build
curl -fSLO https://ffmpeg.org/releases/ffmpeg-7.1.3.tar.xz
echo 'f0bf043299db9e3caacb435a712fc541fbb07df613c4b893e8b77e67baf3adbe  ffmpeg-7.1.3.tar.xz' | sha256sum -c - &&
  tar xf ffmpeg-7.1.3.tar.xz
cd ..
JOBS=2 bash windows/build.sh build/ffmpeg-7.1.3 build/win-mf
(cd build/win-mf && sha256sum -c SHA256SUMS)
```

仅提供源代码。构建出的宿主进程静态链接 FFmpeg 的库。再分发时请遵守 [FFmpeg 许可证](https://ffmpeg.org/legal.html)。

## 宿主和来宾

1. 先用 `LIBVA_DRIVER_NAME=iHD vainfo --display drm --device /dev/dri/renderD128` 核对 H.264 和 HEVC 支持。样例使用 systemd、iproute2、Python 3、libva、iHD、render 组和单独的网络命名空间。若 iHD 和依赖库放在自定义目录，请把 `Environment=LIBVA_DRIVERS_PATH=/path/to/dri` 和 `Environment=LD_LIBRARY_PATH=/path/to/lib` 加入样例的 `[Service]`，然后重新加载服务配置。播放第一段视频后，通过处理日志确认 iHD 初始化成功。
2. 在 PVE 的空目录部署，配置只接这台可信来宾的专用网卡。安装前核对路径和服务名没有占用。不要将此网卡连接到网桥或外部网络。参见[适用环境](../SECURITY.md)。

```sh
install -d -m 755 /opt/n6000-win-mf
install -m 755 build/win-mf/mf-worker windows/examples/link /opt/n6000-win-mf/
install -m 644 windows/server.py /opt/n6000-win-mf/
install -m 644 windows/examples/n6000-win-mf.service.example /etc/systemd/system/n6000-win-mf.service
systemctl daemon-reload
```

将下面两项与现有 QEMU 参数合并，保留其他设备。来宾需要 VirtIO 网卡驱动。示例 MAC、TAP 名称、链路本地地址和端口需要与 `common.h`、`server.py` 和 `examples/link` 保持一致。

```text
-netdev tap,id=n6mf,ifname=n6media,script=no,downscript=no,vhost=off
-device virtio-net-pci,netdev=n6mf,mac=02:00:00:00:42:42
```

3. 每次启动来宾后在宿主执行 `/opt/n6000-win-mf/link start`。网卡会进入服务的私有网络命名空间。Windows 网卡保留自动获取 IPv4，等待它分配 169.254 网段的地址。日志应出现 `ready`。正常关闭来宾后运行 `/opt/n6000-win-mf/link stop`。
4. 把生成的 `install.cmd`、`n6media.dll`、`n6media32.dll` 放入 Windows 的同一个受信目录。用管理员权限的 64 位命令提示符运行 `install.cmd`。脚本校验两份 DLL 并拒绝覆盖已有安装。基础模式沿用现有显卡驱动。
5. 在 Windows 运行 `caps.exe` 查看枚举。支持 MF 的 FFmpeg 可用下面的命令测试编码。看日志中的 `MFT name` 是否为相应的 N6000 编码器。输入解码由 FFmpeg 自己选择。

```bat
ffmpeg -n -loglevel verbose -i input.mp4 -pix_fmt nv12 -c:v h264_mf -hw_encoding 1 -b:v 4M -an test-avc.mp4
ffmpeg -n -loglevel verbose -i input.mp4 -pix_fmt nv12 -c:v hevc_mf -hw_encoding 1 -b:v 4M -tag:v hvc1 -an test-hevc.mp4
```

用 `journalctl -u n6000-win-mf` 核对 `frames`、`status=0` 和 `drm-engine-video` 的纳秒计数。实测公共配置安装后，32 位和 64 位各跑两种解码，另做了三个来回的转码，共 16 个编解码任务，每项都完成 48 帧并有正的视频引擎计数。

## 合成样片和基础回归

从仓库根目录运行 `bash windows/samples.sh build/clips`。把生成的 MP4、`build/win-mf` 中的 EXE 及 `windows/verify.cmd` 放到 Windows 的新测试目录。确保 PATH 中有支持 `h264_mf` 和 `hevc_mf` 的 FFmpeg，预留至少 2 GiB。使用一次性测试目录，脚本会写入同名输出文件。运行 `verify.cmd`，把日志取回，在仓库根目录核对结果。

```sh
python3 windows/check.py verified.log build/clips/reference.txt
python3 windows/speed.py speed.log
```

校验器使用实测的英文 FFmpeg 日志、24 fps 样片和 HEVC 协商的 1088 行表面。1080p HEVC 比较时裁掉底部填充行。若本机输出差异较大，先核对原始日志和帧数。

## NV12

[实验性 Yttrium 分支](https://github.com/NoobMaster233/virtio-win-mesa/commit/664715eba6be1456bd1ab1910e0227aef5e992db) 基于 `yttrium-experimental` 的 `76c095bbbd87`。使用 MinGW GCC 10.3 的测试版本还包含[两处 C11 编译修正](https://github.com/arehnman/virtio-win-mesa/pull/2)。仅在有独立恢复通道的临时 Windows 环境编译、测试匹配的 x64 用户态驱动。软件包中的 MFT 安装脚本不更换显卡驱动。

应用看到一张 [NV12 纹理](https://learn.microsoft.com/en-us/windows/win32/api/dxgiformat/ne-dxgiformat-dxgi_format)，内部用 R8 亮度平面和 RG8 色度平面实现。支持单层、单采样、非共享 2D 纹理。此路径仍会在宿主和来宾间传输帧。纹理数组、P010、受保护内容不在该补丁的范围内。[后续的 D3D11VA 实验](d3d11va/) 另行实现了解码输出数组和 H.264 视频接口。

在安装了对应实验驱动的虚拟机里，把 `nv12.exe`、`textures.exe`、`avc.mp4`、`ten.mp4` 和 `windows/compare.cmd` 放在一个新目录中。前两条命令分别测试微软软件实现和显式拆开的两张硬件纹理。环境变量仅作用于这个命令窗口及子进程。

```bat
nv12.exe warp
nv12.exe split
set "D3D10UMD_YTTRIUM_NV12=1"
nv12.exe native
compare.cmd
set "D3D10UMD_YTTRIUM_NV12="
```

检查三种分辨率的 Y、U、V、A 差异均为 0，上传、局部复制、局部更新和映射读写共 12 项通过。运行 `python3 windows/compare.py comparison.log` 统计实测速度。每条路径预热一次，每轮先将 48 帧 HEVC Main10 转成 H.264，再将 48 帧 H.264 转成 HEVC。每条路径各四轮，顺序交替平衡。时间包括进程启动、视频回传、纹理读写和文件写入。

| 720p 双向转码 | BGRA 帧/秒 | NV12 帧/秒 | 吞吐量变化 |
| --- | ---: | ---: | ---: |
| [开发版本](../results/windows-lab.txt) | 30.84 | 42.11 | +36.51% |
| [公开配置重新安装](../results/windows-public.txt) | 27.81 | 41.42 | +48.98% |

复算命令为 `python3 windows/compare.py results/windows-*.txt`。两组都是同一台 N6000 的短测，基准包含显卡驱动和整条媒体链路。对相同输入的 8 位 YUV420 解码帧逐帧对齐后，NV12 路径两个方向的平均 PSNR 分别为 47.27 和 50.46 dB。BGRA 路径分别为 34.42 和 34.93 dB。

## 撤回

先关掉媒体应用，用 64 位管理员命令提示符执行下面两条命令。两项都成功后，再移走这两份 DLL。用 `caps.exe` 核对组件已移除。若试验过用户态驱动，另行恢复原显卡驱动或直接丢弃临时虚拟机。

```bat
"%SystemRoot%\System32\regsvr32.exe" /u "%ProgramFiles%\N6000 Media\n6media.dll"
"%SystemRoot%\SysWOW64\regsvr32.exe" /u "%ProgramFiles(x86)%\N6000 Media\n6media32.dll"
```

关闭虚拟机，停止上述专用服务，撤掉单独添加的两项 QEMU 参数和服务文件，执行 `systemctl daemon-reload`。其他虚拟机与原有 3D、HDMI 配置可以保留。
