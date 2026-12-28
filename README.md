# ESP32-S3 Wi-Fi 相机

ESP32-S3 相机固件支持 micro-ROS UDP、HTTP MJPEG 和 RTSP 三种视频模式。首次启动和恢复出厂设置后默认使用 **micro-ROS UDP**。切换模式并保存后，相机重启时会沿用所选模式。

## [leap_cam v3.0 固件下载](https://github.com/czu963889306-dev/esp32_s3_wifi_camera/releases/tag/leap_cam_v3.0)

本版移除了 WebRTC。原 WebRTC 用户升级后请在配网页重新选择视频模式。浏览器预览可选 HTTP MJPEG。默认分辨率为 640×480，JPEG 质量为 12，发布上限为 25 FPS。实际接收帧率受无线网络和 Agent 处理速度影响。

| 文件 | 烧录地址 | 使用条件 |
| --- | --- | --- |
| `leap_cam_v3.0_full.bin` | `0x0` | 全量安装。**会覆盖 Wi-Fi 和相机设置**，请先记录配置 |
| `leap_cam_v3.0_app.bin` | `0x20000` | 仅适用于分区表一致且从 `ota_0` 启动的设备。保留原设置 |
| `SHA256SUMS.txt` | 无 | 下载两份固件后，在同一目录运行 `sha256sum -c SHA256SUMS.txt` 校验 |

## 快速开始

连接相机创建的 `Maturo_CAM_<MAC>` 热点，打开 `http://192.168.1.88/`，填写目标 Wi-Fi。默认已选中 micro-ROS (UDP)，请核对运行 Agent 的电脑 IPv4 地址和 UDP 端口，然后点击「保存 Wi-Fi 和视频设置并重启」。如需浏览器预览，可在保存前选择 HTTP 视频流 (MJPEG)。相机接入路由器后，可从路由器的客户端列表或通过 `python3 scripts/test_discovery.py` 获取设备 IP。

| 视频模式 | 观看或订阅方式 | 图像格式 |
| --- | --- | --- |
| micro-ROS UDP（默认） | 启动 micro-ROS Agent，订阅 `/camera/image_raw/compressed` 或自定义话题 | 640×480 JPEG，ROS 2 `CompressedImage` |
| HTTP | 浏览器打开 `http://<设备IP>:81/` | 640×480 MJPEG |
| RTSP | 用 VLC 或 FFplay 通过 TCP 打开 `rtsp://<设备IP>:8554/stream` | 640×480 JPEG |

## 摄像头采集与恢复

设备先启动串口、Wi-Fi、I2C、配网页和 UDP 发现，再初始化摄像头。发现消息中的图传地址表示已配置的模式，摄像头自检通过后才启动对应的图传服务。

- 每次初始化并设置传感器后等待 200 ms，再检查 JPEG 帧头和帧尾。默认 VGA（640×480）、JPEG 质量 12、帧率上限 25 FPS，已保存的质量和帧率设置优先。
- 若首帧超时或无效，固件归还已取出的帧，释放本次初始化的摄像头资源，再重新初始化。前两次失败后各等待 500 ms，从第 3 次失败起每次等待 10 秒。等待时间不含驱动取帧超时（约 4 秒）。重试期间仍可配网，无需重启整机。
- 串口出现 `Camera ready on attempt N` 表示第 N 次自检成功。OV3660 重试时会重设 JPEG 模式和当前质量，检查两次写入结果。图传服务启动失败会在 5 秒后重试。
- 主任务持续采集，三种图传模式均通过一个单槽队列取图。发送忙时，新帧替换尚未发送的旧帧。已交给发送任务的帧一直保留到发送结束。队列只传递指针，4 个 80 KiB 的 JPEG 缓冲共占用 320 KiB PSRAM。
- 运行中连续两次取图超时或 JPEG 首尾标记无效，会输出 `Recovering camera`，等发送任务归还在用帧后再释放驱动、重新自检。两次驱动超时约需 8 秒。中途拿到一张有效帧就会清零连续失败计数。网络发送失败、单帧超出 ROS 上限都不会触发摄像头重置。
- 图传任务每次等帧最多约 100 ms，取不到图时仍能处理 Agent 探测和 RTSP 控制请求。HTTP MJPEG 连续 15 秒无图会释放连接，需要重新打开预览。

