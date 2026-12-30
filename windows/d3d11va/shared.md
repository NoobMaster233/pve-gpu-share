# Windows 虚拟机的共享视频帧

FFmpeg、mpv 等应用按原来的 D3D11VA 接口提交 H.264 或 HEVC。压缩码流和完成通知继续走专用 TAP，解码后的 NV12 / P010 画面通过 [QEMU IVSHMEM](https://www.qemu.org/docs/master/system/devices/ivshmem.html) 交给 Windows。

在兼容布局上，宿主 iHD 的 VideoProc 可以将解码表面直接写进共享区。首帧与普通回读逐行比较。比较失败或布局不兼容时，宿主按行复制到同一共享区。Windows 驱动仍把两个平面上传到 D3D11 纹理。游戏的 3D 渲染、飞牛 VA-API 和 Windows MFT 编码路径保持独立。

## 同机实测

测试环境为 N6000、iHD 25.2.3、Windows 10 LTSC x64、4 vCPU、3 GiB、1280×720 无头桌面。FFmpeg 和 mpv 分别按「关、开、开、关」各跑四轮。每段 10 秒，24 fps，HEVC Main10。吞吐取两轮 480 帧除以总用时，包含启动与收尾。播放使用 854×480 窗口、无音频、禁用软件解码回退。

| 片源 | TCP 解码到纹理 | 共享区 + VideoProc | TCP 显示丢帧 | 共享后显示丢帧 |
| --- | ---: | ---: | ---: | ---: |
| 1920×1080 | 51.8 fps | 119.0 fps | 9、4 | 1、1 |
| 3840×2160 | 16.0 fps | 40.7 fps | 122、121 | 18、9 |

[逐轮数据](../../results/d3d11va-shared.json)中，4K 每帧的宿主准备和解码保持约 6.6 ms，整理输出从 18.6 降至 9.1 ms，发送从 24.5 降至 0.04 ms。来宾提交到收到完成通知从 54.6 降至 16.4 ms，另需约 5.6 ms 上传纹理。播放各轮解码器丢帧为 0，渲染和显示仍会掉帧。

18 段正确性样片共 1,609 帧，合计 5,410,229,760 字节未压缩画面，原始帧经 TCP 回传 0 字节。所有样片均核对像素 SHA-256、纹理交付、解码数与宿主视频引擎计数。1,236 帧使用 VideoProc，其余 373 帧使用 CPU 整理。另有独立的 4K 长片测试。

## 如何启用

先按[基础说明](README.md)编译并验证专用 TAP 和新版宿主进程。再使用该文固定的[来宾分支](https://github.com/NoobMaster233/virtio-win-mesa/commit/cf36dfe8babd2dd280b0530adf7bfc588c0f551e)。开关默认关闭。旧宿主无法识别新请求位，先更新宿主。

1. 使用独立、可信、可丢弃的 Windows 测试机。关机时为它准备一个独占的 128 MiB 文件。以下示例适用 QEMU 以 root 运行、视频服务有 render 附加组的 PVE 测试机。此组成员须互相信任。路径已存在时停止并检查。每次宿主重启后需要在虚拟机启动前重新准备。

```sh
set -eu
mkdir -m 0750 /dev/shm/pgs-lab
chgrp render /dev/shm/pgs-lab
(umask 077 && fallocate -l 128M /dev/shm/pgs-lab/frames)
chgrp render /dev/shm/pgs-lab/frames
chmod 0660 /dev/shm/pgs-lab/frames
```

2. 将以下两项合并进这台测试机原有的 QEMU 参数，保留已有显卡、显示和专用网卡参数。一个来宾只挂这一块 IVSHMEM。与其他程序共用设备会破坏画面数据。

```text
-object memory-backend-file,id=pgsframe,mem-path=/dev/shm/pgs-lab/frames,size=128M,share=on
-device ivshmem-plain,memdev=pgsframe
```

3. 来宾启动后安装匹配的 x64 IVSHMEM 设备驱动。实测使用 [Looking Glass B7](https://looking-glass.io/docs/B7/install/) 安装包中的签名设备驱动，设备接口见 [virtio-win 的 Public.h](https://github.com/virtio-win/kvm-guest-drivers-windows/blob/master/ivshmem/Public.h)。确认设备状态正常。仓库仅提供源码。

4. 为这台实验机专用的 `n6000-win-avc.service` 添加 systemd drop-in，重载后在基础服务就绪时启动。第一轮可省略 VideoProc 开关，只验共享传输。开启后若硬件提交或同步报错，当前会话会停止，关掉该开关再测。

```ini
[Service]
Environment=PGS_FRAME_FILE=/dev/shm/pgs-lab/frames
ReadWritePaths=/dev/shm/pgs-lab/frames
Environment=PGS_FRAME_VPP=1
```

5. 在 Windows 的同一命令提示符中运行下列命令，检查宿主日志的 `transport=ivshmem`、`raw_tcp_bytes=0` 和非零的 `shared_bytes`。核对 `vpp_frames` 可知有多少帧使用 VideoProc。

```bat
set "D3D10UMD_YTTRIUM_IVSHMEM=1"
call verify.cmd
call extended.cmd
```

按[验收步骤](README.md#验收)分开保存两段宿主日志，执行 `check.py` 时在第一个文件名前加 `--shared`。普通 TCP 回退会导致这项严格检查失败。

## 生命周期与限制

- [宿主](shared-frame.h)用 OFD 锁给每个解码器分配一个 32 MiB 槽，共四个。首帧的层号最高位请求共享。服务在首个 4 KiB 控制页写入随机值并通过套接字提议槽号，来宾比较映射内容后确认。无槽或映射不符时使用原 TCP 路径。随机值只用于核对两端映射。
- 宿主发布帧序号后发送完成通知。来宾按序号读取，完成两次纹理上传才提交下一帧。解码参考表面始终留在 iHD。所有槽都可由同一来宾内有设备权限的进程读写，参见[使用边界](../../SECURITY.md)。
- 恢复基础路径时先退出媒体程序，关闭来宾共享开关，移除服务中的共享配置并重启实验服务。需要撤掉设备时，关闭虚拟机后再移除相应 QEMU 参数。确认服务和 QEMU 都已退出后，才可删除专属临时文件。运行期间禁止截断或替换文件。

## 复现对照

使用 `extended.sh` 生成的 `movie.mp4` 和下列 4K 长片。在 Windows 将这两个 MP4、FFmpeg、mpv 和 [compare.cmd](compare.cmd) 放入同一目录。两轮之间移走 `compare.log`，分别保存对应的宿主 journal。此对照要求上述两段都完整启用 VideoProc。

```sh
ffmpeg -v error -nostdin -n -f lavfi -i 'testsrc2=s=3840x2160:r=24,format=yuv420p10le' \
  -frames:v 240 -c:v libx265 -preset veryfast \
  -x265-params 'log-level=error:pools=6:frame-threads=2:bframes=3:keyint=24' -tag:v hvc1 -movflags faststart uhdlong.mp4
```

```bat
call compare.cmd decode
ren compare.log decode.log
call compare.cmd play
ren compare.log play.log
```

```sh
python3 compare.py decode decode.log host-decode.log
python3 compare.py play play.log host-play.log
```

对照组和 4K 长片哈希使用[首个共享实现](https://github.com/NoobMaster233/virtio-win-mesa/commit/7dc33c0fce5683cdf59cf389a2d191889e13f854)。后续[多解码器改动](https://github.com/NoobMaster233/virtio-win-mesa/commit/cf36dfe8babd2dd280b0530adf7bfc588c0f551e)在同一进程中复用一次设备映射，并用独立槽交付两路图像。最终版本重跑了 18 段正确性测试和并发测试。

## 并发和回退

- 同一 FFmpeg 进程并发硬解 720p Main10 和 1080p Main。两个槽各交付 240 帧，两个像素哈希均匹配。
- 两个独立 FFmpeg 进程同时运行时，实测 IVSHMEM 驱动版本 `100.10.100.10000` 只让一个进程成功映射。另一个进程自动使用 TCP，仍走 iHD 硬解。两段像素哈希均匹配。独立进程争用映射与飞牛的 VA-API 服务相互独立。
- 锁住全部四个槽，再申请共享解码。宿主选择 TCP，32 帧 Main10 全部通过哈希检查。
- 720p HEVC 曾在 1280×768 的纹理上出现首帧差异。给等尺寸的 VideoProc 输入和输出指定相同色彩标准后，720p Main 和 Main10 的全部 336 帧均与参考图像匹配。首帧逐行校验保留。

## 三项同时运行

前台用 PPSSPP 1.15.4、Vulkan、两倍分辨率运行游戏。Windows 后台用 FFmpeg 通过 D3D11VA 硬解 1080p Main10 到纹理，输出到空设备。飞牛影视的 FFmpeg 同时用 VA-API 解码同一测试片，缩放至 1280×720 并硬编码 H.264。两边各用 24 fps、10 秒的 `movie.mp4` 连续播放两遍。

| 驱动 | 三项共同采样 | 三路计数均递增的区间 | Windows 解码 | 飞牛转码 | 游戏画面更新 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 初版共享 | 16.45 秒 | 60 / 60 | 480 帧 | 480 帧 | 47.6 次/秒 |
| 多解码器版 | 17.18 秒 | 63 / 63 | 480 帧 | 480 帧 | 51.0 次/秒 |

按 i915 DRM 客户端分别读取游戏的 render 计数、Windows 解码进程和飞牛视频进程的 video 计数，每个区间约 0.27 秒。游戏画面更新取共同区间内一个完整的 10 秒无头查看器窗口，统计 DMA-BUF 更新，未测实体 HDMI 的独立画面数。两路视频解码均为零错误，飞牛输出回读各 480 帧。以上是并发执行测试，视频引擎和内存带宽仍共享。

Windows 后台命令沿用前述 D3D11VA 与 IVSHMEM 开关。飞牛端使用已配置 VA-API 桥的 FFmpeg，先将测试片放在本机。

```bat
ffmpeg.exe -nostdin -xerror -hwaccel d3d11va -hwaccel_output_format d3d11 -re -stream_loop 1 -i movie.mp4 -an -c:v wrapped_avframe -f null -
```

```sh
ffmpeg -nostdin -n -xerror -threads 1 -filter_threads 1 -hwaccel vaapi \
  -hwaccel_device /dev/dri/renderD128 -hwaccel_output_format vaapi -re -stream_loop 1 -i movie.mp4 \
  -vf scale_vaapi=w=1280:h=720:format=nv12 -c:v h264_vaapi -g 24 -bf 0 -b:v 2000k \
  -an -frames:v 480 -f h264 test-output.h264
```
