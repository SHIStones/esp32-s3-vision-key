# SerialLink 摄像头模块 — ESP32-S3 + OV2640 图像采集

本目录是「SerialLink 主板」的摄像头固件工程：用 **ESP32-S3-WROOM-1-N16R8** 通过 8bit DVP
接口驱动 **OV2640**，采集 YUV422 后在片上编码成 JPEG，通过 Wi-Fi（STA 连家里路由器）+
HTTP 输出 MJPEG 视频流与单张快照。

两个子工程、各自产物、根目录只放文档——照这个结构找东西就行：

```
esp32-s3-vision-key/
├─ 使用说明.md                        ← 先看这个：怎么编译、怎么烧写、怎么运行
├─ README.md                          本文件（技术细节 / 协议 / 实测数据）
├─ LICENSE                            MIT
│
├─ docs/                             资料（不含代码）
│  ├─ hardware/                      硬件资料
│  │  ├─ SCH_Schematic1_2026-12-05.pdf          原理图（2 页）
│  │  ├─ BOM_Board1_Schematic1_2026-12-05.xlsx  物料清单
│  │  └─ OV2640 摄像头引脚定义.png               摄像头 24pin 定义
│  └─ images/                        实拍样张
│     ├─ snapshot_final.jpg          成品画质（640×480）
│     └─ snapshot_fixed.jpg          调试中期对比（320×240）
│
├─ esp32-firmware/                   【ESP32 固件】ESP-IDF v6.1 工程
│  ├─ CMakeLists.txt
│  ├─ sdkconfig.defaults
│  ├─ build.ps1                      一键编译/烧写（build / flash / monitor / clean）
│  ├─ main/
│  │  ├─ Kconfig.projbuild           路由器账号 / 分辨率 / 帧率 / JPEG 质量 / 指示灯 GPIO
│  │  ├─ camera_pins.h               摄像头 <-> GPIO 连接表
│  │  ├─ camera.c / .h               OV2640 + DVP 采集 + 片上 JPEG 编码
│  │  ├─ stream_server.c / .h        Wi-Fi(STA/AP) + HTTP + /api/*
│  │  ├─ detect_task.cpp             人脸 / 人体检测 + BLE HID 触发
│  │  ├─ status_led.c / .h           IO5 状态灯、IO6 触发灯
│  │  └─ log_ring.c / .h             网络日志环形缓冲
│  └─ build/                         ← 编译产物（固件 bin / elf / map 都在这里）
│     └─ serialink_camera.bin        可烧写固件
│
├─ desktop-software/                 【上位机 VisionHookTool】Qt 5.15 / MSVC 工程
│  ├─ VisionHookTool.pro             qmake 工程（版本号唯一来源）
│  ├─ build.bat                      本机 release 编译（自动探测 VS + Qt）
│  ├─ package.ps1                    绿色免安装包（windeployqt + VC 运行库 + zip）
│  ├─ assets/                        图标与生成脚本
│  ├─ src/                           MainWindow / SerialWorker / SettingsRepository
│  ├─ build/                         ← 编译产物
│  │  └─ bin/VisionHookTool.exe      可运行程序（需 Qt 环境）
│  └─ dist/                          ← 打包产物（双击即用）
│     ├─ VisionHookTool/             自包含绿色目录
│     └─ VisionHookTool-<ver>-win-x64.zip
│
├─ tools/                            局域网抓图 / 推流自检脚本（Python）
└─ （本地 logs/、backup/ 不入库，见 .gitignore）
```

## 一、硬件连接（来自原理图 P1 + BOM）

| 摄像头 24pin | 功能 | 原理图网络 | ESP32-S3 GPIO |
|---|---|---|---|
| 03 | SIO-D (SDA) | I2C1_SDA | **IO8** |
| 05 | SIO-C (SCL) | I2C1_SCL | **IO9** |
| 13 | MCLK (XCLK) | DCMI_CLK | **IO40** |
| 17 | PCLK | DCMI_PCLK | **IO11** |
| 07 | VSYNC | DCMI_VSYNC | **IO21** |
| 09 | HREF | DCMI_HSYNC | **IO38** |
| 19 | Y2 → D0 | DCMI_D0 | **IO13** |
| 21 | Y3 → D1 | DCMI_D1 | **IO47** |
| 22 | Y4 → D2 | DCMI_D2 | **IO14** |
| 20 | Y5 → D3 | DCMI_D3 | **IO3** |
| 18 | Y6 → D4 | DCMI_D4 | **IO12** |
| 16 | Y7 → D5 | DCMI_D5 | **IO42** |
| 14 | Y8 → D6 | DCMI_D6 | **IO41** |
| 12 | Y9 → D7 | DCMI_D7 | **IO39** |
| 06 | RESET | 5.1k 上拉 2V8 | 不接 GPIO（固定不复位） |
| 08 | PWDN | 10k 下拉 GND | 不接 GPIO（固定工作） |
| 04/11 | AVDD / DOVDD | 2V8 | U8 ME6211C28M5G-N |
| 10 | DVDD | 1V5 | U9 ME6211C15M5G-N |

引脚对应关系是用 PyMuPDF 从原理图 PDF 里按 `DCMI_*` ↔ `IOxx` 文字坐标逐行配对核实的
（I2C 侧还经过真机 SCCB 通信验证），不是靠肉眼估的。

几个必须知道的硬件结论：

1. **USB-C 只供电不通信**：原理图上 Type-C 的 D+/D- 未连接，只有 CC 电阻 5.1k。
   所以不能走 USB CDC 传图，图像只能通过 Wi-Fi（或 UART0）输出；
2. **RESET / PWDN 没有接 GPIO**，代码里传 `-1`，不要试图用 GPIO 复位传感器；
3. **XCLK 只能由 LCD_CAM 输出**（OV2640 驱动里 `OV2640_ENABLE_OUT_CLOCK` 是空宏），
   因此初始化顺序必须是「先建 DVP 控制器出时钟 → 再 SCCB 探测」，否则读不到传感器 ID；
