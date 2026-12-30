# PVE GPU Share · 多虚拟机共享核显

让 Windows 在玩游戏时调用 D3D11 硬解视频，同时让飞牛 OS 使用同一颗 Intel 核显转码。PVE 保留 i915 和 HDMI 的控制权。3D 渲染和视频任务由宿主驱动调度，共用核显、内存带宽和功耗预算。

实测平台为 Intel Pentium Silver N6000。移植到其他平台需要核对 Mesa、VirtIO GPU、iHD 和所需编解码格式。[Windows 共享帧实验](windows/d3d11va/shared.md)用 QEMU IVSHMEM 传递解码后的画面，4K Main10 解码到 D3D11 纹理的吞吐从 16.0 提至 40.7 帧/秒。

[看 B 站实录](https://www.bilibili.com/video/BV1KgUVz9EUi/) · [04:46 同跑测试](https://www.bilibili.com/video/BV1KgUVz9EUi/?t=286) · [搭建与验证](docs/lab.md) · [使用边界](SECURITY.md)

| 路径 | 实现 |
| --- | --- |
| Windows 图形 | Yttrium → VirtIO GPU / Venus → 宿主 Mesa 和 Intel 核显 |
| Windows 视频 | [Media Foundation 组件与实测](windows/) → 独立 TAP → 宿主 Intel iHD，支持 H.264 和 HEVC 编解码 |
| Windows 原生硬解实验 | [D3D11VA H.264 / HEVC Main / Main10](windows/d3d11va/) → Yttrium 用户态驱动 → 专用 TAP → Intel iHD，可选 IVSHMEM 共享帧 |
| 飞牛转码 | [VA-API 来宾驱动](media/driver.cpp) → VSOCK → [宿主进程](media/host.cpp) → Intel iHD |
| 本地显示 | QEMU D-Bus → [DMA-BUF 查看器](display/viewer.c) → Wayland → HDMI |

Windows 3D 使用上游驱动。可选的 [NV12 补丁](windows/#nv12) 改进了 D3D11 视频纹理读写，默认关闭。仓库提供视频桥、显示查看器、检测工具和实测数据。适合有独立管理通道的可信实验环境，需自行适配 QEMU 参数和系统服务。

## 先看结果

Windows x64 实验机用原版 FFmpeg 通过 D3D11VA 硬解了 18 段 H.264 和 HEVC 视频。1,609 帧的 NV12 或 P010 数据逐段核对 SHA-256，全部与软件解码一致。mpv 自动选中硬解。4K Main10 能正确解码，完整画面回传仍拖慢播放。编码使用 Media Foundation。[驱动补丁、验证方法和播放限制](windows/d3d11va/)

同一个游戏存档，重放同一组操作，每轮取 9 秒。下表统计 HDMI 输出相邻两次扫描之间的画面变化，包含特效和界面刷新。

| 场景 | 三轮画面变化次数 | 平均每秒 |
| --- | --- | ---: |
| Windows 单独运行 | 438、412、417 | 46.93 |
| 同时运行飞牛转码 | 384、313、394 | 40.41 |

开启转码后，画面更新频率平均下降 **13.89%**。[复算数据](results/trials.csv) 只需 Python 3.9+ 标准库。

```sh
python3 tools/verify.py
```

在 Windows 10 LTSC 2021 的另一组测试里，两个方向的 720p 转码都使用核显编解码。改用 NV12 纹理后，公开版每秒处理的帧数从 27.81 提高到 41.42。[复测方法和原始记录](windows/#nv12) 与上面的游戏测试分别统计。

## 构建

在 Debian 12 x86-64 上安装 `build-essential pkg-config libva-dev libsdl2-dev libglib2.0-dev libegl-dev libgles-dev python3`。视频桥两端及其传输测试需要 SSE4.2。

```sh
make -j2
make test
```

Windows 视频组件需[单独构建](windows/)。主项目默认只编译到 `build/`。离线测试覆盖 D-Bus 扫描参数解析、分块传输和实测数据。上机前请阅读[搭建与验证](docs/lab.md)，先分别跑通视频和图形，再测试并发。

[MIT](LICENSE) · 上游组件按各自许可分发。
