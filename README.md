# 网易云音乐 · ESP32-S3 有线播放器

## English Overview

**Netease_Player** is a high-fidelity wired network music player built around the **ESP32-S3-N16R8**, a **PCM5102A I²S DAC**, a **1.54" 240×240 ST7789** display running **LVGL 9**, and a microSD card for local media and input-method dictionaries. After signing in to a NetEase Cloud Music account — by scanning a QR code shown on the device, or through a LAN cookie form — it streams cloud playlists over a 32-bit stereo I²S path to line-level output.

### Highlights

- **Online library**: "Liked Songs", user and favourited playlists, 30 daily recommendations, and catalogue search by English or pinyin keywords.
- **Quality**: standard / exhigh / lossless FLAC / spatial / **jymaster 192 kHz · 24-bit**, with automatic fallback when a track or link cannot carry the requested stream; 16/24/32-bit decoding with 24-bit samples left-aligned in 32-bit I²S slots.
- **Playback UI**: album art, centred synced lyrics with YRC per-character highlighting, sample-rate and bit-depth read-out.
- **Storage**: quality-aware downloads to `SD:/Music/Netease_Download` (ID3v2.4 or Vorbis comments, embedded cover, matching `.lrc`), plus recursive local MP3/FLAC playback from 44.1 to 192 kHz.
- **Controls**: 5-way navigation switch and BACK / PLAY / NEXT / FAV buttons; on-screen 26-key and 9-key IME with full pinyin, Xiaohe double pinyin and phrase prediction.
- **Networking**: up to 8 saved Wi-Fi profiles tried in most-recent order, automatic captive AP (`NeteasePlayer-XXXX` with a per-session password shown on screen), and a LAN web console for status, provisioning and login.
- **Credentials**: stored in NVS, never compiled into the firmware; logging out wipes the account data.

### Build

- ESP-IDF **v6.1-beta1**, target `esp32s3`, 16 MB QIO flash, 8 MB octal PSRAM, 6 MB app partition (firmware ≈ 4.99 MB).
- `idf.py set-target esp32s3` → `idf.py build` → `idf.py -p COM6 flash`

Wiring tables, power and grounding notes, audio-output options and operating instructions are in the Chinese sections below.

### Acknowledgements