4. UART0 的 IO17/IO18 经 0Ω 接到板载 SP3232/SP3485，烧写/看日志要用这个串口链路。

## 二、软件设计

### 2.1 为什么不用 OV2640 的硬件 JPEG

IDF 6.1 的 `esp_driver_cam` DVP 控制器只在 **DMA 缓冲填满** 或 **VSYNC 触发 EOF** 时结束一帧。
本板实测：OV2640 切到硬件 JPEG 后 VSYNC 侧 EOF 不再产生，而 JPEG 帧长又是变长的，于是整块
307200 字节缓冲要 **5 秒**才填满、拿不到正常帧（`received_size` 恒等于满缓冲）。
同一块板子切到 **YUV422** 后每帧严格 614400 字节、**6.25fps** 一帧、零丢帧，说明 DVP 时基与
引脚完全正常。所以最终方案是：

```
OV2640 --8bit DVP YUV422(YUYV)--> LCD_CAM --GDMA--> YUV 帧缓存(PSRAM)
      --> esp_new_jpeg 编码(≈125ms/帧) --> JPEG 帧缓存 --> MJPEG / 快照
```

对外仍然是标准 JPEG，接口语义不变，代价是 CPU 编码（VGA 实测 6.3fps）。

### 2.2 采集层 `camera.c`

* SCCB：硬件 I2C0，100kHz；
* DVP：IDF 原生 `esp_driver_cam`（`esp_cam_new_dvp_ctlr`），8bit，PCLK/VSYNC/HREF 由传感器给出，
  XCLK 20MHz 由 ESP32-S3 输出，`dma_burst_size=64`、`bk_buffer_dis=1`；
* 传感器驱动：官方 managed component `espressif/esp_cam_sensor`（2.7.0），自动探测 OV2640；
* 3 块 DMA 帧缓存轮转 + 1 块 YUV 拷贝缓冲 + 2 块 JPEG 缓冲（工作区 + 发布区），互斥量保护发布；
* 编码：`espressif/esp_new_jpeg`，输入 `YUV422`（YCbYCr），4:2:2 采样，质量默认 60；
* 画面 180° 翻转（`CONFIG_CAM_FLIP_180`，本板摄像头模组是倒装的）；
* 分辨率 QVGA / VGA 由 menuconfig 选择（默认 VGA 640×480）。

### 2.3 服务层 `stream_server.c`

* **默认 STA**：连 menuconfig 里配置的路由器（`CAM_STA_SSID` / `CAM_STA_PASSWORD`，克隆后需自行填写），DHCP 拿到 IP 后
  在串口打印 `板子 IP: 192.168.1.142`，局域网内直接用这个 IP 访问；
* **回落 AP**：20 秒内拿不到 IP 就自己开热点 `SerialLink-CAM` / `12345678` / 192.168.4.1，
  保证换环境也能连上；
* mDNS：`http://esp32cam.local/`；
* `GET /` 预览网页（自动播放 MJPEG + 状态轮询）；
* `GET /stream` `multipart/x-mixed-replace` 连续 JPEG；
* `GET /snapshot` 单张 JPEG；
* `GET /api/info` JSON：分辨率、Wi-Fi 模式、IP、累计帧数、丢弃数、实测 fps、最近帧长、剩余内存。

### 2.4 并发与稳定性（踩过的坑，已修）

| 问题现象 | 原因 | 处理 |
|---|---|---|
| 推流几秒后板子彻底不响应，串口每 5 秒刷 `task_wdt: IDLE0/IDLE1` | ① HTTP 服务器只有一个任务，`/stream` 在 handler 里死循环把任务占死；② 编码任务和 Wi-Fi 抢同一个 CPU 核，空闲任务喂不上看门狗 | ① `/stream` 改用 `httpd_req_async_handler_begin()` 把 socket 交给独立任务；② 编码任务挪到 CPU 1、优先级降到 5，每帧编码后 `vTaskDelay(1)` 让出时间片 |
| 一个客户端断开后新客户端收到 503，或要等十几秒才能重连 | 旧推流任务要等发送超时才退出 | 引入"推流代号"：新客户端接入即递增代号，旧任务下一轮发现代号变了就自己退出，立刻可以重连 |
| 有客户端在推流时 `/snapshot`、`/api/info` 全部超时 | 同上，单任务被流占死 | 异步推流后两个接口与推流并行工作，实测推流中连续 6 次快照 + 6 次状态全部成功 |
| 网络发送期间采集帧率掉、丢帧涨 | 发送时一直持有采集锁 | 取到帧先 `memcpy` 到 PSRAM 发送缓冲，**立即放锁**再发 |
| 浏览器留下的半死连接占满 socket | keep-alive + 默认 7 个 socket | `keep_alive_enable=false`、`max_open_sockets=4`、`lru_purge_enable=true`、收发超时 5s |

压测记录（真机）：45 秒连续推流 + 期间反复快照/状态查询，串口**零**看门狗、零重启，帧率
稳定 6.3fps；暴力断开（发完请求立刻 close）连做 3 次，板子每次都能正常响应。

### 2.5 自检 `main.c`

上电抓 5 帧并逐帧校验 `FF D8 … FF D9`，打印实测帧率；一帧都拿不到会明确提示查排线/供电。

## 三、编译

需要本机 ESP-IDF v6.1（`D:\Espressif`）。工程里附带的 `build.ps1` 会自动找到 IDF 与它自己的
Python 虚拟环境（不依赖系统的 `export.ps1`，后者在 v6.1 里会找错 venv 目录）：

```powershell
cd firmware
.\build.ps1 build          # 编译
.\build.ps1 flash -Port COM3      # 烧写
.\build.ps1 monitor -Port COM3    # 看日志
.\build.ps1 size           # 查看固件占用
.\build.ps1 menuconfig     # 改 Wi-Fi 账号密码 / 分辨率 / JPEG 质量
.\build.ps1 fullclean      # 彻底清理
```