遇到 `NO-SOI` 时，驱动已丢弃缺少 JPEG 起始标记的帧。若自检超时，查看 `OV3660 JPEG readback` 日志。正常情况下 `3821` 的第 5 位（掩码 `0x20`）置位，`471c` 为 `0x50`，`QS` 与当前质量值一致。如果同时出现 SCCB 读写错误，先检查控制总线。寄存器符合预期但仍持续超时时，断电后检查排线、供电和图像数据引脚。

## micro-ROS 相机话题

| 项目 | 默认值 |
| --- | --- |
| 话题 | `/camera/image_raw/compressed` |
| 类型 | `sensor_msgs/msg/CompressedImage` |
| `format` | `jpeg` |
| `header.frame_id` | `camera_optical_frame` |
| Domain ID | `0` |
| 发布上限 | `25 Hz`（实际帧率取决于 Wi-Fi、JPEG 大小和 Agent 应答） |
| Agent | `192.168.31.69:8888`，可在配网页修改 |
| QoS | Reliable / Keep Last / depth 1 |

JPEG 保留传感器压缩，发送时直接借用相机帧缓冲，不在 MCU 上解码或再次压缩。
Reliable XRCE 流将大图像分片发送。UDP MTU 为 1400 字节，输入窗口 4 个槽，输出窗口 32 个槽，最小心跳间隔为 10 ms。当前节点只发布图像，若增加大消息订阅，需要重新评估输入窗口。相较原先的 8 个输入槽和 16 个输出槽，当前构建的 XRCE 会话和静态消息缓冲合计多占用 11,200 字节片内内存。

使用默认 `frame_id` 时，24,645 字节的 JPEG 分成 18 个数据包。先前的 16 槽窗口需要分成两批等待确认，32 槽窗口在无丢包且没有积压时可以一批发完。更大的窗口增加了单次发送的包数，丢包时也可能重发更多数据。Wi-Fi 保留 16 个静态发送缓冲，另启用 16 个发送缓存槽。Wi-Fi 和 lwIP 优先使用 PSRAM 分配可用的网络内存。
Humble `rmw_microxrcedds` 支持分批发送超过输出缓冲大小的帧。micro-ROS 发布前的 JPEG 大小上限由 `CONFIG_CAMERA_ROS_MAX_JPEG_BYTES` 设置，默认 64 KiB。驱动单帧缓冲由 `CONFIG_CAMERA_JPEG_MODE_FRAME_SIZE` 设置为 80 KiB。超过 64 KiB 且仍能被驱动完整接收的 JPEG 会在 ROS 发布前直接归还，计入 `oversized`。HTTP 和 RTSP 共用驱动的帧缓冲，不使用 ROS 发布上限。
与 Agent 完成时间同步后才发布图像，时间戳由摄像头采集时间换算得到。
节点名称和 XRCE client key 根据设备 MAC 生成，可让多台设备连接同一 Agent。
多相机场景还需为每台相机配置不同的话题和 frame ID。

当前发布的是压缩图像，不发布未压缩的 `sensor_msgs/msg/Image`。
未提供相机标定数据，因此不发布 `CameraInfo`，也不添加 TF。

### 断线恢复与诊断

- 开机连接 Wi-Fi 失败时仍回到配网热点。成功获得 IP 后若掉线，设备按 1、2、4、8 秒间隔重试，之后每次等待 8 秒，直到重新连接或进入配网模式。
- 成功提交重连请求后若 15 秒仍拿不到 IP，设备会断开并重试。已连接时丢失 IP 会先清除旧地址，给 DHCP 15 秒自行恢复。获得 IP 或切换到配网模式会取消待执行的重连。
- 相机每 2 秒探测一次 Agent，单次超时为 200 ms。Agent 探测、发布确认和时间同步分别统计连续失败次数。任一项连续失败 3 次会重建会话。时间未同步时暂停发布。
- 如果图像分片写入中断或无法确认序列化完成，相机立即重建会话，避免下一帧接在未完成的分片后。连接 Agent 的重试间隔同样从 1 秒递增至 8 秒，成功发布后重置。

启动时，检查 USB 串口的 `XRCE mtu=1400 history_in=4 history_out=32`，确认正在使用新的传输配置。

