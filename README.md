# 网易云音乐 · ESP32-S3 有线播放器

基于 **ESP32-S3-N16R8 + PCM5102A + 1.54" 240×240 ST7789 + SD 卡 + 五向开关** 的高保真有线网络播放器。

工程目录：`C:\Users\ExpiredWolf\VS_Code_Project\Netease_Player`

- 已按 ESP-IDF **v6.1-beta1** 编译通过并烧录到 **COM6**
- 已用 `Netease_url` 项目中的 Cookie 验证账号、歌单、收藏、每日推荐、搜索、无损 FLAC / MP3 播放
- Wi-Fi 最多保存 8 个网络，按最近成功连接顺序优先尝试；密码错误/AP 不在线自动切换下一个
- 联入 Wi-Fi 后自动开启 **局域网调试后台**，内置 **网易云扫码登录窗口**，也可直接粘贴 Cookie（输入时自动验证账号/会员等级）
- 硬件端支持 **退出登录**，永久清除 Cookie（NVS 标记，重启不会回退到内置 Cookie）
- 支持 **jymaster 母带音质 192 kHz / 24-bit FLAC**，PCM5102A 输出
- 固件大小约 **4.99 MB**，app 分区 6 MB，剩余约 21%

---

## v2.0 改造摘要（LVGL 彩色 UI）

> 下面的旧 OLED 接线/UI 章节保留作历史参考；实际固件已切换到 ST7789 + LVGL。

- **显示**：1.54" 240×240 ST7789 IPS，SPI，LVGL 9.3，彩色圆角卡片 UI
- **字体**：Flash 内置 16px 常用汉字字库 + 扩展字库（日/韩/俄/特殊符号，2bpp）；SD 卡放完整 `full.ttf`，通过 TinyTTF 按需加载
- **中文输入**：26 键 / 9 键；全拼、小鹤双拼、词组上屏、词语联想；候选来自 SD 词库
  - `中`：中文/英文切换
  - `拼`：全拼/小鹤双拼切换
  - `K9`：切换到 9 键；9 键界面 `AB` 返回 26 键
  - 左右键在每行首尾循环
- **封面/歌词**：播放页显示专辑封面；LRC 实时歌词，接口有 `yrc` 时解析逐字时间
- **下载**：按当前音质下载到 `SD:/Music/Netease_Download`，写 MP3 ID3v2.4 或 FLAC Vorbis Comment + PICTURE，并生成同名 `.lrc`
- **本地播放**：递归扫描 SD 卡 MP3/FLAC，支持 44.1/48/96/192 kHz、16/24-bit
- **SD**：SDMMC 1-bit，FAT32/exFAT，最大 2 TB；LVGL 通过 POSIX FS 读取字库/图片
- **按键**：五向开关 + BACK/PREV/PLAY/NEXT/FAV；输入法候选行用 UP 进入、左右选择、CENTER 上屏

### v2.0 接线

| 模块 | 信号 | ESP32-S3 |
|---|---|---|
| ST7789 | SCLK | GPIO38 |
| ST7789 | MOSI/SDA | GPIO39 |
| ST7789 | CS | GPIO40 |
| ST7789 | DC | GPIO41 |
| ST7789 | RST | GPIO42 |
| ST7789 | BLK | GPIO47（LEDC PWM） |
| SD | CLK | GPIO8 |
| SD | CMD | GPIO9 |
| SD | D0 | GPIO16（原 PREV 按键，PREV 改用五向左键） |
| PCM5102A | BCK | GPIO5 |
| PCM5102A | LRCK | GPIO6 |
| PCM5102A | DIN | GPIO7 |
| PCM5102A | SCK/MCLK | GPIO4（模块 SCK 接地时可不接） |
| PCM5102A | XSMT | GPIO1 |
| 五向开关 | UP/DOWN/LEFT/RIGHT/CENTER | GPIO10/11/12/13/14 |
| 按键 | BACK/PLAY/NEXT/FAV | GPIO15/17/18/21（PREV 用五向左键） |