产物：`firmware\build\bootloader\bootloader.bin`、`firmware\build\partition_table\*.bin`、
`firmware\build\serialink_camera.bin`（约 966KB，16MB flash 单 app 分区剩余 37%）。

> `build.ps1` 选 IDF 的顺序：`-IdfPath` 参数 → `IDF_PATH` 环境变量 → `<IDF_ROOT>\frameworks\esp-idf-v*`
> 里版本号最大的那个 → `esp_idf.json` 里登记的默认项。所以同一台机器同时装了 IDF 5.5 和 6.1 也不会挑错
> （本工程用的是 IDF 6.x 的 DVP 驱动 API，5.5 编不过）。`IDF_ROOT` 默认 `D:\Espressif`。

## 四、烧写与运行

本机 `COM3` 是板载 **USB-Serial/JTAG**（`VID_303A&PID_1001`），可直接烧写：

```powershell
.\build.ps1 flash -Port COM3
```

若手上的板子 USB-C 确实只供电，则改用 UART0：USB-TTL 接原理图 UART0 的 TX/RX/GND
（SP3232 的 3.3V TTL 侧），再 `.\build.ps1 flash-monitor -Port COMx`。

运行后串口日志依次打印：flash/PSRAM 型号 → 引脚表 → 传感器 PID → 支持的格式 →
自检结果 → `板子 IP: x.x.x.x` → 每 10s 一次的采集统计。

> **原固件备份**：开发时曾把板子原来的 SerialLink 固件整片备份到本地
> `backup/com3_flash_backup_16MB.bin`（该目录不入库）。要恢复本地备份：
>
> ```powershell
> python -m esptool --chip esp32s3 -p COM3 -b 921600 write_flash 0x0 backup\com3_flash_backup_16MB.bin
> ```

## 五、取图

板子和电脑/手机连在同一个路由器下，直接访问板子 IP：

1. 浏览器打开 `http://192.168.1.142/`（以串口打印的 IP 为准），或用 `http://esp32cam.local/`；
2. 页面可直接看实时画面，并点「抓拍一张」「状态」；
3. 脚本方式：

```powershell
python tools\snapshot.py shot.jpg --base http://192.168.1.142
python tools\mjpeg_client.py --base http://192.168.1.142 --every 30 --max 10
```

### 不接硬件也能验证工具链

```powershell
python tools\selftest.py          # 自动起 mock 服务, 校验 /api/info、/snapshot、/stream
```

## 六、实测数据（2026-12-05，COM3 真机）

> 当前配置：QVGA 320×240 / YUV422 YUYV / XCLK 20MHz / JPEG 质量 60 / 条带抑制开。

| 项目 | 结果 |
|---|---|
| 芯片 / flash / PSRAM | ESP32-S3 QFN56 rev0.2，16MB flash，8MB octal PSRAM @80MHz |
| 传感器探测 | OV2640，PID=0x2642，SCCB 地址 0x30 |
| 采集格式 | YUV422 YUYV 320×240，每帧 153600 字节，传感器档位 25fps |
| 上电自检 | 5/5 帧有效（SOI/EOI 正确） |
| 编码耗时 | ≈17~20ms/帧（QVGA，质量 60），单帧 4.5~6.5KB |
| 条带抑制耗时 | ≈8ms/帧（逐行偏置校正，PSRAM 32 位读写） |
| 持续帧率（空闲） | **25.0~25.4fps，丢帧 0** |
| 天花板验证 | 关掉编码与条带抑制只做纯采集，同样 25.4fps → **25fps 是传感器该档位上限，不是我们的瓶颈** |
| MJPEG 实测 | 稳态 **21.9fps / 约 270KB/s**（修掉"每帧多睡一个帧周期"和 3 次 chunk 发送后，从 11.7fps 翻倍） |
| 推流中并发快照/状态 | 6/6 成功；暴力断连 3/3 后仍正常响应，无看门狗、无重启 |
| 色平衡 | 白平衡正常，无紫/绿偏色 |
| 网络 | STA 模式，DHCP `192.168.1.142`，mDNS `esp32cam.local` 可解析 |

### 6.1 横向细条纹：根因与解法

现象：画面全幅密集等间距细横条纹，帧间位置/强度随机，暗处（高增益）最明显。

排查结论（三条独立证据）：

1. **传感器内部彩条干净** —— `/api/testpat?v=1` 走 OV2640 的 COM7 彩条（数字注入），逐行几乎完全一致
   → 数字采集通路（DVP + GDMA + PSRAM 缓冲 + 锁相）没问题。
2. **同帧 raw 与 JPEG 的行残差比恒为 1.00** —— `/api/pair` 返回同一帧的未处理 YUV 与成品 JPEG，
   两者逐行残差一致 → 编码器忠实，条纹在采集侧就存在。
3. **帧间相关系数≈0，条纹周期在帧间漂移（2~8 行）** → 随机、与行时基不同步，
   属于**模拟域逐行偏置波动**（暗光下 AGC 高增益把行噪声放大）。

解法 `row_fix_yuyv()`（`camera.c`）：逐行**加法偏置**校正，两遍不必——单遍即可。

- 逐行求 Y 均值 → 用 ±32 行的滑动平均作为"该行应有亮度" → 差值限幅 ±96 后加到该行每个 Y 上；
- 只动 Y、**不动色度**（缩放色度会放大彩色噪声，实测会出现蓝/黄彩条）；
- 按 32 位字读写（一个 uint32 = `Y0 Cb Y1 Cr`），一次处理两个像素，避不开 PSRAM 带宽也能压到 8ms。

效果（`/api/pair` 同帧，65 行滑窗判据，数字越小越干净，<8 视为干净）：

| 状态 | 行残差中位数 | 最差帧 |
|---|---|---|
| 抑制关 | 32.7 | 36.9 |
| 抑制开 | **6.6** | 9.7 |

运行时可开关：`/api/rowfix?v=1|0`。