在 USB 串口对照两组日志。主任务约每 10 秒输出一次 `APP_CAMERA`，其中 `capture_fps` 和 `captured` 是本周期取得的有效 JPEG 帧率和帧数，`replaced` 是被新帧替换的待发送帧数，`recoveries` 是累计运行时恢复次数。图传客户端未连接、Agent 不在线或发布上限低于采集帧率时，`replaced` 增长属于正常现象。

`ROS_CAMERA` 正常运行时约每 5 秒输出一次，重连等待期间间隔可能更长。25 FPS 对应每帧 40 ms。若 `capture_fps` 稳定且 `publish_avg_ms` 已超过 40 ms，优先检查 Wi-Fi 和 Agent 应答。若 `capture_fps` 同时下降或出现 `Capture timeout`，请结合传感器日志排查。

| 字段 | 含义 |
| --- | --- |
| `rssi` | Wi-Fi 信号强度（dBm），0 表示暂不可用 |
| `fps`、`jpeg_avg_B` | 本统计周期成功发布的帧率和平均 JPEG 字节数 |
| `publish_p95_ms` | 本周期所有发布尝试的耗时第 95 百分位，单位毫秒 |
| `get_avg_ms`、`age_avg_ms` | 本周期成功发布帧的平均取帧等待时间，以及取到时距相机时间戳的平均时间 |
| `publish_avg_ms`、`tail_avg_ms` | 成功发布的平均总耗时，以及其中序列化完成至发布返回的平均耗时。先前的分片也可能已经等待过确认 |
| `over_budget` | 本周期成功发布中耗时超过一帧周期的次数 |
| `dropped`、`oversized` | 累计取帧等待超时、连接或同步丢失、超限等导致的跳过次数，以及其中的超大帧次数。一次驱动超时可能对应多次等待超时 |
| `publish_fail`、`incomplete` | 累计发布失败次数及其中未确认整帧序列化完成的次数 |
| `ping_fail`、`sync_fail` | 累计 Agent 探测失败次数（含连接前）和时间同步失败次数 |
| `wifi_disconnect`、`reconnect` | 获得 IP 后累计断线次数和首次建立会话后成功重建的次数 |
| `internal_B`、`min_internal_B`、`largest_internal_B` | 可按字节访问的片内堆当前空闲量、历史最低空闲量、当前最大的连续空闲块，单位字节 |

比较不同版本时，固定场景和 Agent，观察至少 60 秒的 `fps`、`publish_avg_ms`、`publish_p95_ms` 和 `over_budget`。一帧由两批改成一批之后，全部数据可能都在序列化完成后才发出，单独比较 `tail_avg_ms` 会产生误判。结合接收端的 `ros2 topic hz` 与 JPEG 解码结果确认有效帧率。

## 编译与烧录

使用 ESP-IDF 5.5.3、ESP32-S3，当前 `sdkconfig` 配置 4 MiB Flash 和 PSRAM。
micro-ROS 组件已放在 `components/micro_ros_espidf_component/`，来源版本见该目录的 `UPSTREAM`。
初次编译需要联网拉取 micro-ROS / ROS 2 Humble 源码，并需要 `colcon`、`vcstool` 和 ROS Python 构建依赖。
可在已安装 ROS 2 Humble 的 Ubuntu 22.04 环境构建，ESP-IDF Python 环境同样需要这些依赖。
上游构建说明：https://github.com/micro-ROS/micro_ros_espidf_component/tree/humble

```bash
. /path/to/esp-idf/export.sh
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

本工程的 `build/merged-binary.bin` 从 `0x0` 写入，会覆盖 NVS 中的 Wi-Fi 和相机设置。如需保留设置，且设备使用本工程分区表并从 `ota_0` 启动，可将 `build/gc0308_http_stream.bin` 单独写入 `0x20000`。只写应用不会切换当前 OTA 启动分区。

`idf.py menuconfig` → `ROS 2 camera` 可设置编译默认值；串口保存的配置优先。
网页保存的 Agent 地址/端口与串口使用同一配置存储，保存后重启生效。
旧版 `ros_camera` NVS 的 Agent 地址会自动迁移；已有配置不会被编译默认值覆盖。
`app-colcon.meta` 控制 micro-ROS 传输与实体数量；修改后会自动重建 micro-ROS 静态库。

## 网页切换与恢复出厂设置

打开配置页 `http://<设备IP>/`（端口 80），在“视频模式”中选择 **micro-ROS (UDP)**、**HTTP 视频流 (MJPEG)** 或 **RTSP**。在相机热点下填写目标 Wi-Fi 后，点击“保存 Wi-Fi 和视频设置并重启”。相机已入网时，点击“保存视频设置并重启”可沿用原 Wi-Fi。选中 micro-ROS (UDP) 时，可编辑 Agent IPv4 地址、UDP 端口和 ROS 2 图像话题。切到其他模式会隐藏这些设置，并保留上次保存的值。选中 RTSP 时，网页显示带当前设备 IP 的 RTSP 播放地址，可复制到 VLC 或 FFplay 使用 TCP 播放。HTTP 视频流模式生效后，点击“观看 HTTP 视频流”即可打开 `http://<设备IP>:81/`。