> GPIO38–42 是 JTAG 引脚，用作 LCD 后片上 JTAG 不可用；USB-Serial/JTAG 控制台仍可用。
> 如果 1.54" 模块没有 CS，把 CS 接 GND，并在 `main/board.h` 调整。

### SD 卡内容

把 `sd_card/` 下的内容复制到 SD 卡根目录：

```text
fonts/full.ttf
ime/char_dict.txt
ime/phrase_dict.txt
ime/assoc.txt
ime/shuangpin_xiaohe.txt
Music/Netease_Download/
```

详见 `sd_card/README.md`。没有 SD 卡时仍可正常显示常用中文、联网播放；完整字库、中文词库、下载和本地播放需要 SD 卡。

---

## 1. 功能

| 功能 | 说明 |
|---|---|
| 在线搜索 | 屏幕键盘输入英文/拼音，例如 `daoxiang`、`zhoujielun`；网易云支持拼音搜索 |
| 我喜欢 | 读取账号“我喜欢的音乐”歌单，200+ 首实测 |
| 我的歌单 | 自建 + 收藏歌单，共 25 个实测 |
| 每日推荐 | 通过 weapi 拉取每日 30 首推荐 |
| 收藏/取消收藏 | `FAV` 按键调用 `weapi/radio/like`，实时更新心形图标 |
| 音质 | 标准 128k / 极高 320k / 无损 FLAC / Hi-Res / 母带 jymaster (192 kHz / 24-bit)；自动降级；下一首生效 |
| 位深 | 解码 16/24/32-bit 自适应，24-bit 数据以 32-bit I2S 左对齐输出，不截断成 16-bit |
| 退出登录 | 设置 → 退出登录，确认后永久清除 Cookie，账号/歌单/喜欢列表同步清空 |
| 播放 | MP3 / FLAC 流式解码，32-bit I2S 输出，MCLK 256fs（192k 用 128fs） |
| 控制 | 五向开关 + BACK / PREV / PLAY / NEXT / FAV 五个按键 |
| 配网 | 首次开机或全部网络连接失败自动开热点；最多保存 8 个 Wi-Fi，自动按最近连接顺序尝试 |
| 局域网后台 | 连上 Wi-Fi 后访问 `http://<设备IP>/`，查看网络/账号/播放器/内存状态，可刷新账号 |
| 扫码登录 | 后台 `/login` 内嵌网易云二维码登录窗口，扫码确认后自动提取 `MUSIC_U` 并立即生效 |
| Cookie 直填 | `/login` 支持粘贴 Cookie，输入时自动请求验证并显示昵称、UID、会员等级与到期时间；点击保存后立即生效 |
| OLED | SSD1306 128×64，全中文 + 日文假名 + 全 CJK 字体，滚动标题、进度、音量、心形 |
| 状态 | Wi-Fi 信号、时间、账号、播放状态、错误提示 |

---

## 2. 硬件清单

- ESP32-S3-N16R8 开发板（16 MB Flash + 8 MB Octal PSRAM）
- PCM5102A I2S DAC 模块（带 3.5mm 输出或 LOUT/ROUT 焊盘）
- 0.96" 128×64 I2C OLED（SSD1306，地址 0x3C 或 0x3D）
- 五向导航开关（5 个方向独立引脚，公共端接地）
- 5 个轻触按键
- 3.5mm 耳机座 / 功放板（可选，见第 4 节）
- 杜邦线、USB 数据线

> ESP32-S3-N16R8 的 GPIO26～37 被 Octal PSRAM/Flash 占用，本工程不使用这些脚。

---

## 3. 接线

### 3.1 PCM5102A（I2S DAC）