### 6.2 帧率：为什么是 25fps，以及怎么提上去的

- OV2640 在 `esp_cam_sensor` 里 QVGA 的 **YUV422 档只有 25fps 一个档位**（VGA 只有 6fps）。
  纯采集实测 25.4fps，说明这是硬件上限；想再高只能换传感器自带的 **JPEG 320×240@50fps** 档，
  但 IDF 6.1 的 DVP 驱动靠"缓冲填满 / VSYNC 产生 EOF"结束一帧，变长 JPEG 帧会等不到 EOF
  （实测 26~35s 内 0 帧），所以这条路要改驱动，暂不采用。
- 真正落地的帧率提升，是把我们自己的流水线开销压下去：
  1. 条带抑制从"两遍 × 逐字节 stride-2"改成"单遍 × 32 位字读写"，从 17.4ms → **8ms**（帧率 22.2 → 25.0）；
  2. `/stream` 每帧后多余的 `vTaskDelay(40ms)` 去掉（`camera_acquire` 本身就在等下一帧），
     并把"边界头 + JPEG + CRLF"三次 chunk 合并成**一次 send**，MJPEG 从 **11.7fps → 21.9fps**；
  3. 推流 socket 关 Nagle（`TCP_NODELAY`），DMA 缓冲 3 → 5 块，减少 Wi-Fi 抖动时的丢帧。
- 推流时固件侧仍有约 21~22fps（编码 17ms + 抑制 8ms 与 Wi-Fi 抢 PSRAM/CPU）。
  下一步可选：把 `camera_init()` 放到绑核 CPU1 的任务里执行（DVP ISR 目前挂在 CPU0，和 Wi-Fi 同核）。

### 6.4 检测 + 推流同时跑：帧率与检测频率实测

现场反馈"人走得快就检测不到""网页 FPS 太低"，量化之后发现是两件独立的事：

- **网页 FPS 低** = 采集/编码链路（VGA 640×480 软件 JPEG 编码一帧约 160ms，即 6fps 天花板）；
- **走快漏检** = 检测采样率（每轮人脸 76ms + 人体 340ms，两路串行只有 2.1Hz，也就是每 0.47 秒才看一帧）。

三条改动（均在本仓库固件里，`sdkconfig` 的分辨率除外）：

1. **采集改 QVGA 320×240**（`CONFIG_CAM_RES_QVGA`，`CONFIG_CAM_STREAM_FPS=20`）。编码从 ~160ms 降到 ~17ms。
   **注意：降分辨率不提升推理速度**——两个模型的输入张量是固定的
   （人脸 `1×120×160×3`、人体 `1×224×224×3`），图像进来都要先缩放，改分辨率只影响编码和带宽。
2. **检测调度改为"人脸优先、人体按需"**（`detect_task.cpp`）：本轮人脸已达标就跳过人体推理，
   把 340ms 让给下一轮；没跑人体时沿用上一次结果，界面分数不会在 0 和真值之间跳。
3. **无锁取帧 `camera_copy_yuv_nolock()`**：相机任务原本每帧都会多拷一份 153KB 原始 YUV
   （只为 `/api/pair` 调试服务，但检测每轮取帧都要拿 `s_frame_mutex`，等于把它"恒定触发"了）。
   改成检测侧不加锁直读 + 不再刷新 `s_raw_req_us`，每帧省掉一次 153KB memcpy。

实测（COM74，同一块板、同一现场光照）：

| 配置 | 采集/推流 | 检测频率 | 人脸 / 人体单次 |
|---|---|---|---|
| VGA 640×480，两路模型 | 4.9 fps | 2.1 Hz | 76 ms / 340 ms |
| QVGA 320×240，两路模型 | 14.8~16.1 fps | 2.1 Hz | 76 ms / 340 ms |
| QVGA + 无锁取帧，两路模型 | **18.4~21.2 fps** | 2.1~2.2 Hz | 75 ms / 325 ms |
| QVGA + 无锁取帧，只开人脸 | 同上 | **7.3~7.4 Hz** | 73 ms / — |
| QVGA + 无锁取帧，只开人体 | 同上 | **2.5 Hz** | — / 330 ms |

结论与取舍：

- 采集/推流 **4.9 → 21 fps（4.2 倍）**，网页不再卡。
- 检测的硬上限在**人体模型**：`pico` 224×224 单次 325~340ms，ESP32-S3 没有 NPU，这是算力边界。
  两路同时跑 ≈ 2.1Hz；想更快只能**只开一路**（只人脸 7.4Hz / 只人体 2.5Hz）或换更小的模型。
- 想让"正面/侧身走过"不漏，**建议关掉人体检测**，人脸通道 7.4Hz（每 135ms 看一帧）配合 21fps 采集已经够用；
  只有需要"背身经过"时才开人体，此时接受 2.1~2.5Hz。
- 内部 RAM 只有约 81KB 可用（最大块 31KB），153KB 的检测帧缓冲放不进去，只能留在 PSRAM；
  编码任务在 core1、检测任务 pin 在 core0，已经错核，剩余耗时来自 PSRAM 带宽与模型本身。
- 串口 `{"cmd":"set","period_ms":N}` 的合法范围是 **[50, 2000]**，传 10 会被拒绝（回 `period_ms out of range`）。
  也就是说检测空转的间隔最小 50ms，7.4Hz 的瓶颈不在 sleep。

### 6.3 补充调试端点

| 端点 | 作用 |
|---|---|
| `/api/info` | 状态：`fps/enc_ms/rowfix_ms/dropped/free_heap/free_psram/encode` 等 |
| `/api/rowfix?v=1\|0` | 条带抑制开关（默认开） |
| `/api/enc?v=1\|0` | 临时关编码，用于判断编码器对采集的干扰 |
| `/api/pair` | 返回**同一帧**的未处理 YUV 与成品 JPEG（8 字节头：jpg_len + yuv_len），用于前后对比 |
| `/api/testpat?v=1\|0` | 打开传感器内部彩条（判断数字通路是否正常） |
| `/api/reg?bank=0&reg=0x11&v=0x83&dump=0` | 直接读写传感器寄存器（`bank=0` 传感器页，`1` DSP 页） |