图像话题支持绝对名（如 `/front_camera/image/compressed`）和相对名（如 `image/compressed`，会加上节点 namespace）。最多 95 个 ASCII 字符，各段用单个 `/` 分隔，每段以英文字母或下划线开头，后续可含英文字母、数字或下划线。网页和固件均校验格式。保存重启后，在电脑上订阅新的话题名。

设备运行时，连续按住 **BOOT（GPIO0）至少 3 秒**，再松开。相机会清除已保存的 Wi-Fi、视频和 ROS 参数并自动重启。重启后默认使用 micro-ROS UDP。连接 `Maturo_CAM_<MAC>` 热点，访问 `http://192.168.1.88/` 重新配网并设置 Agent 地址。

## 配网与接入 ROS 2

1. 设备优先连接已保存的 Wi-Fi；未配置或连接失败时创建 `Maturo_CAM_<MAC>` 无密码热点。
2. 连接热点，打开 `http://192.168.1.88/`。
3. 填写目标 Wi-Fi 名称和密码，选择 micro-ROS (UDP)，填写电脑的局域网 IPv4、Agent 端口和 ROS 2 图像话题，点击“保存 Wi-Fi 和视频设置并重启”。电脑需允许接收该 UDP 端口（默认 8888）。
4. 相机重启后，将电脑接入同一网络，通过路由器设备列表、设备发现或串口 `wifi get` 查询相机的新 IP，打开 `http://<设备IP>/` 核对模式。如果相机恢复热点，重新连接相机热点并打开 `http://192.168.1.88/` 修改配置。
5. 在电脑运行 Humble Agent：

```bash
source /opt/ros/humble/setup.bash
export ROS_DOMAIN_ID=0
ros2 run micro_ros_agent micro_ros_agent udp4 --port 8888
```

如果未安装 Agent，可在 Linux 使用 Docker：

```bash
docker run --rm -it --net=host -e ROS_DOMAIN_ID=0 \
  microros/micro-ros-agent:humble udp4 --port 8888
```

另开终端验证（同样 source ROS 并设置对应的 `ROS_DOMAIN_ID`）：

```bash
ros2 topic info /camera/image_raw/compressed -v
ros2 topic hz /camera/image_raw/compressed
python3 scripts/test_ros_camera.py --frames 10 --timeout 20
# 可选：安装 python3-opencv 后验证 JPEG 可解码
python3 scripts/test_ros_camera.py --decode
```

图像查看器需选择 compressed 传输，例如安装 `rqt_image_view` 和 `compressed_image_transport` 后：

```bash
ros2 run rqt_image_view rqt_image_view
```

## 串口参数与模式切换

相机的串口配置入口是板载 **USB Serial/JTAG 调试口**（Linux 通常为 `/dev/ttyACM0`）。连接后按行发送 `camera` 或 `wifi` 命令，支持 CR、LF 和 CRLF。启动完成后发送 `camera get`，可查看 `ACTIVE`、`PENDING` 和 `SAVED` 三组配置。GPIO43/44 的 UART0 配置入口已移除。

字符串包含空格时加双引号，含反斜杠时写成两个反斜杠。

```text
camera get
camera set mode microros
camera set fps 25
camera set quality 12
camera save
camera reboot
```