| ESP32-S3 | PCM5102A | 说明 |
|---|---|---|
| 3V3 | VIN | 若模块明确标注 5V 输入且自带 LDO，可接 5V；逻辑仍为 3.3V |
| GND | GND / AGND | 必须共地 |
| GPIO4 | SCK | MCLK，256×fs（44.1k 时 11.2888 MHz） |
| GPIO5 | BCK | 位时钟 |
| GPIO6 | LRCK | 左右声道时钟 |
| GPIO7 | DIN | 音频数据 |
| GPIO1 | XSMT | 软静音，高电平解除静音；固件控制 |
| GND | FMT | I2S Philips 格式 |
| GND | DEMP | 关闭去加重 |
| GND | FLT | 普通滤波器延迟 |
| — | LOUT | 左声道线路输出 |
| — | ROUT | 右声道线路输出 |

注意：

- 如果模块的 **SCK 已经用跳线接地**（使用内部 PLL），则**不要**再接 GPIO4；两种时钟方式只能选一种。
- PCM5102A 是 **线路输出（约 2.1 Vrms）**，不是耳机功放。直接接 32Ω 耳机声音会偏小、失真；请接有源音箱，或加一级耳机功放（TPA6132A2 / MAX97220 / PAM8403 等）。
- 模拟输出建议使用屏蔽线，LOUT/ROUT 与 GND 双绞；DAC 电源脚附近加 100 µF + 100 nF。
- 追求更高音质可用独立低噪声 3.3V LDO 给 DAC 供电，数字地与模拟地在 DAC 附近单点连接。

### 3.2 OLED（I2C）

| ESP32-S3 | OLED | 说明 |
|---|---|---|
| 3V3 | VCC | 3.3V |
| GND | GND | |
| GPIO8 | SDA | 400 kHz，模块自带上拉 |
| GPIO9 | SCL | |

- 默认地址 **0x3C**，固件也会探测 **0x3D**。
- 如果显示整体左/右偏移 2 像素，说明是 **SH1106** 而非 SSD1306：把 `main/board.h` 中 `OLED_SH1106` 改为 `1` 后重新编译。
- 上电日志若出现 `no SSD1306 found`，先检查 SDA/SCL 是否接反、模块是否 3.3V 供电。

### 3.3 五向开关（导航）

五向开关通常有 5 个方向脚 + 1 个公共脚：

| 五向开关 | ESP32-S3 |
|---|---|
| COM / 公共端 | GND |
| UP | GPIO10 |
| DOWN | GPIO11 |
| LEFT | GPIO12 |
| RIGHT | GPIO13 |
| CENTER / OK | GPIO14 |

- 固件使用内部上拉，按下为低电平。
- 若你的模块是“模拟摇杆”（X/Y 两个电位器 + 按键），本工程不能直接使用，需要改成 5 个独立方向开关或修改输入驱动为 ADC。

### 3.4 独立按键

按键一端接 GPIO，另一端接 GND：

| 按键 | ESP32-S3 | 功能 |
|---|---|---|
| BACK | GPIO15 | 返回 / 取消 |
| PREV | GPIO16 | 上一首 |
| PLAY | GPIO17 | 播放 / 暂停 |
| NEXT | GPIO18 | 下一首 |
| FAV | GPIO21 | 收藏 / 取消收藏 |

- 内部上拉，按下为低；可选在每个按键并联 100 nF 到 GND 作硬件消抖。

### 3.5 接线示意图

```
                    ESP32-S3-N16R8
                 ┌─────────────────┐
   USB ──────────┤ USB             │
                 │ 3V3 ────────────┼──── PCM5102A VIN
                 │ GND ────────────┼──── PCM5102A GND / AGND
                 │ GPIO4 ──────────┼──── PCM5102A SCK  (MCLK)
                 │ GPIO5 ──────────┼──── PCM5102A BCK
                 │ GPIO6 ──────────┼──── PCM5102A LRCK
                 │ GPIO7 ──────────┼──── PCM5102A DIN
                 │ GPIO1 ──────────┼──── PCM5102A XSMT
                 │ 3V3 ────────────┼──── OLED VCC
                 │ GND ────────────┼──── OLED GND
                 │ GPIO8 ──────────┼──── OLED SDA
                 │ GPIO9 ──────────┼──── OLED SCL
                 │ GPIO10..14 ─────┼──── 五向开关 UP/DOWN/LEFT/RIGHT/CENTER
                 │ GPIO15..18,21 ──┼──── BACK/PREV/PLAY/NEXT/FAV → GND
                 └─────────────────┘
```