## 七、常见问题

| 现象 | 排查 |
|---|---|
| 日志 `SCCB 上未探测到摄像头` | FPC 排线方向反了/没插到底；2V8、1V5 是否正常；确认 XCLK 20MHz 有输出（DVP 控制器必须先建） |
| 日志 `20 秒内没拿到 IP, 回落到 AP 模式` | 路由器 SSID/密码写错，或路由器开了 5G-only / MAC 过滤；改 menuconfig 里的 `CAM_STA_SSID` / `CAM_STA_PASSWORD` |
| 画面上下颠倒 | `CONFIG_CAM_FLIP_180` 开关切换 |
| 画面大面积紫/绿错位 | 打开 `CONFIG_CAM_YUV_BYTE_SWAP`（把 UYVY 换回 YCbYCr；本板实测不需要） |
| 画面有横向细条纹 | 模拟域逐行偏置波动（暗光高增益放大）。固件已内置逐行偏置校正，默认开启，`/api/rowfix?v=1` 可确认；若仍明显，改善现场光照即可 |
| 网页能开但没有画面 | 看 `/api/info` 的 `fps` 是否 >0；Wi-Fi 信号弱时把「推流上限帧率」降到 5 |
| 手机和电脑想同时看流 | 同一时刻只服务一路 MJPEG（新客户端接入会顶掉旧的一路）；多路观看请用 `/snapshot` 定时拉图 |
| `http://esp32cam.local` 打不开，IP 能开 | mDNS 只在支持它的客户端可用（Chrome/Edge/Safari 可以）。`curl`、PowerShell 的 `Invoke-WebRequest` 走系统代理（本机设了 `HTTP_PROXY`）时也解析不了 `.local`，脚本请直接用 IP |
| `camera_init` 反复失败 | 供电不足（USB 供电电流不够时 2V8 LDO 会掉压），换 5V/2A 电源 |

## 八、备注

* 内存占用：VGA 下 DMA 3×614400 + YUV 614400 + JPEG 2×307200 ≈ 3.1MB，全部在 8MB PSRAM 内；
* 若想再提高帧率：把分辨率降到 QVGA（编码耗时约降到 1/4，可到 10fps 以上），
  或把 `CONFIG_CAM_JPEG_QUALITY` 降到 40（帧更小、编码更快）；
* 想换回 OV2640 硬件 JPEG 的话，注意 2.1 节记录的 DVP EOF 问题，需要用 esp32-camera
  自带的那套 DVP 驱动（它按 VSYNC 截帧），本工程未采用。

## 九、人脸/人体检测 + BLE HID 键盘 + 上位机

在取图链路之上，固件增加了「检测到人就自动敲一次键盘」的能力，并用 Qt 上位机做配置与日志。

```
OV2640 320×240 YUYV → esp-dl 人脸/行人模型（钉在 CPU0）
   → 过滤（整幅框丢弃 / 1.5s 窗口内累计 N 次命中确认，N=1~5 可配 / 边沿+冷却）
   → BLE HID 键盘（7 字节报告）→ 电脑收到按键
```

### 9.1 上位机 `desktop-software`（Qt 5.15 / MSVC2019）

```powershell
cd desktop-software
cmd /c build.bat          # 产物 build\bin\VisionHookTool.exe
```

界面**左右分栏**：左侧参数（串口连接 / 检测与触发配置 / 热点 / 设备状态，可滚动），右侧固定日志栏。
检测与触发配置里有 **命中确认次数（1~5）**；热点（AP 回落模式）分组里可改 **热点名称 / 密码**，
改完点「应用配置」——AP 模式下热点会立即按新参数重启，STA 模式下保存后等下次回落生效。
日志区支持「模式 = 日志 / 全部」（全部才显示固件 raw 行）、**暂停 / 继续**（暂停期间数据照常接收与解析，
恢复时提示"省略了多少行"）、清空、保存为 txt。

### 9.2 串口 JSON 行协议（115200 8N1，一行一条）

配置字段（`{"cmd":"get"}` / `{"cmd":"set",...}` 收发同一套键名）：

| 字段 | 范围 | 说明 |
|---|---|---|
| `detect_enable` / `face_enable` / `person_enable` / `ble_enable` | bool | 检测总开关 / 人脸 / 人体 / 蓝牙 HID |
| `threshold` | 0.30~0.95 | 旧版单阈值（兼容保留，写入时会同时覆盖下面两项） |
| `face_threshold` | 0.30~0.95 | **人脸检测阈值** |
| `person_threshold` | 0.30~0.95 | **人体检测阈值** |
| `period_ms` | **50~2000** | 检测周期 |
| `cooldown_ms` | 500~60000 | 触发冷却 |
| `log_ms` | **100~1000** | 状态日志上报间隔（上位机「日志打印频率」） |
| `confirm_count` | **1~5** | 命中确认次数：1.5s 窗口内累计命中多少次才发按键（默认 2） |
| `ap_ssid` | 1~32 字节 | AP 回落模式的热点名称（默认取 menuconfig 的 `CAM_WIFI_SSID`） |
| `ap_password` | 空 或 8~63 | 热点密码；留空为开放网络。AP 模式下改完立即重启热点，STA 模式下下次回落生效 |
| `trigger` | `win_d` / `alt_tab` / `win_l` / `custom` / `text` | 命中动作 |
| `custom_mod` / `custom_key` | uint8 | `custom` 用：修饰键位掩码 + HID 键码 |
| `custom_text` | ≤63 字符 | `text` 用：命中后逐字符键入（仅 ASCII 可打印字符） |

命令：`get` / `set` / `trigger_test` / `factory_reset`；应答 `{"ok":bool,"cmd":..,"msg":..}`。

事件：