API usage patterns, cookie/QR login flow and quality-handling ideas were informed by [**Suxiaoqinx/Netease_url**](https://github.com/Suxiaoqinx/Netease_url), a NetEase Cloud Music lossless parser released under the MIT License. Many thanks to its author and contributors.

---

## 中文简介

基于 **ESP32-S3-N16R8 + PCM5102A + 1.54" 240×240 ST7789 + SD 卡 + 五向开关** 的高保真有线网络播放器。

工程目录：`<项目目录>`（例如 `%USERPROFILE%\Documents\Netease_Player`）

- 已按 ESP-IDF **v6.1-beta1** 编译通过并烧录到 **COM6**
- 已用 [Netease_url](https://github.com/Suxiaoqinx/Netease_url) 项目中的 Cookie 验证账号、歌单、收藏、每日推荐、搜索、无损 FLAC / MP3 播放
- Wi-Fi 最多保存 8 个网络，按最近成功连接顺序优先尝试；密码错误/AP 不在线自动切换下一个
- **设置 → 扫码登录**：屏幕直接显示网易云二维码，并开放最长 5 分钟的局域网 Cookie 登录
- 账号凭据保存于 NVS；硬件端可长按确认退出登录，固件不嵌入 `main/cookie.txt`
- 支持 **jymaster 母带音质 192 kHz / 24-bit FLAC**，PCM5102A 输出
- 固件大小约 **4.99 MB**，app 分区 6 MB，剩余约 21%

---

## v3.2（LVGL 彩色 UI）

> 当前固件使用 ST7789 + LVGL。引脚、上拉和供电见[推荐接线](#3-推荐接线)。

- **显示**：1.54" 240×240 ST7789，双列主页；方向键移动焦点，中键确认
- **播放页**：专辑封面、居中的当前歌词、实际采样率/位深；YRC 单行和多行都按时间逐字高亮
- **设置**：新增屏幕亮度（20%–100%，重启保留）；列表滚动并显示当前项位置
- **字体**：使用 Flash 内置 16px 常用汉字与扩展字库；运行时不读取 SD 上的 TTF
- **中英文输入**：26 键 / 9 键；全拼、小鹤双拼、词组上屏；候选来自 SD 词库
  - `中`：中文/英文切换
  - `拼`：全拼/小鹤双拼切换
  - `K9`：切换到 9 键；9 键界面 `AB` 返回 26 键
  - 左右键在每行首尾循环
- **下载**：按当前音质写入 `SD:/Music/Netease_Download`；音频写完并检查后才发布到曲库，文件名包含歌曲 ID 和音质偏好
- **本地播放**：递归扫描 SD 卡 MP3/FLAC，支持 44.1/48/96/192 kHz、16/24-bit；封面和歌词在后台读取
- **SD**：SDMMC 1-bit，FAT32/exFAT，最大 2 TB；LVGL 通过 POSIX FS 读取字库/图片
- **按键**：五向开关 + BACK/PLAY/NEXT/FAV；播放页用左键切上一首，输入法候选行用 UP 进入、左右选择、CENTER 上屏

### SD 卡内容

把 `sd_card/` 下的内容复制到 SD 卡根目录：

```text
fonts/full.ttf
ime/char_dict.txt
ime/phrase_dict.txt
ime/english_dict.txt
ime/shuangpin_xiaohe.txt
Music/Netease_Download/
```

详见 `sd_card/README.md`。没有 SD 卡时仍可输入原文搜索并联网播放；中英文候选、下载和本地播放需要 SD 卡。`fonts/full.ttf` 保留作备用字库。

---

## 1. 功能

| 功能 | 说明 |
|---|---|
| 在线搜索 | 屏幕键盘输入英文/拼音，例如 `daoxiang`、`zhoujielun`；网易云支持拼音搜索 |
| 我喜欢 | 读取账号“我喜欢的音乐”歌单，200+ 首实测 |
| 我的歌单 | 自建 + 收藏歌单，共 25 个实测 |
| 每日推荐 | 通过 weapi 拉取每日 30 首推荐 |
| 收藏/取消收藏 | 在线歌曲的播放页内按 `FAV` |
| 最高音质 | 标准 `standard`（128 kbps MP3）/ 极高 `exhigh`（320 kbps MP3）/ 无损 `lossless`（最高 48kHz/16bit FLAC）/ 高清环绕 `jyeffect`（最高 96kHz/24bit）/ 超清母带 `jymaster`（最高 192kHz/24bit）；歌曲不可用或启动缓冲不足时降级，下一首生效 |
| 位深 | 解码 16/24/32-bit 自适应，24-bit 数据以 32-bit I2S 左对齐输出，不截断成 16-bit |
| 退出登录 | 设置 → 退出登录，确认后永久清除 Cookie，账号/歌单/喜欢列表同步清空 |
| 播放 | MP3 / FLAC 流式解码，双声道 32-bit I²S；PCM5102A 可用 BCK 内部 PLL |
| 控制 | 五向开关 + BACK / PLAY / NEXT / FAV 四个按键 |
| 配网 | 首次开机或全部网络连接失败自动开热点；最多保存 8 个 Wi-Fi，自动按最近连接顺序尝试 |
| 局域网后台 | 从设备开启并输入随机口令后，可看网络、账号、播放和存储状态 |
| 扫码登录 | 扫设备屏幕的二维码，或在同网段打开 `/login` 填写 Cookie |
| Cookie 直填 | 只在设备的 WPA2 配网热点上提供，保存后重启同步账号 |
| 屏幕 | ST7789 240×240，双列主页、曲库列表、封面和实时歌词 |
| 状态 | Wi-Fi 信号、时间、账号、播放状态、错误提示 |

---

## 2. 硬件清单

- ESP32-S3-N16R8 开发板（16 MB Flash + 8 MB Octal PSRAM）
- PCM5102A I2S DAC 模块（带 3.5mm 输出或 LOUT/ROUT 焊盘）
- 1.54" 240×240 ST7789 SPI 屏；用裸 FPC 屏时需匹配的转接板和背光驱动
- 3.3 V microSD 卡座或支持原生 SDMMC 的转接板
- 五向导航开关（5 个方向独立引脚，公共端接地）
- 4 个轻触按键
- 3.5mm 耳机座 / 功放板（可选，见第 4 节）
- 杜邦线、USB 数据线

> ESP32-S3-N16R8 的 GPIO26～37 被 Octal PSRAM/Flash 占用，本工程不使用这些脚。

---

## 3. 推荐接线

SD、I²S 数据线和按键沿用现有 GPIO。新布线建议把 **LCD SCLK 从 GPIO38 移到 GPIO2**：原版 DevKitC-1 的 RGB 灯在 GPIO48，v1.1 改在 GPIO38，换到 GPIO2 可避开板载灯。现有屏幕接在 GPIO38 且运行稳定时，可以继续用原固件；下表的推荐接法需配合本节末尾的固件。

| 模块 | 信号 | 推荐连接 |
|---|---|---|
| ST7789 | SCLK / SCL | **GPIO2**；现有接线是 GPIO38 |
| ST7789 | MOSI / SDA | GPIO39（SPI 数据） |
| ST7789 | CS、DC、RST | 依次 GPIO40、GPIO41、GPIO42 |
| ST7789 | 背光调光 | GPIO47 → 模块的 3.3 V PWM/EN 输入，或外部背光驱动；默认高电平点亮 |
| microSD（SDMMC 1-bit） | CLK、CMD、DAT0 | 依次 GPIO8、GPIO9、GPIO16 |
| microSD | DAT1、DAT2、DAT3 | 各通过 10 kΩ 上拉到卡座的 3.3 V，不接 ESP32 |
| PCM5102A | BCK、LRCK/WS、DIN | 依次 GPIO5、GPIO6、GPIO7 |
| PCM5102A | SCK / MCLK | 三线模式：**DAC 的 SCK 接地，GPIO4 不接** |
| PCM5102A | XSMT / XMT | GPIO1；低电平静音，先确认模块没有把此脚硬接到电源 |
| 五向开关 | UP、DOWN、LEFT、RIGHT、CENTER | 依次 GPIO10、GPIO11、GPIO12、GPIO13、GPIO14；COM 接 GND |
| 独立按键 | BACK、PLAY、NEXT、FAV | 依次 GPIO15、GPIO17、GPIO18、GPIO21；按键另一端接 GND |

**GPIO16 是 SD 的 DAT0。** 如果仍有旧 PREV 按键接在 GPIO16，先断开；上一首用播放页左键。GPIO8/9 也不再接 OLED。GPIO39–42 用作 LCD 后不接外部四线 JTAG；原生 USB Serial/JTAG 仍用 GPIO19/20，UART0 日志仍用 GPIO43/44。本工程避开启动绑带 GPIO0/3/45/46 和 Flash/PSRAM 的 GPIO26–37。

### 3.1 供电和地线

- ESP32、屏、SD 卡、DAC 和功放信号输入共地。SD、屏幕背光和功放的供电/地线从电源分支引出，别让背光或功放电流经过 DAC 的信号地线。原型用可靠的 USB 5 V 供电，确认开发板的 3.3 V 稳压器能承受 Wi-Fi、背光和 SD 同时工作；外设若单独稳压，仍须共地并随主机上电，两个稳压输出不要并联。
- 卡座和屏幕数字电源入口分别就近放 **100 nF + 10 µF**。卡座写入时若有掉压，可增加储能到约 22–47 µF，并检查电源、线长和地回路。所有接 ESP32 的逻辑信号须兼容 3.3 V。

### 3.2 ST7789 和背光

- SCLK、MOSI 尽量短并各自贴着地线走。杜邦线/FPC 转接原型可在 **ESP32 端**从 SCLK 串 **33 Ω** 起步，MOSI 需要时同样处理。推荐固件用 **12 MHz** 起步；比现有 40 MHz 更有布线余量，但全屏刷新会变慢。确认屏幕规格和显示稳定后再提高时钟。
- 裸 FPC 转接板不一定有稳压、限流或背光开关。按屏幕料号确认数字电源、`IOVCC`、`LEDA`/`LEDK` 及背光额定电流。若屏要求 1.8 V I/O，要加对应的电平转换。
- **GPIO47 只输出 PWM 控制，不给背光 LED 供电。** 有 3.3 V 兼容 PWM/EN 输入的模块，接其控制端；裸 LED 且阴极可独立引出时，用下面的低边开关。限流按背光电压和额定电流选电阻或恒流驱动。

```text
背光电源 ── 限流 ── LEDA → 背光 LED → LEDK ── D(Q1)
                                             S(Q1) ── GND
GPIO47 ── 100 Ω ──┬── G(Q1)
                  └── 100 kΩ ── GND
Q1：在 3.3 V 栅压下能充分导通的 N 沟道 MOSFET
```

如果屏只引出 LEDA 而 LEDK 已共地，改用高边开关或有 PWM/EN 的背光驱动，别切断整块屏的地。CS 接 GPIO40 时，可在屏端用 10 kΩ 上拉至 `IOVCC`，让上电时保持未选中。模块若已在板上把 CS 可靠拉低，且 SPI 总线只接这一块屏，可在 `main/board.h` 将 `PIN_LCD_CS` 设为 `-1`。

### 3.3 microSD

- **CMD、DAT0、DAT1、DAT2、DAT3 各用一颗 10 kΩ 上拉到卡座 3.3 V**。即使只接一位数据，未用的 DAT1–DAT3 也在卡座侧上拉；CLK 不上拉。转接板已有对应上拉时不用再并一套。
- 裸卡座的标准 microSD 触点编号：1 DAT2、2 DAT3、3 CMD、4 VDD、5 CLK、6 VSS（GND）、7 DAT0、8 DAT1。按卡座图纸核对编号方向。
- 卡座用 3.3 V，CMD 必须双向。若现有模块是仅供 SPI 使用的 5 V 电平转换板，换成裸卡座转接板或明确支持 3.3 V 原生 SDMMC 的模块。SDCLK 有振铃时，可在 GPIO8 端串约 22–33 Ω，并缩短线、补相邻地回路。

### 3.4 PCM5102A 和按键

- 优先使用三线 I²S：BCK、LRCK、DIN，**DAC 的 SCK 接地**，GPIO4 不接。当前双声道 32-bit 槽的 BCK 是采样率的 64 倍，192 kHz 时为 12.288 MHz；BCK 尽量短并贴着地线。PCM5102A 手册不支持三线 PLL 下的 8 kHz；如需播放这类音源，保留外部 MCLK，SCK 接 GPIO4 且不能同时接地。背光 PWM 与 I²S 时钟、模拟 L/R 分开布线。
- DAC 裸芯片电源与模块 VIN 的接法不同。VIN 若在标明 5 V 输入的板载稳压器前，按模块说明供电；明确标注 `3V3` 的输入用干净的 3.3 V。检查 `FMT=0`（Philips I²S）、`DEMP=0`。`XSMT` 接 GPIO1 时先断开固定高电平跳线（如有）；该节点可用 **10 kΩ 下拉**让上电期间保持静音。
- 按键内部上拉、按下接地。面板引线较长或有误触发时，可在 MCU 端每路加 10 kΩ 上拉，必要时加 100 nF 对地。

### 3.5 让固件匹配新接线

默认构建沿用 GPIO38、40 MHz 和 GPIO4 MCLK。为新接线单独构建，避免误把换脚固件烧到旧接线：

```powershell
New-Item -ItemType Directory -Force build/stable-wiring | Out-Null
$boardConfig = Join-Path (Resolve-Path build/stable-wiring) 'sdkconfig'
if ((Test-Path sdkconfig) -and !(Test-Path $boardConfig)) {
    Copy-Item sdkconfig $boardConfig
}
idf.py -B build/stable-wiring -D "SDKCONFIG=$boardConfig" -D IDF_TARGET=esp32s3 -D NETEASE_LCD_SCLK=2 -D NETEASE_LCD_SPI_MHZ=12 -D NETEASE_DAC_BCK_PLL=ON build
```

若只想给现有接线降速，将 `NETEASE_LCD_SCLK` 留在 `38`；若 DAC 仍接外部 MCLK，将 `NETEASE_DAC_BCK_PLL` 设为 `OFF`。断电换好线后，用对应构建目录烧录：`idf.py -B build/stable-wiring -p COM6 flash`。

参考：[Espressif SD 上拉要求](https://docs.espressif.com/projects/esp-idf/zh_CN/stable/esp32s3/api-reference/peripherals/sd_pullup_requirements.html)、[DevKitC-1 v1.1 硬件修订](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32s3/esp32-s3-devkitc-1/user_guide_v1.1.html#hardware-revision-details)、[PCM5102A 手册](https://www.ti.com/lit/ds/symlink/pcm5102a.pdf)、[ST7789V 时序](https://newhavendisplay.com/content/datasheets/ST7789V.pdf)。

---

## 4. 音频输出方案

PCM5102A 输出的是 **line level**：

- **有源音箱 / 功放**：LOUT、ROUT、GND 直接接功放输入即可。
- **耳机**：LOUT、ROUT 接专用耳放的线路输入（如 TPA6132A2 或 MAX97220），耳机接耳放。PCM5102A 约 2.1 Vrms，推荐负载至少 1 kΩ，不能直接推 16–32 Ω 耳机。
- **无源扬声器**：加扬声器功放。PAM8403 的扬声器输出是桥接输出，按每声道 `+`/`−` 接各自扬声器；输出负端不能共地。

---

## 5. 编译与烧录

环境：ESP-IDF v6.1-beta1，目标 `esp32s3`。

```powershell
<ESP-IDF>\export.ps1
cd <项目目录>
idf.py set-target esp32s3      # 首次
idf.py build
idf.py -p COM6 flash
```

- **COM6** 为原生 USB Serial/JTAG 烧录口。运行日志和调试 shell 用 UART0（GPIO43/44，CH343 接入后运行 `idf.py -p COM5 monitor`）。
- `sdkconfig.defaults` 已配置 16 MB QIO Flash、8 MB Octal PSRAM @80 MHz、UART0 控制台、6 MB app 分区。构建无需创建 `main/cookie.txt`。
- 依赖 `espressif/esp_audio_codec 2.6.2`（组件管理器自动下载/使用缓存），cJSON 已内置在 `components/cjson`。
- 若使用其他 IDF 版本（>=5.5），重新 `set-target` 即可；本工程在 6.1-beta1 下验证。

分区表：

```
nvs      0x9000    24 KB
phy_init 0xf000     4 KB
factory  0x10000    6 MB
storage  0x610000   1 MB
```

---

## 6. 首次开机 / 配网

### 6.1 自动配网

若 NVS 中没有 Wi-Fi，或保存的网络全部尝试失败，设备自动进入配网模式。每个网络最多等待 10 秒，密码错误/AP 不在线会立即尝试下一个；成功连接的网络会被移动到列表首位（最近连接优先）。最多保存 8 个网络：

- 热点：`NeteasePlayer-XXXX`（XXXX 为 MAC 后两位）
- 密码：每次开启热点重新生成，在设备屏幕上查看。
- 浏览器打开：`http://192.168.4.1`
- 在网页中填写：
  - Wi-Fi 名称 / 密码（2.4 GHz，ESP32-S3 不支持 5 GHz）
  - 网易云 Cookie（留空则保留当前 Cookie）
  - 默认音质
- 保存后设备自动重启并连接；新网络会插入保存列表首位。重复保存同一 SSID 会更新密码。
- 要添加第二个网络：正常联网后进入“设置 → 配网”，再用手机保存另一个 Wi-Fi。

按 BACK 可关闭热点并回到设备菜单。

### 6.2 Cookie

- 优先使用设备扫码登录。同一局域网内可在 `/login` 手动更新 Cookie；设备自己的 WPA2 配网热点也支持单独更新 Cookie（需已有保存的 Wi-Fi）。
- 登录成功后凭据保存在设备的 NVS，无需重新编译；旧固件存入 NVS 的凭据可以继续用。以前只写入固件的凭据需要扫码重新登录。
- 无损 / Hi-Res 需要黑胶 VIP；母带 jymaster 还需要对应更高会员权益；不可用时固件会自动降级。
- 如果本地还保留旧版 `main/cookie.txt`，它不参与编译，且由 `.gitignore` 忽略。

### 6.3 局域网调试后台 / 网易云扫码登录

1. 设备联网后，进入「设备设置 → 扫码登录」。设备直接显示二维码，屏幕下方同时显示浏览器地址、用户名 `player` 和本次随机口令。
2. 使用网易云音乐 App 扫设备屏幕并确认。二维码过期后按中键刷新。
3. 也可在同一 Wi-Fi 的手机或电脑打开屏幕下方的 `/login` 地址，输入用户名和口令，再粘贴包含 `MUSIC_U` 的 Cookie。设备验证通过后才保存并同步账号，两种方式均无需重启。
4. 按设备 BACK 关闭管理；断网或满 5 分钟也会关闭。管理页面使用 HTTP，只在可信局域网内打开。

所有后台路由需要临时口令。POST 请求还需 `X-Player-Request: 1`；请求的 Host 必须是设备地址，带 Origin 时必须同源。

| 方法 | 路径 | 用途 |
|---|---|---|
| GET | `/` | 调试后台页面 |
| GET | `/api/status` | 设备/网络/账号/播放器 JSON |
| GET | `/login` | Cookie 登录表单 |
| POST | `/api/login/cookie` | 提交 `text/plain` Cookie，后台验证并同步 |

---

## 7. 操作说明

### 主页

```
我喜欢   我的歌单
每日推荐 搜索音乐
本地音乐 正在播放
       设备设置
```

- 五向开关上下左右移动焦点，中键进入。

### 歌曲列表

- 上下选择，中心/右播放，BACK/左返回。
- 底部显示选中项和已加载数量。

### 正在播放

| 按键 | 功能 |
|---|---|
| CENTER / PLAY | 暂停 / 继续 |
| LEFT / RIGHT | 上一首 / 下一首 |
| NEXT | 下一首 |
| UP / DOWN | 音量 +/− 5 |
| FAV | 收藏 / 取消收藏 |
| BACK | 正常播放时返回上一页并继续后台播放；启动加载/缓冲，或在线连接仍在但音频持续卡顿时，返回并提示「已暂停」 |

- 标题和歌手过长时横向滚动。歌词最多三行居中显示；放不下时，逐字歌词跟随当前高亮行滚动，普通歌词横向滚动。第一句可提前预览，逐字高亮只在对应时间内显示；普通 LRC 支持 `[offset:...]` 整体校时。
- 封面旁显示播放状态与实际采样率/位深（如 `96kHz/24bit`），底部显示进度。
- 176.4/192 kHz 播放时，播放页只刷新有变化的区域，并降低刷新频率，让音频任务优先。
- 播放页外的 `PLAY` / `NEXT` 直接控制播放，保持当前页面；`FAV` 无效。用 `BACK` 中止后再按 `PLAY`，从当前曲目的开头重试。
- 断网后，在线播放因读不到音频而中断时显示「播放错误」；本地播放不受网络状态影响。
- 当前曲目进入尾段、缓冲充足时，会后台准备下一首（在线和本地）的歌词、封面缩略图和背景；当前音频读取完后再预读下一首的音频。切歌时直接使用已就绪的部分，其余按正常流程加载。

### 搜索键盘

- 4×10 键盘，方向键移动，中心确认。
- `SP` 空格，`DEL` 删除，`CLR` 清空，`OK` 搜索。
- `中` 切换中英文，`拼` 切换全拼与小鹤双拼，`K9` 切换九键。输入 `n`、`ni` 给出单字，输入 `nih`、`nh` 给出词组；英文用单词前缀。首行向上选候选，左右翻页，按中键上屏。
- 搜索结果中选择歌曲播放；BACK 返回键盘。

### 设置

- 最高音质：标准 / 极高 / 无损 / 高清环绕 / 超清母带（下一首生效）。
- 音量与屏幕亮度：左/右调整。
- 配网：启动配网热点（保存后自动重启）。
- 刷新资料：重新拉取账号 / 歌单 / 喜欢列表。
- 退出登录：默认选中左侧「取消」，短按中键关闭。右移选中「确认」后长按中键，整屏渐变为红色后退出登录。
- 系统信息：IP、账号、SD 卡和固件版本。

---

## 8. 软件结构

```
main/
  app_main.c          初始化、启动画面、Wi-Fi、进入应用
  app.c / app.h       应用状态机、菜单、按键、队列、播放控制
  ui.c / ui.h         128×64 UI、中文字体渲染、图标、跑马灯、进度条
  net_task.c/.h       串行网络任务（账号/歌单/每日/搜索/收藏）
  netease.c/.h        网易云 API 封装与 JSON 解析
  netease_crypto.c/.h eapi AES-ECB+MD5、weapi AES-CBC+RSA
  netease_login.c/.h  网易云二维码登录：unikey、轮询、Set-Cookie 提取、Cookie 验证
  web_server.c/.h     限时局域网管理、状态 API、Cookie 登录表单
  web_access.c/.h     随机口令、同源请求检查、响应安全头
  http_util.c/.h      esp_http_client 封装（Cookie、UA、Referer、重定向、响应头回调）
  audio_player.c/.h   HTTP 流、环形缓冲、FLAC/MP3 解码、I2S、音量
  wifi_manager.c/.h   STA 连接、自动重连、SNTP、AP 配网
  portal.c/.h         配网网页、扫描、Cookie 保存、Captive DNS
  ssd1306.c/.h        SSD1306/SH1106 I2C 驱动、帧缓冲
  input.c/.h          10 键扫描、20 ms 消抖、长按重复
  config_store.c/.h   NVS（Wi-Fi、Cookie、音量、音质）
  board.h             全部引脚定义
  fonts/              自动生成的 6×12 / 8×16 ASCII + 12×12 / 16×16 CJK
  selftest.c          开发用自测（默认不参与编译）
tools/gen_fonts.py    字体生成脚本（Windows SimSun + Consolas）
components/cjson/     内置 cJSON
components/qrcodegen/ Nayuki QR Code 生成库（MIT）
```

### 网易云接口

- 账号：`GET /api/nuser/account/get`
- 用户歌单：`GET /api/user/playlist`
- 歌单详情：`GET /api/v6/playlist/detail?id=<id>&n=1000&s=8`
- 搜索：`POST /api/cloudsearch/pc`
- 每日推荐：`POST /weapi/v3/discovery/recommend/songs`
- 喜欢 ID：`POST /weapi/song/like/get`
- 收藏：`POST /weapi/radio/like`
- 播放地址：`POST /eapi/song/enhance/player/url/v1`
- 二维码 key：`POST /eapi/login/qrcode/unikey`
- 扫码状态：`POST /eapi/login/qrcode/client/login`（803 时捕获 Set-Cookie）

eapi 使用固定 AES-128-ECB key + MD5 摘要；weapi 使用两次 AES-128-CBC + RSA-1024；均已在设备上验证与 Python 参考实现输出一致。

---

## 9. 历史版本实测

- Wi-Fi STA 多网络：最多 8 个，最近连接优先；离线网络自动跳过，失败后连接下一个
- 故障切换实测：伪造离线网络排第 1，自动跳过并连接第 2 个 `CMCC-KMa6`
- 8 个上限实测：连续加入 9 个网络，仅保留最新 8 个，最早的被淘汰；测试后恢复真实网络
- SNTP 校时
- Cookie 账号：`Expired_Wolf`，UID 12653078331，VIP 110
- 25 个歌单；200+ 首“我喜欢”（账号动态变化）
- 259 首歌单详情（一次 v6 请求）
- 每日推荐 30 首
- 拼音搜索 `daoxiang` → 结果正常
- 无损 FLAC：48 kHz / 16 bit / 2 ch，919 kbps，播放进度正常
- 标准 MP3：128 kbps，解码器打开、流式播放正常
- 采样率切换校验：48 kHz → 44.1 kHz 自动重配 I2S，实测音频时钟 1.000× 对齐
- 暂停/继续：暂停状态=4（PAUSED），继续状态=3（PLAYING），屏幕状态同步
- I2S 校验日志：`bclk=3072000 -> fs=48000`、`bclk=2822400 -> fs=44100`
- jymaster 母带：接口返回 5.6 Mbps FLAC，解码为 **192000 Hz / 24 bit / 2 ch**，I2S 32-bit 输出，播放进度正常
- 母带测试歌曲：`Oz.` / `Ghiblian Magic` / `Everdream`，FLAC STREAMINFO 确认为 192 kHz / 24-bit
- Cookie 直填验证：返回 `Expired_Wolf`、`黑胶VIP Lv.5`、到期 `2027-03-06`
- Cookie 直填保存：写入 NVS 并刷新账号成功
- 收藏 / 每日 / 喜欢列表 weapi 请求正常
- 配网网页保存 Wi-Fi 与 Cookie 正常
- OLED 已检测到 `SSD1306 ready at 0x3C`，显示正常
- 局域网后台：`GET /api/status` 返回 200，账号、网络、内存、播放器字段正常
- 设备扫码页：生成二维码，等待扫码、手机确认，并在过期后支持中键刷新。
- 局域网 Cookie 表单：提交后从 `/api/status` 获取 `cookie_status`，验证通过变为 `synced`，同时显示已同步的账号。
- 账号刷新：`POST /api/account/refresh` 返回成功并更新账号状态
- 803 成功后的 Cookie 保存逻辑已实现，需用手机实际扫码确认完成最终一步
- 硬件退出登录实测：按键进入设置 → 退出登录 → 确认后 `cookie_len=0`、账号状态为未登录，重启也不会回退到内置 Cookie；随后通过局域网 Cookie 输入恢复账号成功

> UI 通过帧缓冲 ASCII 预览检查了字体、图标颜色、选中行反色、键盘、进度条和布局，并在实际 SSD1306 上点亮。

---

## 10. 常见问题

| 现象 | 检查 |
|---|---|
| ST7789 黑屏 | 核对固件用的 SCLK（GPIO38 或 GPIO2）、屏供电、CS/DC/RST 和独立背光驱动 |
| ST7789 花屏或 SD 写入失败 | 检查高速信号的线长和地回路；LCD 可先降到 12 MHz，SD 检查外部上拉及 3.3 V 掉压 |
| 没有声音 | SCK/MCLK 是否接对；SCK 是否被跳线接地；XSMT 是否为高；FMT 是否接地；DAC 是否共地 |
| 声音小/失真 | PCM5102A 是线路输出，接耳机功放或有源音箱 |
| 连不上 Wi-Fi | 仅支持 2.4 GHz；企业认证/网页认证网络不支持；重新配网 |
| Cookie 失效 | 用配网页面更新 Cookie；无损需要黑胶 VIP |
| 某首歌失败 | 版权/会员限制，固件会尝试降级音质；仍失败则跳过 |
| 无法输入中文候选 | 检查 SD 卡的 `ime/` 词库和键盘的中英文模式 |
| 播放卡顿 | 检查 2.4 GHz 信号/RSSI；无损 FLAC 需要约 1–2 Mbps 稳定带宽 |
| 播放速度不对 | 固件已校验 I2S BCLK/采样率，并在每首切换；查看串口 `I2S clock` 和 `audio clock aligned` 日志 |
| 暂停后仍显示暂停 | 已修复 PLAYER_PAUSED 状态切换；确保固件为最新版本 |
| 无法滚动长歌单 | 每歌单最多显示 500 首，超出部分未加载 |
| 打不开局域网后台 | 在设备上开启「扫码登录」；同一网段访问屏幕所示地址并输入本次口令 |
| 扫码后设备无反应 | 保持设备停在扫码页并在手机上确认；检查设备能否访问 `music.163.com`；二维码过期后按中键刷新 |
| 扫码成功但账号未更新 | 等待同步完成，或在设备设置中选择「同步账号」 |

---

## 11. 限制与说明

- 只支持顺序播放/上一首/下一首，**不做拖动 seek**（流式 FLAC/MP3 无索引）。
- 局域网后台采用 HTTP 和限时口令，只在可信局域网内使用。
- 官方网页登录窗口不能直接 iframe 嵌入；本工程使用官方二维码登录接口，在本机生成登录窗口。
- 歌单一次最多加载 500 首；超出部分不显示。
- 24-bit 源采用 32-bit I2S 左对齐输出（PCM5102A 32-bit 模式），保留 24 位有效数据；采样率会自动切换 44.1/48/96/192 kHz。
- 当前固件默认音质为“无损”，需要母带时在设置中切到“母带”；母带需要账号具备对应权益，接口不支持时会自动降级。
- 五向开关按“5 个独立方向 + 公共 GND”设计，不支持模拟摇杆。
- 字体由本机 Windows SimSun/Consolas 生成，仅建议个人使用；对外分发请替换为开源字体（如 Noto Sans CJK / 文泉驿）。
- 本项目仅用于个人学习与自用，请遵守网易云音乐服务条款与版权规定。
- 参考项目：[Suxiaoqinx/Netease_url](https://github.com/Suxiaoqinx/Netease_url)（MIT）。
- 音频解码：Espressif `esp_audio_codec`；JSON：cJSON（MIT）；二维码：Nayuki qrcodegen（MIT）。

---

## 12. 许可

代码部分可沿用 MIT。`esp_audio_codec`、cJSON、字体及网易云接口数据分别遵循其各自许可/服务条款。


---

## v2.1 更新（界面与网络行为）

- **Flash 字库**：内置完整 CJK 基本区（0x4E00–0x9FFF）、CJK 扩展 A、日文假名、韩文音节、西里尔字母及常用符号；SD 卡仍可放 `fonts/full.ttf` 作为完整字库。
- **配网**：仅开机且无可用 Wi-Fi 时静默开启热点，启动画面显示 3 秒；主界面在线功能灰色显示，点按在线功能会进入配网提示页。配网页 BACK 返回并关闭热点，设备自动恢复 STA 重连。
- **设置列表**：左对齐项目优先完整显示；右对齐值只有在剩余空间足够时才完整显示，否则隐藏，避免左侧被截断。
- **退出登录**：设置中点击后弹出全屏红色确认框，高对比度“取消”；必须长按 CENTER 1.5 秒后松开才会清除 Cookie。
- **音质**：设置值为“最高音质上限”，不可用时自动逐级降级，不再弹出提示；仅供网络/版权错误在日志中记录。
- **在线封面**：自动识别网易云返回的 PNG（扩展名常为 .jpg），使用 LODEPNG 解码；播放页背景取 20×20 缩略图，经两遍高斯模糊后双线性放大并慢速旋转，带抗锯齿。
- **播放页**：64/84 px 封面 + 曲名/歌手 + 歌词区，进度条和时长固定在屏幕底部；歌词优先使用 YRC 逐字时间轴。
- **资源**：app 约 4.98 MB / 6 MB，剩余约 21%；背景缓冲约 226 KB PSRAM，切换页面即释放；PNG 解码大缓冲走 PSRAM，主任务栈不再放大图像缓冲。


## v2.2 更新（稳定性与串口调试）

- 在线播放页不再阻塞主任务：封面/歌词改由 `net_task` 串行获取，4 秒后再加载，避开播放器 URL/TLS、音频解码和 UI 首帧的峰值。
- mbedTLS 动态内存改到 PSRAM（`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`），避免 TLS 握手挤占内部 RAM 导致 LCD SPI DMA 分配失败。
- 显示 SPI/LVGL 缓冲降为 8 行，`max_transfer_sz` 同步减小；LVGL 任务栈提高到 12 KB。
- 在线播放最高实际使用 Hi-Res；`母带/jymaster` 仍可作为偏好保存，但不再强行请求 192 kHz 在线 FLAC（本地文件仍支持 192 kHz）。
- 封面统一按 120×120 下载，只解码一次；同一份 RGB 数据同时生成 84 px 封面和 20×20 高斯模糊背景，降低内存和解码开销。
- 新增 USB Serial/JTAG 调试 shell，115200 波特率输入 `help` 查看全部命令。

### 串口调试命令

```text
status                 查看屏幕/选择/播放器/队列/WiFi/SD/堆/栈
monitor on [ms]        周期打印状态；monitor off 关闭
quality <0..4>         0标准 1极高 2无损 3高清环绕 4超清母带
now <song_id> [cover]  复现在线播放页（播放+封面+歌词）
playidx <index>        播放当前歌曲列表第 index 首
player pause|resume|stop|volume N|playid ID
cover <url>            下载并缓存封面（可用短 URL 测试）
lyrics <song_id>       获取/解析在线歌词
screen <name>          home/playlists/tracks/keyboard/now/settings/info/portal/local
select <index>         移动当前列表选择
key <name> [tap|press|release|repeat|hold] [ms]
keys <k1> <k2> ...     连续点按
portal start|stop      配网 AP 启停
logout show|cancel     退出登录弹窗测试（clear 会真的清 Cookie）
wifi | sd | heap | tasks | reboot | help
```

按键名：`up down left right center back play next prev fav`。


## v2.3 更新（SD 文件传输与 USB-OTG）

- 串口新增 `putb64 <path> <size> [crc]`，主机按 76 列 base64 行发送；设备在传输期间临时启用 USB-Serial/JTAG 驱动，5 秒无数据自动退出，避免卡死。
- `ls <path>` 可查看 SD 文件大小；`tools/upload_sd.py` 可一次上传 `full.ttf` 与 IME 词库。
- 新增 USB Mass Storage：检测到 USB 连接时全屏弹出 **USB-OTG Mode**，高对比度“取消”和“确认”；确认后停止播放、卸载应用 FATFS，将 Micro SD 作为 U 盘暴露给电脑；按 BACK 退出并重新挂载 SD。
- 也可用串口 `otg start|stop` 手动进入/退出 USB-OTG。
- 注意：USB-OTG 使用 ESP32-S3 原生 USB 口（GPIO19/20）；若开发板把原生 USB 与 USB-Serial/JTAG 分到两个 USB-C，请把电脑连接到 **USB-OTG/USB** 口。单口板需要重新枚举，建议先测试 `otg start`。

### 上传 SD 文件

```powershell
python tools/upload_sd.py --port COM6
# 只传字体：
python tools/upload_sd.py --port COM6 --only fonts/full.ttf
```

如果串口传输过程中设备无响应，拔插一次 USB-C 重新上电后再执行；`putb64` 现在会在 5 秒无数据后自动返回，不会永久卡住 shell。


## v2.4 最终稳定版

- **调试串口改为 UART0 / CH343（COM5，115200）**；USB Serial/JTAG（COM6）不再占用控制台，留给原生 USB-OTG。
- **UI 固定使用 Flash 内置常用+扩展字库**，不再加载 SD 上的巨型 TTF；避免 stb_truetype 在部分 CJK 字体上断言导致黑屏/重启。SD 上的 `full.ttf` 保留作完整字库备份，可通过 OTG 在电脑上管理。
- **USB-OTG 已验证可用**：串口执行 `otg start` 后电脑出现 SD 盘符（实测 E: FAT32），可读写；`otg stop` 后 SD 重新挂载，播放器恢复。
- Flash 字库覆盖：简体/繁体常用字、CJK 基本区、CJK 扩展 A、日文假名、韩文音节、俄文西里尔字母、英文/基础拉丁、常用标点/货币/箭头/数学/几何/装饰符号、全角半角。
- 最终固件约 5.01 MB / 6 MB，剩余约 20%。
- 串口 `putb64` 在 UART 控制台下已停用；以后传文件请用 USB-OTG 盘符直接复制。


## v2.5 显示优化

- 专辑封面改为**按屏幕像素 84x84 原生生成**，不再由 LVGL 缩放，消除缩放造成的模糊和几何失真。
- 封面下采样改为**中心裁切 + 区域平均（box filter）**，避免点采样混叠和拉伸变形。
- RGB565 输出加入 **4x4 Bayer 有序抖动**，减轻深色渐变、阴影和肤色区域的色带与偏色。
- 封面模糊背景同样使用抖动输出，整体色调与封面更一致。
- 在线请求发送缓冲区从 1 KB 提升到 4 KB，消除每次请求的 `HTTP_HEADER: Buffer length is small` 告警；网易云 Cookie 约 864 字节，原先会被拆分发送。


## v2.6 播放与界面完善

- **歌词单行居中**：正在播放页只显示当前一句，不显示上一句/下一句，也不显示翻译；第一句时间戳之前直接显示第一句，不再显示“暂无歌词”。空白时间戳（如 `[00:35.60]`）不产生空白歌词，上一句保持到下一个非空时间戳。
- **音质徽标显示实际格式**：统一为 `采样率/位深度`，例如 `44.1kHz/16bit`、`96kHz/24bit`、`192kHz/24bit`。
- **本地内嵌信息**：MP3 支持 ID3v2.3/v2.4 的 UTF-8/UTF-16/Latin-1 标题、艺术家、专辑、APIC 封面、USLT/TXXX 歌词；FLAC 支持 Vorbis Comment 与 PICTURE 封面、LYRICS 歌词。侧载 `.lrc` 仍作为后备。
- **高解析度音频流畅播放**：解码任务与 I2S 写入任务分离，通过 512 KB PCM 环形缓冲重叠解码和播放；96/192 kHz、24-bit FLAC 实测时钟稳定在 1.000x。
- **音量条**：调节音量时屏幕右侧显示垂直音量条和数值，1.6 秒后自动隐藏。
- **封面占位图标**：无封面、加载中或加载失败时，专辑封面区域显示 `ri-fill/music.svg` 音乐图标。
- **输入法**：关闭词语联想；候选栏改为 4 个加宽候选格，减少中文词组被截断；中文标签按 UTF-8 正确显示。


## v2.7 切换与显示修正

- **歌曲切换即时刷新**：换歌/切轨时重建界面后强制一次全屏刷新，清除上一首残留的标题、封面、歌词像素，避免重叠。
- **艺术家滚动**：作者/专辑文字过长时使用循环滚动，不再以省略号截断。
- **颜色回退**：移除封面和模糊背景的 RGB565 抖动，恢复直接 RGB565 转换，回到偏色处理之前的色彩表现。
- **大封面 FLAC 兼容**：本地 FLAC 送给解码器前会跳过 PICTURE/VORBIS 等元数据块，只保留 fLaC + STREAMINFO，避免内嵌大封面导致 `Search overlimited 512000` 解码失败；界面仍从原文件读取封面和歌词。


## v2.8 歌词翻译与封面兼容

- **剔除歌词翻译**：支持同一时间戳的“原文 + 翻译”双行格式，第二条自动丢弃；支持 `原词（翻译：...）`、`原词(翻译:...)` 等行内格式，自动截断翻译并保留原文。全角/半角括号、冒号均兼容。
- **空白歌词**：空白时间戳不生成歌词行，上一句保持到下一个非空时间戳。
- **全/半角符号**：字体同时覆盖全角与半角标点；全角字符按 16 px、半角按字体自身宽度显示，行内混排不再被错误截断。
- **大尺寸内嵌封面**：本地 FLAC 中 4000×4000 的封面会通过 TJPGD 1/8 缩放解码为 500×500，再生成 336×336 背景和 84×84 专辑图，避免因内存不足退回占位图标。
- **封面加载策略**：有封面时显示真实封面；只有封面正在解析/下载或确实不存在时，才临时显示 `ri-fill/music.svg` 音乐图标。
- **切歌立即切换界面**：本地换歌时先刷新到新歌的标题/占位封面，再解析内嵌封面和歌词，避免旧界面停留过久。


## v2.9 专辑封面颜色修正

- TJPGD 的 “RGB888” 实际按 **B,G,R** 顺序输出；此前直接当作 RGB 使用，导致专辑封面红/蓝互换（红色显示为蓝、黄色显示为蓝绿）。
- 缩放 JPEG 解码的回调现在逐像素交换 R/B，再生成 RGB565 专辑图和模糊背景；UI 色块和文字不受影响。


## v3.0 全屏防撕裂

- 显示驱动改为 **240×240 全屏双缓冲 + full refresh**：LVGL 先渲染完整一帧，再通过一次 SPI DMA 传输整屏，不再用 8 行局部条带刷新。
- 所有页面、列表滚动、歌词滚动、封面旋转/渐变动画都走全屏刷新，避免滚动过程中的横向撕裂和旧像素残留。
- 大封面解码改为按 MCU 直接采样到 512×512，不再使用 TJPGD 的 1/8 输出路径（该路径在当前版本不会生成 RGB 数据，会产生撕裂/花屏）。
- TJPGD 输出按 BGR 处理并交换 R/B，封面颜色与 UI 色块一致。
- 首次解析 4000×4000 内嵌封面需要数秒，期间显示音乐图标；完成后显示正常封面。


## v3.1 动态模糊

- 全屏 flush 时加入时间域帧混合：新帧 81% + 上一帧 19%，静态画面会自动收敛，滚动文字/页面切换/封面旋转会产生短拖影，使 30 fps 动画看起来更平滑。
- 动态模糊在 RGB565 原生缓冲上执行，之后再做 SPI 字节交换，不影响颜色顺序。
- 实际 USB 摄像头截图确认：主页列表、播放页标题/艺术家/歌词/封面显示正常，无条带撕裂。

---

## 致谢

- [**Suxiaoqinx/Netease_url**](https://github.com/Suxiaoqinx/Netease_url) —— 网易云音乐无损解析（MIT License）。本项目的网易云接口调用、Cookie 扫码登录、音质解析与下载思路参考了该项目，特此鸣谢。
- 感谢该项目作者 Suxiaoqinx 及所有贡献者。