---

## 4. 音频输出方案

PCM5102A 输出的是 **line level**：

- **有源音箱 / 功放**：LOUT、ROUT、GND 直接接功放输入即可。
- **耳机**：推荐加耳机功放，例如：
  - TPA6132A2 模块（3.3V，直接驱动 16～32Ω）
  - MAX97220 模块
  - PAM8403（适合小音箱，不适合高阻抗耳机）
- 接线：PCM5102A LOUT → 功放 IN L，ROUT → IN R，GND 共地；功放输出接 3.5mm 耳机座。
- 不建议把 8Ω 扬声器直接接 LOUT/ROUT。

---

## 5. 编译与烧录

环境：ESP-IDF v6.1-beta1（本机 `C:\esp\v6.1-beta1\esp-idf`），目标 `esp32s3`。

```powershell
C:\esp\v6.1-beta1\export.ps1
cd C:\Users\ExpiredWolf\VS_Code_Project\Netease_Player
idf.py set-target esp32s3      # 首次
idf.py build
idf.py -p COM6 flash
idf.py -p COM6 monitor
```

- 当前串口为 **COM6**（ESP32-S3 原生 USB Serial/JTAG）。
- 若使用 CH343/UART 转接板，可把 `sdkconfig` 的控制台改为 UART0（GPIO43/44），烧录端口用 COM5；本工程已分别验证两种连接。
- `sdkconfig.defaults` 已配置 16 MB QIO Flash、8 MB Octal PSRAM @80 MHz、USB Serial/JTAG 控制台、6 MB app 分区。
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
- 密码：`netease123`
- 浏览器打开：`http://192.168.4.1`
- 在网页中填写：
  - Wi-Fi 名称 / 密码（2.4 GHz，ESP32-S3 不支持 5 GHz）
  - 网易云 Cookie（留空则保留当前 Cookie）
  - 默认音质
- 保存后设备自动重启并连接；新网络会插入保存列表首位。重复保存同一 SSID 会更新密码。
- 要添加第二个网络：正常联网后进入“设置 → 配网”，再用手机保存另一个 Wi-Fi。

OLED 会显示热点名、密码和管理地址。

### 6.2 Cookie

- 构建时会把 `main/cookie.txt` 嵌入固件，作为首次启动的 Cookie。
- 配网页面填写的 Cookie 会保存到 NVS，优先级高于嵌入值，**不需要重新编译**。
- 获取 Cookie：电脑浏览器登录 `music.163.com` → F12 → Network → 刷新 → 复制任意请求的 `Cookie`。
- 无损 / Hi-Res 需要黑胶 VIP；母带 jymaster 还需要对应更高会员权益；不可用时固件会自动降级。
- Cookie 属于敏感信息，请勿把本项目（含 `main/cookie.txt`）公开上传。

### 6.3 局域网调试后台 / 网易云扫码登录

设备连接 Wi-Fi 后，应用会自动在 **80 端口**启动局域网后台：

- 地址：`http://<设备IP>/`
- IP 可在 OLED「设置 → 关于」查看，或串口日志中查找：
  `web: LAN dashboard: http://192.168.9.103/`
- 当前示例：`http://192.168.9.103/`（DHCP 地址可能变化）
- 后台内容：
  - Wi-Fi：IP、SSID、RSSI、已保存网络数（/8）、运行时间
  - 网易云：账号昵称、UID、Cookie 是否配置及长度、音质
  - 播放器：状态、进度、音量、歌曲 ID、错误信息
  - 系统：内部 RAM、PSRAM、固件信息
  - 按钮：刷新账号资料、进入扫码登录

#### 直接输入 Cookie

`http://<设备IP>/login` 页面下半部分提供 Cookie 输入框：