* `{"evt":"status","threshold":..,"face_threshold":..,"person_threshold":..,"face_count":..,"person_count":..,"last_face_score":..,"last_person_score":..,"raw_face_score":..,"raw_person_score":..,"face_enable":..,"person_enable":..,"ble_connected":..,"armed":..,"ble_paired":..,"free_heap":..,"free_psram":..,"uptime_s":..,"net_mode":..,"ip":..,"wifi_state":..,"wifi_ssid":..,"wifi_rssi":..,"wifi_reason":..}`
  按 `log_ms` 推送。`last_*_score` 只统计**已过阈值**的候选（无达标候选时恒为 0）；
  `raw_*_score` 是**未按阈值截断**的最高分，用于看"离达标还差多少"。为了让这些"差一点"的候选
  也被模型返回，固件把模型侧阈值压到显示下限 0.30（触发判定仍用配置阈值，互不影响）。
  下限没有取更低：实测在弱纹理场景（对着天花板）把阈值压到 0.05 时，MSR 会吐出大量伪候选，
  第二级 MNP 对退化框直接饱和到 1.000，空场景也会误触发。`*_enable` 让上位机区分"未启用"与"分数为 0"；
  注意 `raw_face_score` 恒为 `0.000` 的含义是**这一帧连人脸框都没框出来**（模型没找到人脸），不是
  "有脸但分数低"——把镜头对准人脸的正面再测，分数就会正常跳动；
* 同一条 `status` 里还带 `net_mode`（`STA`/`AP`）、`ip` 以及三个可直接使用的地址：`page_url`
  （推流预览页）、`mjpeg_url`（裸 MJPEG）、`snapshot_url`（单帧）。上位机据此在"设备状态"里显示
  可点击的实时画面地址，点一下就用系统浏览器打开——用户不用再去路由器里翻板子 IP。AP 回落模式下
  地址是 `http://192.168.4.1/`，需要先让电脑连上板子开的热点；
* 连不上路由器时，光看 `net_mode:"AP"` 分不清"没配 WiFi"还是"密码错了"，所以再补 4 个字段：
  `wifi_state`（`disabled` 未配置 SSID / `connecting` 连接中 / `connected` 已连上 / `failed` 失败 /
  `ap` 热点模式）、`wifi_ssid`（编译期配置的目标 SSID）、`wifi_rssi`（连上时的 dBm，未连上为 0）、
  `wifi_reason`（失败原因的中文说明 + 底层原因码，如"密码错误（原因码 15）"）。上位机"设备状态"里
  用绿/黄/红三色徽标显示"已连上 WiFi / 热点模式 / 未连上路由器"，并单独一格显示拿到的 IP，鼠标
  悬停可看到完整失败原因，状态变化时日志里也记一条；
* 热点（AP 回落模式）的密码输入框旁有"显示/隐藏"开关，用来核对密码有没有输错、末尾是否多打了
  字符——这一步能把"连不上"里最常见的两个原因（SSID 不在范围内 / 密码不对）直接区分开；
* `{"evt":"hit","kind":..,"score":..,"box":[x0,y0,x1,y1],"action":..,"threshold":..,"ts":..}`。

### 9.3 防误检（对着天花板也报命中）

行人模型在无目标/暗光下会吐出**铺满整幅**的退化框（如 `框 [1,0,319,239]`，占画面 99%），分数仍可达
0.6~0.7。固件做了三道拦：

1. **整幅框丢弃**：框面积 ≥ 画面 85% 直接判无效；
2. **时间窗确认**：1.5s 窗口内累计 `confirm_count` 次命中才触发（默认 2，可配 1~5）。
   早期写成"连续两帧"，在 `period_ms` 调小后（实测算力下人脸单模型约 140ms/帧）等价于要求
   两帧只隔 140ms；而模型对边缘样本的分数会在 0.99/0.00 之间跳，几乎凑不齐"连续两帧"，
   表现就是**日志早就显示达标、几秒后才发键**。改成时间窗后与帧率无关，中间偶发漏检不清零。
3. **边沿 + 冷却**：触发后解除武装，连续 3 帧无目标再武装（并清零确认计数，避免"离开 0.4s
   又回来"立刻重复触发），且受 `cooldown_ms` 限制；`status` 事件用 `armed` 字段把该状态报给上位机，
   上位机在"达标但不发键"时显示 `已触发·等目标离开`。

仍建议把**人体阈值**设在 **0.65~0.70**；人脸模型在小图/远距离下分值普遍偏低，人脸阈值可以单独放宽或收紧，互不影响。

### 9.4 BLE HID 键盘（踩过的坑）

* 报告描述符的**按键槽数量必须和实际发送字节数一致**：沿用 7 字节（modifier + reserved + 5 键槽），
  `esp_hidd_dev_input_set(..., 7)`；多一个字节 Windows 会静默丢包（日志有"已发送"但电脑无反应）。
* Windows 会按 MAC 缓存配对时的描述符，**只改描述符不改 PID 无效**；改 PID 后需要在系统里删掉旧
  HID 节点重新配对。当前 `VID 0x16C0 / PID 0x05DF`，绑一次以后开机自动重连。
* 一次触发只发一组「按下 40ms → 全 0 释放」，不要重发，否则会被主机放大成连按。

### 9.5 自定义输出的注意点

`text` 动作走 HID 按键逐字符敲出（26 字母大小写、0-9、常用符号均支持），因此：

* **只能英文/数字/符号**，中文等非 ASCII 字符无法通过 BLE 键盘输入；
* 目标程序若开着**中文输入法**，字母会被组词干扰（实测「Ab1!」变成「About！」），使用前请切换到英文输入法；
* 每个字符约 30ms，63 字符约 2 秒敲完，期间检测任务会短暂等待。

### 9.6 绿色免安装包（Windows x64）

`desktop-software/package.ps1` 在编译后用 `windeployqt` 收集 Qt5 运行时与插件，并补上
VC++ 可合并运行库（mergeable CRT），打成自包含目录与 zip：