`camera get` 输出 `ACTIVE`（运行配置）、`PENDING`（串口待保存配置）和 `SAVED`（下次启动配置）。
`camera set` 暂存修改，`camera save` 校验并原子保存整个视频配置，`camera reboot` 应用；
重启不会自动保存。`camera reload` 丢弃串口暂存修改，重新读取已保存配置。
如果网页修改过 Agent 地址，在串口继续编辑前执行 `camera reload`，避免旧暂存值覆盖网页修改。

| 参数 | 有效值 / 默认值 |
| --- | --- |
| `mode` | `microros`（默认，UDP）、`http`（MJPEG）、`rtsp` |
| `fps` | 1–30，默认 25，是发布上限 |
| `quality` | 0–63，默认 12；数值越小 JPEG 质量越高，带宽越大 |
| `agent_ip` | IPv4，默认 `192.168.31.69` |
| `agent_port` | 1–65535，默认 8888 |
| `domain_id` | 0–232，默认 0 |
| `topic` | 相对或绝对 ROS 话题名，默认 `/camera/image_raw/compressed` |
| `namespace` | 默认空字符串；非空值以 `/` 开头；也可用 `ros_namespace` 参数名 |
| `frame_id` | 字母、数字、下划线或 `/`，默认 `camera_optical_frame` |

读取网络状态与设置 Wi-Fi：

```text
wifi get
wifi set "Your WiFi" "YourPassword"
camera reboot
```

`wifi set` 成功后立即保存 Wi-Fi，重启应用；不会读取或打印保存的密码。
输入的密码仍会被串口终端回显，请妥善管理终端日志。

### RTSP 模式

```text
camera set mode rtsp
camera save
camera reboot
```

播放地址 `rtsp://<设备IP>:8554/stream`，使用 **JPEG/RTP over TCP、单客户端**。
不支持 H.264/H.265、音频、UDP RTP、多客户端或身份认证。
支持 OPTIONS、DESCRIBE、SETUP、PLAY、PAUSE、GET_PARAMETER、TEARDOWN；
客户端需使用 RTSP keepalive 或 RTCP，在 60 秒内保持会话活跃。

```bash
ffplay -rtsp_transport tcp rtsp://<设备IP>:8554/stream
# VLC 启用 RTP over RTSP (TCP)
vlc --rtsp-tcp rtsp://<设备IP>:8554/stream
```

### HTTP 模式

```text
camera set mode http
camera save
camera reboot
```

浏览器访问 `http://<设备IP>:81/` 获取 MJPEG，单客户端。
HTTP 模式也使用已保存的 fps 和 quality。

### micro-ROS 模式

```text
camera set mode microros
camera set agent_ip 192.168.31.69
camera set agent_port 8888
camera set domain_id 0
camera save
camera reboot
```

上位机运行 Agent，按前文 ROS 2 接入步骤订阅话题。

### 自定义 Agent 端口、话题和 namespace

```text
camera set agent_port 9999
camera set namespace /robot1
camera set topic camera/image_raw/compressed
camera get
camera save
camera reboot
```

此配置创建 `/robot1` 下的相机节点，发布 `/robot1/camera/image_raw/compressed`。
电脑上 Agent 使用相同端口：`ros2 run micro_ros_agent micro_ros_agent udp4 --port 9999`。
`camera get` 同时显示配置话题 `topic` 和最终完整话题 `resolved_topic`。

相对话题（开头没有 `/`）会附加 namespace；绝对话题（以 `/` 开头）不附加 namespace。
因此只修改 namespace、保留默认绝对话题时，话题仍为 `/camera/image_raw/compressed`，节点 namespace 会改变。
执行 `camera set namespace ""` 清空 namespace（默认值）；`/` 也表示根 namespace。namespace 不会自动改变 `frame_id` 或 Domain ID。
旧版 NVS 视频配置会保留所有原参数，并补上默认空 namespace，无需清空配置。

## 配网与设备发现

- 三种模式均保留 80 端口配网页、UDP 发现和 I2C 功能。lwIP 允许 16 个套接字，配网页最多 4 个连接，HTTP 视频流最多 1 个连接。
- UDP 33333 收到校验通过的新地面站心跳后立即向其单播设备信息，随后约每秒更新一次。5 秒没有收到心跳或 Wi-Fi 断开后，设备重新有 IP 时恢复广播。
- `/handshake`、`/api/handshake` 返回 `video_mode`、`stream_url` 和 ROS 配置。
  HTTP 模式返回 HTTP URL，RTSP 模式返回 RTSP URL，micro-ROS 模式的 URL 为空。