- 粘贴 `MUSIC_U=...; __csrf=...` 后，输入框**上方**会自动显示验证状态
- 验证成功后显示：账号昵称、UID、会员等级（如 `黑胶VIP Lv.5`）和到期日期
- 点击“验证并保存 Cookie”后写入 NVS，并立即刷新设备账号；不会回显在后台其他页面
- 如果设备刚执行了“退出登录”，粘贴新 Cookie 会解除清除标记

#### 扫码登录流程

1. 打开 `http://<设备IP>/login`
2. 页面自动向网易云 eapi 请求 `unikey`，由 ESP32 本机生成二维码（SVG）
3. 用网易云音乐 App 扫码，并在手机上确认登录
4. 后台轮询状态：`801` 等待扫码 → `802` 已扫码待确认 → `803` 登录成功
5. 设备从 `Set-Cookie` 提取 `MUSIC_U` / `__csrf`，先验证账号，再保存到 NVS
6. 立即通知应用刷新账号、歌单、喜欢列表，无需重启

> 这是**设备本机生成的网易云扫码登录窗口**，不是嵌入官方网页的 iframe。官方网页禁止跨域嵌入，且浏览器 Cookie 无法直接交给 ESP32；本方案直接调用官方 QR 登录 eapi，登录结果和 Cookie 会直接落在设备上，功能等价且更可靠。

#### 安全说明

- 后台没有登录认证，仅应在可信局域网内使用，**不要**把 80 端口映射到公网。
- Cookie 只保存在 ESP32 的 NVS 中，网页只显示长度，不显示明文。
- 二维码有有效期；过期后点击“刷新二维码”。

#### 后台接口

| 方法 | 路径 | 用途 |
|---|---|---|
| GET | `/` | 调试后台页面 |
| GET | `/api/status` | 设备/网络/账号/播放器 JSON |
| GET | `/login` | 扫码登录页面 |
| POST | `/api/login/start` | 生成二维码 unikey |
| GET | `/api/login/status?key=...` | 轮询扫码状态 |
| GET | `/login/qr.svg?key=...` | 本机生成二维码 SVG |
| POST | `/api/login/validate` | 验证 Cookie，返回昵称/UID/会员等级/到期时间（不保存） |
| POST | `/api/login/cookie` | 验证并保存 Cookie，立即刷新账号 |
| POST | `/api/account/refresh` | 重新拉取账号/歌单/喜欢 |

---

## 7. 操作说明

### 主页

```
我喜欢的音乐
我的歌单
每日推荐
搜索
正在播放
设置
```

- 五向开关上下移动，中心/右进入，BACK/左返回。

### 歌曲列表

- 上下选择，中心/右播放，BACK/左返回。
- 播放时当前歌曲右侧显示播放图标。

### 正在播放

| 按键 | 功能 |
|---|---|
| CENTER / PLAY | 暂停 / 继续 |
| LEFT / RIGHT | 上一首 / 下一首 |
| PREV / NEXT | 上一首 / 下一首 |
| UP / DOWN | 音量 +/− 5 |
| FAV | 收藏 / 取消收藏 |
| BACK | 返回上一页 |

- 标题和歌手过长时自动跑马灯。
- 顶部显示心形（收藏状态）、当前音质、Wi-Fi 信号。

### 搜索键盘

- 4×10 键盘，方向键移动，中心确认。
- `SP` 空格，`DL` 删除，`CL` 清空，`OK` 搜索。
- 支持拼音/英文，例如 `daoxiang`、`zhoujielun`；中文输入法不在本机实现。
- 搜索结果中选择歌曲播放；BACK 返回键盘。

### 设置