```powershell
cd desktop-software
powershell -ExecutionPolicy Bypass -File package.ps1
# 产物：dist\VisionHookTool\            自包含目录，解压即跑
#       dist\VisionHookTool-<ver>-win-x64.zip
```

目标机为 Windows 10/11 64 位，**无需另装 Qt 或 VC++ Redist**；整目录拷贝到其它电脑双击
`VisionHookTool.exe` 即可，`platforms / styles / imageformats / iconengines` 子目录不能删。

### 9.7 CI（GitHub Actions）

`.github/workflows/build-vision-configurator.yml` 在 Windows runner 上安装 Qt 5.15.2
(MSVC2019 x64)，qmake/nmake 编译上位机，`windeployqt` 收集依赖后把绿色包作为 artifact 上传。
固件依赖 ESP-IDF v6.1 与本机硬件，不在云端 CI 内编译。

## 十、固定地址与域名访问（0.6.0 起）

### 10.1 为什么重启后"变慢"

复位重启本身不会降频，慢的原因是**配置被记住了**：NVS 里 `person_enable=true` 时，人体模型每次
推理约 320~350 ms（人脸只要 75~85 ms），于是检测频率掉到 2.1~2.3 Hz，采集跟着掉到 14~18 fps。
0.6.0 加了**动检门控**：32×24 亮度格做背景模型（`s_prev = (prev*7 + v)/8`），只有画面出现明显变化
（≥55 格或均值 ≥12，保持 2 s）才跑人体模型。实测静止时 `检测 4.0~7.5 Hz / 采集 18~21 fps`，
有人走动时回到 `2.3 Hz / 15~19 fps`——算力用在真正有人的时候。

### 10.2 固定 IP（断电重启不变）

串口命令（也可在上位机"局域网地址"分组里改完点"应用配置"）：

```json
{"cmd":"set","net_dhcp":false,"net_ip":"192.168.124.50","net_mask":"255.255.255.0",
 "net_gw":"192.168.124.1","net_dns":"223.5.5.5","mdns_host":"esp32cam"}
```

板子收到后立即 `esp_wifi_stop → 重设 netif 地址 → esp_wifi_start`，日志会打印
`地址方式: 静态 192.168.124.50 / 255.255.255.0，网关 192.168.124.1（断电重启也不会变）`。
校验规则：IP 必须与网关同网段、不能等于网关、不能以 `.0`/`.255` 结尾；DNS 可留空。
填错导致连不上时，用串口发 `{"cmd":"set","net_dhcp":true}` 回到自动获取。

### 10.3 域名（mDNS + LLMNR）

- mDNS：`http://esp32cam.local/`，主机名可配（`mdns_host`，只允许字母数字和 `-`）。
- LLMNR：固件在 UDP 5355 上做了最小应答器（只回 A 记录），给"只发单段主机名"的 Windows 系统解析器用，
  `http://esp32cam/` 也能打开。

受限于网络环境，域名解析有两种典型情况：

| 场景 | 结果 |
| --- | --- |
| 手机、没装代理/虚拟网卡的电脑 | `esp32cam.local` 直接可开 |
| 装了代理 TUN（如 singbox）或 AP 丢弃组播 | 组播查询发不到板子，系统解析失败 |

后一种情况在 hosts 里加一行即可（管理员权限，改完 `ipconfig /flushdns`）：

```
192.168.124.50	esp32cam esp32cam.local
```

### 10.4 串口新增字段

`{"cmd":"get"}` 的 `config` 增加 `net_dhcp / net_ip / net_mask / net_gw / net_dns / mdns_host`；
`status` 增加 `host / page_host_url / mjpeg_host_url / net_dhcp`，原有 `ip / page_url / mjpeg_url` 保留，
老版本上位机仍可用。

### 10.5 不插串口也能找到设备（UDP 广播，0.7.0 起）

不知道板子这次拿到什么 IP、手上又没插串口线时，上位机点「搜索设备」即可。

- 板子：UDP **8099** 广播应答。收到以 `VISION` 开头的报文就回一条 JSON
  （`ip / host / mode / dhcp / ssid / rssi / fw`），AP 模式同样响应该端口的探测。
- 上位机：向 `255.255.255.255` 与各网卡的子网广播地址各发一次 `VISION?`，收集 2 秒内的应答；
  只找到一台就直接用，多台弹选框让用户挑。选中后把域名与 IP 一起填进「实时画面」链接。

实测回包（STA 模式）：

```json
{"evt":"discover","dev":"esp32-s3-vision","fw":"0.7.0","ip":"192.168.124.50",
 "host":"esp32cam","mode":"STA","dhcp":false,"ssid":"2901","rssi":-52,"port":80}
```

之所以用广播而不是 mDNS 组播：不少路由器丢客户端之间的组播，装了代理 TUN 的电脑更是发不出去
（这台机器上就复现过），而广播报文能穿过去。

### 10.6 远程读配置：`GET /api/config`

浏览器直接打开 `http://<ip>/api/config` 或 `http://esp32cam/api/config`，返回当前生效的配置
（阈值、周期、动作、AP 名称、地址方式、域名等），**不返回热点密码明文**，只给 `ap_has_password`：

```json
{"evt":"config","ip":"192.168.124.50","host":"esp32cam","mode":"STA",
 "detect_enable":true,"face_enable":true,"person_enable":true,
 "threshold":0.60,"face_threshold":0.60,"person_threshold":0.68,
 "period_ms":50,"cooldown_ms":1000,"log_ms":500,"confirm_count":1,
 "ble_enable":true,"trigger":"win_d","custom_mod":8,"custom_key":7,"custom_text":"Hi 2026!",
 "ap_ssid":"2901","ap_has_password":true,
 "net_dhcp":false,"net_ip":"192.168.124.50","net_mask":"255.255.255.0",
 "net_gw":"192.168.124.1","net_dns":"223.5.5.5","mdns_host":"esp32cam",
 "ssid":"2901","rssi":-52,
 "page_url":"http://192.168.124.50/","page_host_url":"http://esp32cam.local/",
 "mjpeg_url":"http://192.168.124.50/stream"}
```