- 相邻发现包间隔一个 FreeRTOS tick（当前配置约 10 ms）。遇到 `ENOMEM` 或 `ENOBUFS` 时等待一个 tick 再试一次。仍发送失败则结束本轮，下轮从心跳恢复。异常日志最多每 10 秒一条，`retries` 和 `skipped_rounds` 分别统计累计补发尝试和未完成的公告轮数。
- `UDP_DISCOVERY` 报 `errno=12` 表示发送遇到 `ENOMEM`，可能是发送缓冲临时用尽。结合片内堆指标观察，不能单凭这条日志判断内存泄漏或 ROS 会话断开。参见 [ESP-IDF 的 UDP 发送说明](https://docs.espressif.com/projects/esp-idf/en/v5.5.3/esp32s3/api-guides/lwip.html)。
- UDP `IMAGE_TRANSPORT` 为 `microros`、`http` 或 `rtsp`；只有 HTTP 模式的 `STREAM_PORT` 为 81，其余为 0；RTSP 另报 `RTSP_PORT:8554`。
- `python3 scripts/test_discovery.py` 检查发现与握手；`--stream` 仅测试 HTTP 模式。
- 旧 `CAMERA_HTTP_PREVIEW` 编译选项已移除，使用网页或串口选择视频模式。

## 验证

```bash
python3 -m unittest discover -s tests -v
```

采集测试模拟传感器探测失败、配置失败、无效 JPEG 和连续超时，验证启动退避、旧帧替换、发送过程中发生故障及三种图传模式的恢复。
慢速发送测试用 4 个模拟缓冲循环采集 10,000 帧，发送端每 80 ms 取一帧，检查帧的替换及归还次数。
网络测试覆盖 DHCP 超时、断线后快速恢复、切换 AP、发现目标过期、发送缓存不足、HTTP 发送中断和客户端超时。
micro-ROS 主机测试使用模拟时钟和相机帧，验证帧率设置、连续超时、分片中断、断线重连及超大帧丢弃。无需连接 Agent。
`test_xrce_fragments.py` 复用本地固件构建生成的 CompressedImage 编解码器和 XRCE 源码，对比 16 和 32 槽下的分片数量、确认批次和重组数据。测试使用模拟确认，不测量实际无线吞吐。缺少构建产物时会跳过，请先执行 `idf.py build`。
RTSP 主机测试需要系统 C 编译器、FFmpeg、Python OpenCV 和 NumPy，使用本地 18554 端口。
测试直接编译固件 RTSP 代码，用模拟相机帧验证请求拆包、UDP 拒绝及 FFmpeg 解码，并启用 AddressSanitizer/UBSan。
主机测试不代替摄像头硬件和 Wi-Fi 实机测试；固件编译完成后仍需验证串口保存/重启、三种模式切换及实际帧率。

## 工程结构

| 位置 | 职责 |
| --- | --- |
| `main/app_main.c`、`main/app_runtime.c` | ESP-IDF 入口、启动顺序及视频服务选择 |
| `main/config/` | `board_config.h` 集中管理摄像头、BOOT、LED 和 I2C 引脚。 `device_config.c` 管理 NVS 参数与 ROS 名称校验 |
| `main/platform/` | 摄像头自检、最新帧交接与故障恢复、BOOT 长按与指示灯 |
| `main/network/` | Wi-Fi、UDP 设备发现、供网页和 I2C 查询的播放地址 |
| `main/tasks/io/` | 板载 USB 调试口配置命令、I2C 从机通信 |
| `main/tasks/network/provision/` | 配网页模板、表单和握手接口、配网热点 DNS |
| `main/tasks/network/http/`、`rtsp/` | MJPEG 服务、RTSP/RTP 打包 |
| `main/tasks/network/microros/` | ROS 2 图像发布、时间同步与 Agent 重连 |

- `components/micro_ros_espidf_component/`：Humble micro-ROS 构建组件及许可证
- `managed_components/`：ESP-IDF 管理的摄像头和 JPEG 组件
- `scripts/test_ros_camera.py`：ROS 2 图像接收验证工具
- `partitions.csv` / `sdkconfig`：分区及 ESP-IDF 配置