- 音质：标准 / 极高 / 无损 / Hi-Res / 母带 jymaster（下一首生效）。
- 音量：左/右调整。
- 配网：启动配网热点（保存后自动重启）。
- 刷新资料：重新拉取账号 / 歌单 / 喜欢列表。
- 退出登录：CENTER 进入确认页，再按 CENTER 永久清除 Cookie；BACK 取消。
- 关于：IP、账号、固件信息。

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
  web_server.c/.h     局域网调试后台、状态 API、内嵌扫码登录页、QR SVG
  http_util.c/.h      esp_http_client 封装（Cookie、UA、Referer、重定向、响应头回调）
  audio_player.c/.h   HTTP 流、环形缓冲、FLAC/MP3 解码、I2S、音量
  wifi_manager.c/.h   STA 连接、自动重连、SNTP、AP 配网
  portal.c/.h         配网网页、扫描、Cookie 保存、Captive DNS
  ssd1306.c/.h        SSD1306/SH1106 I2C 驱动、帧缓冲
  input.c/.h          10 键扫描、20 ms 消抖、长按重复
  config_store.c/.h   NVS（Wi-Fi、Cookie、音量、音质）
  board.h             全部引脚定义
  fonts/              自动生成的 6×12 / 8×16 ASCII + 12×12 / 16×16 CJK
  cookie.txt          嵌入固件的 Cookie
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

## 9. 已实测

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
- 扫码登录接口：`POST /api/login/start` 成功生成 unikey
- 二维码：`GET /login/qr.svg` 返回 6 KB 左右的 SVG
- 轮询：`GET /api/login/status` 返回 `{"code":801,"ok":true}` 等待扫码
- 账号刷新：`POST /api/account/refresh` 返回成功并更新账号状态
- 803 成功后的 Cookie 保存逻辑已实现，需用手机实际扫码确认完成最终一步
- 硬件退出登录实测：按键进入设置 → 退出登录 → 确认后 `cookie_len=0`、账号状态为未登录，重启也不会回退到内置 Cookie；随后通过局域网 Cookie 输入恢复账号成功

> UI 通过帧缓冲 ASCII 预览检查了字体、图标颜色、选中行反色、键盘、进度条和布局，并在实际 SSD1306 上点亮。

---

## 10. 常见问题

| 现象 | 检查 |
|---|---|
| `OLED not found` | SDA/SCL、3.3V、地址 0x3C/0x3D；SH1106 改 `OLED_SH1106` |
| 屏幕偏移 2 像素 | 模块是 SH1106，改 `main/board.h` |
| 没有声音 | SCK/MCLK 是否接对；SCK 是否被跳线接地；XSMT 是否为高；FMT 是否接地；DAC 是否共地 |
| 声音小/失真 | PCM5102A 是线路输出，接耳机功放或有源音箱 |
| 连不上 Wi-Fi | 仅支持 2.4 GHz；企业认证/网页认证网络不支持；重新配网 |
| Cookie 失效 | 用配网页面更新 Cookie；无损需要黑胶 VIP |
| 某首歌失败 | 版权/会员限制，固件会尝试降级音质；仍失败则跳过 |
| 无法搜索中文 | 本机无中文输入法，用拼音（如 `daoxiang`）或英文 |
| 播放卡顿 | 检查 2.4 GHz 信号/RSSI；无损 FLAC 需要约 1–2 Mbps 稳定带宽 |
| 播放速度不对 | 固件已校验 I2S BCLK/采样率，并在每首切换；查看串口 `I2S clock` 和 `audio clock aligned` 日志 |
| 暂停后仍显示暂停 | 已修复 PLAYER_PAUSED 状态切换；确保固件为最新版本 |
| 无法滚动长歌单 | 每歌单最多显示 500 首，超出部分未加载 |
| 打不开局域网后台 | 确认手机/电脑与设备在同一网段；用 OLED 或串口日志中的当前 IP；端口 80 |
| 扫码后后台无反应 | 保持 `/login` 页面打开以轮询；检查设备能否访问 `music.163.com`；二维码过期后刷新 |
| 扫码成功但账号未更新 | 后台点“刷新账号资料”，或等几秒自动同步 |

---

## 11. 限制与说明

- 只支持顺序播放/上一首/下一首，**不做拖动 seek**（流式 FLAC/MP3 无索引）。
- 局域网后台是 HTTP 且无认证，请只在可信局域网使用；不要暴露到公网。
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
quality <0..4>         0标准 1高 2无损 3Hi-Res 4母带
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