配合 `GET /api/info`（帧率、丢帧、堆占用）就能在别的机器上做只读巡检，不需要装上位机。

### 10.7 上位机「读取配置」也走网络（0.8.0 起）

0.7.0 的「读取配置」只走串口，没插 USB 时按钮是灰的，搜到设备也读不出参数。0.8.0 改成双通道：

- **接了串口** → 还是发 `{"cmd":"get"}`，能额外拿到 `status`（空闲堆、PSRAM、运行时长、蓝牙状态）。
- **只有网络**（先用「搜索设备」找到，或在「局域网地址」里手填 IP）→ 发 `GET http://<ip>/api/config`，
  把返回的 JSON 直接回填界面：阈值、周期、冷却、日志频率、确认次数、动作、自定义快捷键/文本、
  热点名称、地址方式与固定 IP/掩码/网关/DNS、域名，共 32 项。
- 搜到设备后**自动读一次**，不用再点；按钮的 tooltip 会显示这次走的是串口还是网络。
- 设备状态里的网络/IP/域名/信号也会按网络返回值刷新；`空闲堆 / PSRAM / 运行时长` 明确标注
  `—（需串口）`，不会显示成假的 0。
- 边界：**写配置仍然只能走串口**（局域网接口是只读的），`应用配置` 按钮在未连接串口时不可用，
  点击会提示原因。热点密码明文同样只走串口，网络读取只给「已设密码」。
- 上次搜到的 IP 记在 QSettings（`net/lastIp`），下次开软件没搜索也能直接点「读取配置」；
  板子 IP 变了就重新搜一次。
### 10.8 板载指示灯（0.9.0 起）

原理图 P1 上两颗都是高电平点亮的绿光 LED，串 4.7k 到 GND：

| 丝印 | 网络 | GPIO | 固件行为 |
| --- | --- | --- | --- |
| LED6「状态指示灯 500ms闪烁」 | IO5 | 5 | 没连上热点 → 500ms 周期闪（亮 250/灭 250）；连上路由器拿到 IP → 常亮 |
| LED7「PWM输出 信号越强亮度越亮」 | IO6 | 6 | 平时灭；检测命中且按键/文本真的发出去 → 亮 150ms 闪一次 |

- 掉线（`STA_DISCONNECTED`）会立刻回到闪烁；AP 回落模式也闪，因为确实没连上路由器。
- 手动测试（串口 `{"cmd":"trigger_test"}`）同样会让触发灯闪一次。
- 两个脚都能在 `menuconfig → SerialLink Camera Demo → 指示灯` 改，填 `-1` 关闭。
- 灯状态和累计闪灯次数会出现在 `GET /api/info` 的 `led_status`（`on`/`blink`）与 `trig_flashes`。

### 10.9 不插串口也能看设备日志（0.9.0 起）

- 固件用 `esp_log_set_vprintf` 挂钩，把每条日志先复制进 40 条的环形缓冲，再照常打到串口，
  串口输出行为完全不变。
- `GET /api/logs?since=<seq>` 增量返回：`{"evt":"logs","lines":[{"s":123,"t":"..."}],"last":123}`
- 上位机搜到设备后自动开启「网络日志」，每 600ms 拉一次，日志框里以 `[设备]` 前缀显示，
  命中、分数、检测速度、网络状态都能看到；一接上串口就自动停掉轮询，改用串口日志。
- 设备离线或固件太老（没有 `/api/logs`）时，连续 3 次失败就自动停掉，不会刷屏。
- 顺手修掉一个老问题：本工程注册 13 个 HTTP 接口，IDF 默认只给 8 个槽位，之前
  `/api/pair`、`/api/enc` 等一律注册失败（日志里有 `ESP_ERR_HTTPD_HANDLERS_FULL`），
  现在把 `max_uri_handlers` 提到 16，全部接口可用。
### 10.10 程序图标与版本信息（0.9.1 起）

上位机不再是默认的空白窗口图标：

- `desktop-software/assets/app.ico`：深蓝底板 + 相机光圈 + 黄色闪电（视觉识别 → 命中触发），
  含 16/20/24/32/40/48/64/96/128/256 十个尺寸，小尺寸单独重采样并提对比度。
- 可执行文件图标与属性面板信息由 `.pro` 的 `RC_ICONS`、`QMAKE_TARGET_COMPANY/PRODUCT/DESCRIPTION/COPYRIGHT` 提供；
  窗口标题栏图标通过 `resources.qrc` 编译进 exe（`main.cpp` 里 `setWindowIcon(":/app.ico")`），绿色包拷走也不丢。
- 想换图：改 `assets/make_icon.py` 里的原图重跑脚本，或用同名 ico 覆盖。

> 注意：`desktop-software/VisionHookTool_resource.rc` 是 **qmake 按 `TARGET` 名字自动生成的文件**，
> 每次 qmake 都会按 `VERSION` 与 `RC_ICONS` 重写，手改无效（而且生成内容带本机绝对路径）。
> 这个文件已从版本库移除并加入 `.gitignore`，不要再手动编辑它。

### 10.11 改名 VisionHookTool（0.9.2 起）

- 上位机工程目录 `host-software/` 正名为 `desktop-software/`，和 `esp32-firmware/` 一对，
  从名字就能看出谁是电脑端、谁是板子端。
- 程序名由「ESP32-S3 视觉触发配置工具」改为 **VisionHookTool**：`TARGET`、窗口标题、
  `setApplicationName`、exe 名、绿色包目录名、zip 名（`VisionHookTool-<ver>-win-x64.zip`）、
  CI artifact 名全部跟着改，避免出现「叫这个名字、产物叫那个名字」的两套叫法。
- 工程文件同步改名为 `VisionHookTool.pro`，`package.ps1` 与 CI 都按这个文件名读 `VERSION`。
