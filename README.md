# 浮叶音乐（FoliaNX）— 辞曲新境 · Nintendo Switch 原生音乐平台

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/Platform-Nintendo%20Switch-E60012.svg)](https://github.com/huangboran123/FoliaNX/releases)
[![Release](https://img.shields.io/github/v/release/huangboran123/FoliaNX)](https://github.com/huangboran123/FoliaNX/releases/latest)

面向 Nintendo Switch（Atmosphère / hbmenu）的原生多音源沉浸式歌词音乐播放器。项目以开源作品 [Folia (`chthollyphile/folia-major`)](https://github.com/chthollyphile/folia-major) 为视觉与交互蓝本，遵循 **零自建后端、Switch 本机直连** 原则，使用 C++17 从零重构为包含 **前台主程序 (`FoliaNX.nro`) + 后台音频系统模块 (`folia-sys` / `exefs.nsp`) + 游戏内浮层 (`FoliaNX.ovl`)** 的完整三位一体方案。

---

## 核心亮点

- **三位一体运行形态**：支持前台 60fps 沉浸式播放、游戏过程中 Atmosphère 后台持续听歌（独立调节音乐与游戏混音音量），以及 Tesla / Ultrahand 游戏内侧边控台（支持 48×48 圆角专辑封面与随封面平滑变化的动态主题配色）。
- **零后端四大直连音源**：支持 **本地 SD 曲库**、**网易云音乐**、**QQ 音乐** 与 **Navidrome / OpenSubsonic**，全部协议加解密与扫码鉴权均在 Switch 本机完成，无需部署中转服务器。
- **全格式逐字歌词体系**：原生解析 **AMLL TTML / 网易云 YRC / QQ QRC / Enhanced LRC / LRC**，自动通过 **AMLL TTML DB** 补全逐字时间轴、翻译、罗马音与左右对唱分轨。
- **沉浸式 OpenGL 舞台与交互**：完整 1:1 复刻上游 `folia-major` **全部 18 套全屏歌词舞台主题** 与 **6 套无分支优化的 OpenGL 3.30 动态背景着色器**（含 5 款 Paper Shaders 风格 `Nomand` 材质滤镜、独立 Pass 2 GPU `Sora` 150 星图与 SD/URL 自定义壁纸）、5 级 Dual-Kawase Bloom 与后处理特效、封面 6 桶 Median-cut 实时取色、日/夜双配色体系、3D CoverFlow 封面流、共享元素转场动画与 Switch 风格程序化交互音效。
- **双模无缝音频引擎**：检测到后台 `folia-sys` 时自动接管播放且退出 NRO 不中断音乐；独立运行时平滑回退前台 `FFmpeg + audren` 引擎，享有 10 段 Biquad EQ、混响、黑胶/磁带质感、平滑 Crossfade 与 256 点 FFT 实时频谱。
- **本机加密凭据保险箱**：账号 Cookie、虚拟设备参数与用户偏好使用 **PBKDF2-HMAC-SHA256 + AES-256-GCM** 加密存储于 `sdmc:/switch/FoliaNX/vault.fnx`，前台与后台共享读写。

---

## 技术架构

### 整体分层与三形态协同

FoliaNX 采用 **“1 套平台无关 C++17 核心库 + 3 大 Switch 原生运行形态”** 的分层架构：

```mermaid
flowchart TB
    subgraph Core["core/ 平台无关 C++17 核心层"]
        direction LR
        Sources["四大音源适配器<br/>Local / Netease / QQ / Navidrome"]
        Lyrics["歌词与视觉算法<br/>TTML/YRC/QRC/LRC · AMLL · Median-cut"]
        AudioDSP["音频算法与安全<br/>10段EQ / 混响 / FFT · AES-256-GCM 保险箱"]
        Proto["IPC 协议定义<br/>bg_ipc.hpp (folia:bg, IPC v2)"]
    end

    subgraph App["app/ 前台主程序 — FoliaNX.nro"]
        UI["Borealis + NanoVG UI<br/>3D CoverFlow / GridMap / UnifiedPanel / 18套舞台"]
        GL["OpenGL 3.30 FBO 流体背景<br/>640x360 无分支着色器"]
        FrontAudio["独立模式音频管线<br/>FFmpeg + HTTP Range + audren (音乐/音效双Voice)"]
    end

    subgraph Sys["sysmodule/ 后台系统模块 — folia-sys (exefs.nsp)"]
        SysCtrl["BgController 队列与歌词调度<br/>Title ID: 42000000000F011A · 3 MiB 静态堆"]
        SysNet["SwitchNativeHttpClient<br/>精简 BSD Socket + HOS 系统 ssl"]
        SysAudio["BgAudioEngine 轻量解码<br/>MP3/FLAC/WAV/OGG/AAC/M4A/ALAC/Opus/AIFF → audout"]
        GameMix["游戏音量混音<br/>pmdmnt + aud:a / audout:a 短连接"]
    end

    subgraph Ovl["overlay/ 游戏内浮层 — FoliaNX.ovl"]
        OvlPanel["侧边控制面板 (448x720)<br/>48x48 圆角封面 · 动态配色 · 播控 / 双音量 / 循环 / 本地库"]
    end

    Storage[("SD 卡持久化<br/>vault.fnx (AES-256-GCM)<br/>bg_state.json · sdmc:/music")]

    Core --> App
    Core --> Sys
    Proto --> Ovl

    App -- "CMIF/HIPC (folia:bg)<br/>未启用时回退内置引擎" --> Sys
    Ovl -- "CMIF/HIPC (folia:bg)<br/>最多 4 并发会话" --> Sys
    App <--> Storage
    Sys <--> Storage
```

### 三大运行形态设计要点

1. **前台主程序 `FoliaNX.nro`（`app/` + `switch/`）**
   - 基于 `xfangfang/borealis` + NanoVG + OpenGL 3.30 构建。
   - **双模音频自动协商**（`app/source/folia_app.cpp`）：启动时探测 `folia:bg` 服务。若后台服务在线，则同步队列/状态并将播控、进度、音量、音质与歌词偏移委托给 `folia-sys`，退出 NRO 或切回游戏时仅断开会话不中断音乐；若未启用后台模块（纯 NRO 或模拟器环境），自动回退至内置 `FFmpeg + audren` 引擎。
2. **后台音频系统模块 `folia-sys` / `exefs.nsp`（`sysmodule/`）**
   - 无头系统进程（`AppletType_None`），运行于 **CPU Core 3**，采用固定 **3.0 MiB 静态堆** 以严格契合 Atmosphère 系统内存池预算，零依赖 FFmpeg / libcurl / Borealis。
   - **轻量网络栈（`SwitchNativeHttpClient`）**：懒初始化精简 BSD Socket（约 400 KiB 传输缓冲）并直接复用 Horizon OS 系统 `ssl` 服务（支持 TLS 1.0–1.3、HTTP/1.1、`chunked`、3xx 重定向与流式回调），进程内零 TLS 内存占用。
   - **轻量音频引擎（`BgAudioEngine`）**：集成 `dr_mp3` / `dr_flac` / `dr_wav` / `stb_vorbis` / FAAD2 / Apple ALAC / libopus / minimp4 及内置 AIFF 解析，魔数探测格式，覆盖 **MP3 / FLAC / WAV / OGG Vorbis / Opus / AAC(ADTS) / M4A(AAC) / ALAC / AIFF**；网络错误与非网络失败（版权/会员受限、直链失效、不支持的格式等）分开上报，界面给出真实原因而非一律“网络异常”；采用 **单连接持续流式异步预读（512 KiB 环形缓冲）** 与 **4×4096 帧 `audout` 硬件缓冲**，音频线程提权至优先级 32 并启用 `-O2` 编译，消除在线与本地播放卡顿。遇到 Navidrome 原始流返回 `m4a/aac/alac/opus` 时，自动切换服务端 320kbps MP3 转码流保证可播性。
   - **前景游戏音量独立调节**：剥离至独立低优先级工作线程，通过 `pmdmntGetApplicationProcessId` 获取当前前景游戏 PID，采用短连接调用 `aud:a`（HOS ≥ 11.0.0）或 `audout:a`（旧固件）调节游戏主音量，避免影响音频线程或长期独占单客户端音频控制服务。
   - **断点状态持久化**：播放队列（上限 256 首）、音乐/游戏音量与循环模式自动写入 `sdmc:/switch/FoliaNX/bg_state.json`。
3. **游戏内浮层 `FoliaNX.ovl`（`overlay/`）**
   - 基于内置 `libtesla`，30fps RGBA4444 轻量软绘，遵循标准单图层模式确保虚拟系统（emuMMC）高稳定性。
   - 提供 **448×720 侧边控制面板**，经 IPC v2 接收 **48×48 专辑封面缩略图与封面主题色**，进度条、播放/暂停按钮与音乐音量条随当前封面色动态平滑过渡。

### 进程间通信（CMIF / HIPC）

定义于 `core/include/folia/bg_ipc.hpp`，通过 Nintendo Switch 原生 `smRegisterService` / `svcReplyAndReceive` 实现：

- **Title ID**：`0x42000000000F011A`｜**服务名**：`folia:bg`｜**协议版本**：`2`｜**最大并发会话**：`4`
- **共享状态快照 `BgStatus`**：固定尺寸 POD 结构（`HipcMapAlias | Out` 传输），同步播放状态、循环模式、音源/音质、进度/总时长、音乐/游戏音量、**四路实时音频能量（`bass/mid/high/rms`，供前台舞台同步律动）**、曲目元数据、封面主题色与缩略图数据及实时歌词行。
- **核心控制指令（`BgCmdId`）**：涵盖版本/状态查询（`GetApiVersion`、`GetStatus`）、JSON 队列读写（`SetQueueJson` / `GetQueueJson`，支持最高 512 KiB / 256 首曲目）、封面缩略图读取、播控（`PlayPause`、`SetPaused`、`Stop`、`NextTrack`、`PrevTrack`、`PlayIndex`、`SeekSeconds`）、混音与偏好（`SetMusicVolume`、`SetGameVolume`、`SetLoopMode`、`SetAudioQuality`、`SetLyricOffsetMs`）以及维护指令（`ReloadVault`、`LoadLocalLibraryAndPlay`、`QuitService`）。

### 前台音频与 OpenGL 渲染管线

- **双线程独立音频引擎（`app/source/audio_engine.cpp`、`core/source/dsp_engine.cpp`）**：
  - **解码线程**：本地文件走 FFmpeg `libavformat`/`libavcodec`；在线 HTTPS 流经自定义 `HttpRangeAvio`（`libcurl` 256 KiB Range 预取）解码并经 `libswresample` 统一转为 48kHz 立体声 float32，写入无锁 SPSC 环形缓冲区（65,536 帧 ≈ 1.36s）。
  - **输出与 DSP 线程**：基于 libnx `audren`/`audrv` 分配双独立 Voice：
    - **Voice 0（音乐流）**：4×1024 帧缓冲，支持 0–4s 等功率余弦/正弦 **Crossfade**，串行通过 10 段 Peaking Biquad EQ（31Hz–16kHz, ±12dB）→ 磁带 Wow/Flutter 微延迟调制 → Freeverb 4-Comb + 2-Allpass 混响 → 黑胶粉红底噪与爆音 → 256 点 Hann 窗 Radix-2 FFT（32 段对数频谱与三频能量）→ `tanh` 软限幅转 S16，同时以精准输出帧计数驱动零漂移逐字歌词时钟。
    - **Voice 1（UI 交互音效）**：独立常驻，4×512 帧（≈10.7ms 延迟），运行零外部音频资源的 8 复音程序化合成器 `UiSfxMixer`（内置焦点切换、确认、返回、翻页、舞台进出、滑块刻度等 9 种 Switch 风格音效）。
- **OpenGL 3.30 离屏渲染与多语种排版**：
  - 动态背景着色器在 640×360 RGBA8 FBO 上以 60fps 运行并桥接为 NanoVG 图像；`fluid_bg.frag` 采用 **完全无分支单出口（branchless single-exit）** 实现，避免 Mesa Nouveau (`gm107`) 生成 Maxwell `PRET/RET` 导致实机卡顿或模拟器崩溃，初始化失败时自动回退 NanoVG 径向渐变。
  - 封面在后台线程解码（`stb_image` + FFmpeg `AV_CODEC_ID_WEBP` 兜底，64 项 LRU 缓存）并在 32×32 下采样网格上运行 **6 桶 Median-cut**（Switch 端 <2ms），提取 7 色动态调色板平滑驱动界面色调。
  - RomFS 内嵌 `NotoSansSC.ttf`、`NotoSerifSC.ttf` 与 `NotoSansKR.ttf`，同时串联 Switch 系统共享字体回退链（韩/繁/简/日/拉丁/符号），完整显示中日韩多语种歌词。

---

## 功能模块详解

### 1. 四大零后端直连音源（`core/source/*_source.cpp`）

| 音源 | 核心文件 | 认证 / 登录方式 | 曲库、检索与取流能力 | 歌词来源 |
| :--- | :--- | :--- | :--- | :--- |
| **本地 SD 曲库** | `local_source.cpp` | 免登录，递归扫描 `sdmc:/music` | 前台 FFmpeg 支持 `mp3/flac/m4a/aac/ogg/opus/wav/alac/wma`（后台 `folia-sys` 支持 `mp3/flac/wav/ogg`）；自动读取标签、内嵌封面、按专辑/目录分组与本地搜索 | 同名外挂歌词（`.ttml > .yrc > .qrc > .lrc`）→ 音频内嵌 `LYRICS/USLT` → 在线 AMLL / 网易云补全 |
| **网易云音乐** | `netease_source.cpp`<br>`netease_crypto.cpp` | 本机 `mbedTLS` 实现 **WEAPI（双层 AES-128-CBC + RSA-1024）与 EAPI（MD5 + AES-128-ECB）**；支持 **App 扫码登录**（`qrcodegen` 本机绘制二维码）与 **Cookie / `MUSIC_U` 手动导入** | 官方四大榜单（热歌/飙升/新歌/原创）、推荐歌单、全站搜索；登录后同步我喜欢、自建/收藏歌单、收藏专辑、每日推荐；支持 **Hi-Res → FLAC → 320k → 128k** 自动降级并标识试听片段 | EAPI 直取 **YRC 逐字歌词**（回退 LRC）并自动合并翻译（`tlyric`）与罗马音（`romalrc`） |
| **QQ 音乐** | `qq_source.cpp` | 本机 `mbedTLS` 虚拟 Android 设备并引导 **QIMEI/QIMEI36**；支持 **手机 QQ 官方扫码（ptlogin + OAuth2）**、**手机微信官方扫码（qrconnect 长轮询）** 与 **手动 Cookie 导入**，支持凭据静默刷新 | 官方榜单、推荐歌单广场、全站搜索；登录后同步我喜欢、自建/收藏歌单、收藏专辑与每日 30 首；双段文件名 `UrlGetVkey`（Android 主通道 + WebPlayer 回退），支持 **FLAC → MP3 320k → MP3 128k → M4A** 自动降级及 60s 试听兜底 | `GetPlayLyricInfo` 解析 Base64 **QRC / LRC**、翻译与罗马音 |
| **Navidrome / OpenSubsonic** | `navidrome_source.cpp` | 标准 Subsonic v1.16.1 `/rest/*` + 10 位随机盐 `md5(password + salt)` Token；支持配置地址/账号/密码与连通性测试 | 歌单浏览、全库搜索（`search3.view`）、动态封面；支持 `raw` 原始无损或 `128k/320k MP3` 转码流（后台遇不支持格式自动切 320k MP3） | `getLyricsBySongId.view` 结构化歌词 |

### 2. 歌词解析与在线补全链（`lyric_parser.cpp`、`amll_lyrics.cpp`、`music_source.cpp`）

- **全格式解析**：支持 **AMLL TTML**（逐字、翻译、罗马音、v1/v2/v1000 对唱分轨）、**网易云 YRC**、**QQ QRC**、**Enhanced LRC** 与 **标准 LRC**（含 `[offset:]` 与多时间戳行）。
- **四级自动补全策略（`OmniSourceRegistry::resolveBestLyrics`）**：原生逐字歌词 → **AMLL TTML DB（`api.amll.dev`）** 按平台 ID 或歌名/歌手自动升级 → 保留原生逐行歌词 → 本地无歌词曲目联网通过网易云搜索补全。
- **播放细节**：450ms 容差翻译/罗马音对齐、前奏（≥3s）与间奏（≥5s）进度提示、±100ms 步进手工偏移微调。

### 3. 视觉舞台、首页与悬浮面板（`app/source/*_view.cpp`）

- **18 套全量 1:1 对齐 Folia 歌词舞台主题（`lyric_stage_view.cpp` / `lyric_stage_phase2.cpp` / `lyric_stage_phase3.cpp`）**：
  1. **经典 · Classic**：左侧专辑封面 + 实时频谱丝带，右侧弹簧阻尼逐字扫光歌词。
  2. **浮名 · Fume**：整曲编舞杂志画幅 + 2D 弹簧相机 + 大号衬线字（`NotoSerifSC`）与四芒星火花。
  3. **绘光 · Lumiere**：10 套体积光场光学机位（`lightFieldShader`）+ 5 级 Dual-Kawase HDR Bloom。
  4. **云阶 · Partita**：交错乐章布局 + `GlowWord` 三态弹簧词池 + 十字建筑参考线。
  5. **心象 · Cadenza**：二维星丛排布 + 暖金光环律动与词块绽放。
  6. **时计 · Pendolo**：程序化机械制表齿轮/游丝表盘 + 真实鼓面物理形变 + 放射弧形歌词轮盘。
  7. **倾诉 · Tilt**：1~4 行概率排版 + 斜体亮蓝错落大字 + 逐字脉冲。
  8. **群唱 · Cappella**：多角色矢量头像与贴纸 + 左右交替弹性聊天气泡（原生适配对唱分轨）。
  9. **花火 · Hanabi**：上升式夜空烟花舞台 + 段落切换转场（升空/闪白/绽放）+ 节拍礼花。
  10. **隐喻 · Metaphor**：2-Pass GPU 墨汁/网点/砂纸显影 + 副歌黑白反色与镜头切入。
  11. **回环 · Claddagh**：180° 环形弹簧轨道歌词与双环律动。
  12. **莫奈 · Monet**：印象派杂志海报构图 + 封面色块错峰入场与实时频谱。
  13. **静止 · Still**：零着色器极简省电纯色舞台，专注歌词阅读。
  14. **商籁 · Sonnet**：现代杂志 MG PV + GPU 桶形镜头畸变/RGB 色散/重拍撕裂故障与矢量图标弹入。
  15. **凝彩 · Tempera**：多色系水粉画纸画布 + 节拍驱动墨彩飞溅与厚涂画框排版。
  16. **镜台 · Diorama**：3D 透视水镜着色器地板 + 6 组鼓点扩散水纹 + 空间悬浮景片脉冲。
  17. **雾笺 · Nebbia**：物理凝雾玻璃雨夜/梦海光斑着色器 + 随歌词进度滑动的指尖擦雾聚光灯与哈气绽放。
  18. **町景 · Machi**：多层次日系夜街视差剪影 + 连续慢速漫游 + 随节拍呼吸的路灯与霓虹灯牌。
- **6 套动态背景引擎（`BackgroundStyle`）**：`Fluid 流体`、`Latent 几何浮影`、`Monet 莫奈柔雾`、`Nomand 材质滤镜`（支持 `FlutedGlass` / `Dithering` / `PaperTexture` / `HalftoneDots` / `LensDistortion` 5 款滤镜切换）、`Sora 星空夜幕`（Pass 2 GPU 150 星图）、`Custom 自定义壁纸`（支持 SD 卡图片与网络 URL），完整适配 **暗夜 / 日间柔光（Daylight）** 双主题，并支持基于 FBO 的 GPU `softFocus` 平滑转场。
- **沉浸式首页与交互组件**：顶栏 5 页签导航、**3D CoverFlow 封面流**、**4 列 GridMap 网格总览**、共享元素封面飞行转场动画、右下角玻璃态 **UnifiedPanel**（`封面 / 视效 / 队列 / 歌词 / 账号` 5 页签）、平台快切气泡 `SwitcherPill`，以及基于 `lblSwitchBacklightOff/On` 的掌机熄屏省电听歌模式。

### 4. 安全存储与离线单元测试

- **加密保险箱（`core/source/crypto_vault.cpp`）**：采用 `"FNXV"` 魔数（兼作 AAD）+ 16B 随机盐 + 12B 随机 IV + 16B GCM Tag 格式，经 **PBKDF2-HMAC-SHA256（60,000 次迭代）** 派生密钥后以 **AES-256-GCM** 落盘至 `sdmc:/switch/FoliaNX/vault.fnx`。
- **主机端 CTest 单元测试（`core/tests/`）**：包含 `folia_test_lyrics`（LRC/YRC/TTML 解析与时间查询）、`folia_test_netease_crypto`（MD5/WEAPI/EAPI 加密向量）、`folia_test_color_dsp`（Median-cut/环形缓冲/10 段 EQ/混响/FFT）与 `folia_test_sources`（MockHttpClient 音源接口解析）共 4 套离线测试。

---

## 操作说明

### 前台主程序（`FoliaNX.nro`）

同时支持 Joy-Con / Pro 手柄及 Switch 1280×720 原生直读触屏（点击、滑动列表、拖拽进度条）与系统软键盘搜索：

| 按键 | 首页 / 详情 / 设置 | 全屏歌词舞台（Stage） | 悬浮面板（UnifiedPanel） |
| :--- | :--- | :--- | :--- |
| **A** | 确认 / 打开歌单 / 播歌并进舞台 | 播放 / 暂停 | 激活当前项 / 取消扫码 |
| **B** | 返回上一级 | 返回首页 | 关闭悬浮面板 |
| **X** | 打开系统软键盘搜索当前音源 | 打开搜索 | 打开搜索 |
| **Y** | 打开 / 关闭右下角悬浮面板 | 打开 / 关闭悬浮面板 | 关闭悬浮面板 |
| **↑ / ↓** | 封面流：↑开 GridMap / ↓开平台切换；列表：上下移动 | 音乐音量 ±5% | 上下选择菜单/队列项 |
| **← / →** | 封面流/网格切卡片；设置切换左右栏 | 快退 / 快进 5 秒 | 切换面板 5 个 Tab |
| **L / R** | 切换顶栏一级页签（网易云/QQ/本地/Navidrome/设置） | 上一曲 / 下一曲 | — |
| **ZL / ZR** | `ZL` 切二级页签；`ZR` 进入全屏歌词舞台 | 切换上一套 / 下一套歌词舞台主题 | — |
| **L3 / R3** | `L3` 开关 4 列 GridMap；`R3` 网易云/QQ 互切 | — | — |
| **-（Minus）** | 掌机熄屏 / 亮屏省电听歌（任意键或触屏唤醒） | 掌机熄屏 / 亮屏 | 掌机熄屏 / 亮屏 |
| **+（Plus）** | 退出应用（启用 `folia-sys` 时后台音乐继续播放） | 退出应用 | 退出应用 |

### 游戏内浮层（`FoliaNX.ovl`）

- **侧边控制面板**：显示 48×48 圆角专辑封面与封面动态主题色；`↑/↓` 切换功能区（播控 / 音乐音量 / 游戏音量 / 循环模式 / 载入本地曲库），`←/→` 选按钮、快进退 10 秒、按 5% 调音量或切选项，`A` 确认，`X` 快捷下一首，`Y` 在进度条与按钮间切换，`B` 返回；亦支持直接触屏点击与拖拽。

---

## 仓库目录结构

```text
FoliaNX/
├── CMakeLists.txt              # PC 主机端 core 库与 4 项 CTest 离线测试配置
├── core/                       # 平台无关 C++17 核心库
│   ├── include/folia/          # 数据模型、音源接口、歌词、取色、DSP、保险箱、IPC 协议 (bg_ipc.hpp)
│   ├── source/                 # 四大音源、WEAPI/EAPI、AMLL、歌词解析、FFT/DSP、AES-GCM 实现
│   └── tests/                  # 4 套 PC 端离线单元测试
├── app/                        # Switch 前台主程序源码（Borealis + NanoVG + FFmpeg + audren + OpenGL）
├── sysmodule/                  # Atmosphère 后台常驻音频服务 (folia-sys, Title ID 42000000000F011A)
│   ├── folia-sys.json          # NPDM 权限与系统内存池配置
│   ├── toolbox.json            # Ultrahand 系统模块管理器元数据
│   ├── include/folia/sys/      # 后台控制器、轻量解码引擎、HOS 原生 HTTP/TLS 客户端头文件
│   └── source/                 # CMIF IPC 服务端、多格式轻量解码播放与 aud:a 游戏混音实现
├── overlay/                    # Tesla / Ultrahand 游戏内浮层 (FoliaNX.ovl)
├── resources/shaders/          # OpenGL 3.30 无分支流体背景着色器 (fluid_bg.vert / .frag)
├── switch/                     # devkitA64 工具链与 FoliaNX.nro 交叉编译配置
├── third_party/                # 内置第三方库（nlohmann/json, qrcodegen, dr_libs, stb, faad2, alac, opus, minimp4, libtesla）
├── art/                        # 应用图标 (256x256 JPEG)
├── tools/                      # make_icon.py / package.py (校验打包) / install_to_sd.ps1 (一键装卡)
├── HOME-MENU.md                # Switch HOME 主界面桌面图标创建说明
└── README.md
```

---

## 参考实现来源与第三方依赖

### 1. 设计、视觉与协议参考来源

以下开源项目与公开规范为 FoliaNX 的视觉架构、协议对接与算法设计提供了核心参考，对应逻辑均已在 C++17 中独立重写：

| 参考来源 | 参考内容与项目内对应位置 |
| :--- | :--- |
| **[Folia (`chthollyphile/folia-major`)](https://github.com/chthollyphile/folia-major)** | UI 视觉架构与交互蓝本：全部 18 套歌词舞台主题、6 套背景引擎（含 5 款 Paper Shaders 滤镜）、整曲编舞引擎、UnifiedPanel、3D 封面流与 GridView、SwitcherPill、日/夜配色体系、Folium 2 音源抽象及图标几何规范（`app/source/*.cpp`、`tools/make_icon.py`） |
| **`qq-music-api` (v3.3.9)** | QQ 音乐协议对接参考：Android QIMEI 引导、手机 QQ / 微信扫码登录、认证曲库与每日推荐、双段文件名 `UrlGetVkey` 取流降级规则（`core/source/qq_source.cpp`） |
| **[AMLL / AMLL TTML DB](https://api.amll.dev)** | Apple Music-like Lyrics TTML 逐字歌词规范与在线歌词补全接口（`core/source/amll_lyrics.cpp`、`core/source/lyric_parser.cpp`） |
| **[OpenSubsonic / Subsonic API v1.16.1](https://opensubsonic.netlify.app/)** | Navidrome `/rest/*` REST 接口、加盐 MD5 鉴权与结构化歌词规范（`core/source/navidrome_source.cpp`） |
| **Freeverb** | 4 路 Comb + 2 路 Allpass 质数延迟立体声混响拓扑结构（`core/source/dsp_engine.cpp`） |
| **Switch Horizon OS / [wiliwili](https://github.com/xfangfang/wiliwili)** | 9 种程序化 UI 交互音效听感设计（`app/include/folia/app/ui_sfx.hpp`）与 Joy-Con 图标视觉风格参考 |
| **Atmosphère / Tesla & Ultrahand 生态** | `exefs.nsp` 系统模块 NPDM、`toolbox.json` 规范及侧边浮层控制卡片布局思路（`sysmodule/`、`overlay/`） |

### 2. 直接集成与链接的第三方开源库

#### 仓库内置（`third_party/`）
| 组件 | 版本 / 路径 | 许可证 | 用途 |
| :--- | :--- | :--- | :--- |
| **[nlohmann/json](https://github.com/nlohmann/json)** | v3.12.0 (`third_party/nlohmann/json.hpp`) | MIT | JSON 解析与序列化 |
| **[QR Code generator library (C)](https://github.com/nayuki/QR-Code-generator)** | `third_party/qrcodegen.c/.h` | MIT | 网易云本机扫码二维码矩阵生成 |
| **[dr_libs](https://github.com/mackron/dr_libs)** | `dr_mp3` v0.7.5 / `dr_flac` v0.13.5 / `dr_wav` v0.14.7 | Unlicense / MIT-0 | `folia-sys` 后台轻量音频解码 |
| **[stb](https://github.com/nothings/stb)** | `stb_image` v2.32 / `stb_vorbis` v1.25 / `stb_truetype` | Public Domain / MIT | 封面与二维码解码、后台 OGG 解码、浮层字形光栅化 |
| **[libtesla](https://github.com/WerWolv/libtesla)** + **[Ultrahand 扩展](https://github.com/ppkantorski/Ultrahand-Overlay)** | `third_party/libtesla/` | GPL-2.0 | `FoliaNX.ovl` 游戏内浮层框架与动态图层切换 |
| **[FAAD2](https://github.com/knik0/faad2)** | v2.11.4 (`third_party/faad2/`) | GPL-2.0+（非 GPL 用途受限） | `folia-sys` 后台 AAC / M4A / ADTS 解码（含 SBR/PS，浮点模式） |
| **[Apple ALAC](https://github.com/macosforge/alac)** | `third_party/alac/` | Apache-2.0 | `folia-sys` 后台 ALAC 无损解码 |
| **[libopus](https://github.com/xiph/opus)** | v1.5.2 (`third_party/opus/`) | BSD-3-Clause | `folia-sys` 后台 Ogg Opus 解码（纯 C 浮点路径，无 intrinsics） |
| **[minimp4](https://github.com/lieff/minimp4)** | `third_party/minimp4/` | CC0 / Public Domain | `folia-sys` 后台 MP4/M4A 封装解复用（AAC / ALAC 采样定位） |

#### Switch 交叉编译外部依赖与字体
- **UI 与渲染（仅前台）**：[xfangfang/borealis](https://github.com/xfangfang/borealis)（含 NanoVG、Yoga、fmt、Tweeny、MaterialIcons）、`glfw3`、`EGL`、`Mesa/drm_nouveau`、`freetype`、`harfbuzz`、`fribidi`
- **多媒体与网络**：`FFmpeg`（`libavformat`、`libavcodec`、`libswresample`、`libavutil` + `dav1d`/`libwebp`/`libpng`/`zlib`/`bz2`，仅前台）、`libcurl`（仅前台）、`mbedTLS`（前台全量、后台仅 `mbedcrypto`）、`devkitPro / devkitA64 / libnx`
- **内嵌字体（SIL OFL）**：`NotoSansSC.ttf`、`NotoSerifSC.ttf`、`NotoSansKR.ttf`

---

## 构建、测试与打包

### 1. PC 主机端离线构建与单元测试

```bash
cmake -S . -B build-host
cmake --build build-host -j
ctest --test-dir build-host --output-on-failure
```

> 如主机已安装 `libcurl` / `mbedTLS`，可附加 `-DFOLIANX_ENABLE_CURL=ON -DFOLIANX_ENABLE_MBEDTLS=ON`。

### 2. Switch 三大组件交叉编译（devkitPro / Linux 或 WSL）

预先安装 `devkitA64`、`libnx`、Switch portlibs，并准备好 `xfangfang/borealis` 源码目录与 Noto 字体目录：

```bash
# 1) 前台主程序 FoliaNX.nro
cmake -S switch -B build-switch \
  -DCMAKE_TOOLCHAIN_FILE=switch/switch-toolchain.cmake \
  -DFOLIANX_BOREALIS_DIR=/path/to/borealis \
  -DMEDIA_PORTLIBS=/path/to/media-portlibs \
  -DGLFW_PORTLIBS=/path/to/glfw-portlibs \
  -DFOLIANX_FONTS_DIR=/path/to/fonts
cmake --build build-switch -j

# 2) 后台音频系统模块 exefs.nsp (folia-sys)
cmake -S sysmodule -B build-sysmodule \
  -DCMAKE_TOOLCHAIN_FILE=switch/switch-toolchain.cmake \
  -DFOLIANX_BOREALIS_DIR=/path/to/borealis \
  -DMEDIA_PORTLIBS=/path/to/media-portlibs
cmake --build build-sysmodule -j

# 3) 游戏内浮层 FoliaNX.ovl
cmake -S overlay -B build-overlay \
  -DCMAKE_TOOLCHAIN_FILE=switch/switch-toolchain.cmake
cmake --build build-overlay -j
```

### 3. 校验与打包 SD 卡发布包

```bash
python tools/package.py build-switch/FoliaNX.nro \
  --sysmodule build-sysmodule/exefs.nsp \
  --overlay build-overlay/FoliaNX.ovl \
  --borealis-dir /path/to/borealis \
  --fonts-dir /path/to/fonts
```

打包脚本会校验 `NRO0/ASET/NACP/Icon/RomFS`、`PFS0` 与 `.ovl` 文件头，并在 `dist/` 生成 `FoliaNX-Switch.zip` 与 `SHA256SUMS.txt`。

---

## 实机安装与部署

### 1. 安装到 Switch SD 卡

- **Windows 一键脚本（推荐）**：插入 SD 卡后在项目根目录执行（省略 `-DriveLetter` 可交互选择盘符，脚本会自动解压、创建 `music` 目录并校验 `FoliaNX.nro` 的 SHA-256）：
  ```powershell
  .\tools\install_to_sd.ps1 -DriveLetter G
  ```
- **手动安装**：将 `dist/FoliaNX-Switch.zip` 直接解压覆盖至 Switch SD 卡根目录，本地音乐放入 `sdmc:/music/`。

安装完成后 SD 卡目录结构如下：

```text
sdmc:/
├── switch/
│   ├── FoliaNX/
│   │   ├── FoliaNX.nro          # 前台主程序
│   │   ├── licenses/            # 第三方开源许可证
│   │   ├── vault.fnx            # [运行期生成] AES-256-GCM 加密凭据与偏好设置
│   │   └── bg_state.json        # [运行期生成] 后台队列、混音音量与循环模式状态
│   └── .overlays/
│       └── FoliaNX.ovl          # Tesla / Ultrahand 游戏内侧边控制浮层
├── atmosphere/
│   └── contents/
│       └── 42000000000F011A/    # folia-sys 后台音频系统模块
│           ├── exefs.nsp
│           ├── toolbox.json     # Ultrahand 系统模块开关识别
│           └── flags/
│               └── boot2.flag   # 开机自启标志
└── music/                       # 本地 SD 曲库目录（可选同名 .ttml/.yrc/.qrc/.lrc）
```

### 2. 启动与使用建议

- **推荐以完整应用模式启动**：在 Switch 主界面**按住 `R` 键打开任意已安装游戏（Title Override）**进入 Homebrew Menu 再启动 **浮叶音乐**，以获得完整内存、稳定 60fps OpenGL 渲染及系统软键盘支持。
- **启用后台听歌与游戏内浮层**：需使用 Atmosphère 并安装 **Ultrahand Overlay**（或 Tesla Menu + `nx-ovlloader`）。重启主机后 `boot2.flag` 会自动启动 `folia-sys`，也可在 Ultrahand → 系统模块中免重启启停「浮叶音乐 后台播放」。
- **创建 HOME 主界面图标**：如需直接从 Switch 桌面启动，可参阅 [HOME-MENU.md](HOME-MENU.md) 使用本机 **Sphaira**（`Install Forwarder`）或 PC 端 **NTON** 生成快捷入口；后续更新仅需覆盖 `sdmc:/switch/FoliaNX/FoliaNX.nro`。

---

## 开源协议、隐私与免责声明

- **开源协议**：本项目基于 **[GNU General Public License v3.0 (GPL-3.0)](LICENSE)** 开源（完整兼容内置 `libtesla` 的 GPL-2.0+、`FAAD2` 的 GPL-2.0+、后台链接的 `borealis` / `mbedTLS` / `ALAC` Apache-2.0、`libopus` BSD-3-Clause 及 `FFmpeg` 依赖）。
- **隐私安全**：本项目为纯本地客户端，所有在线音源请求均由 Switch 直接与对应平台官方接口或用户自建 Navidrome 通信，不经任何第三方中转服务器；个人登录凭据仅加密存放于本机 SD 卡的 `vault.fnx`。
- **合规与免责**：本项目仅供个人学习、研究与自用，请遵守各音乐平台服务条款与当地版权法规，切勿用于任何商业用途或绕过付费版权限制。
- **第三方许可证**：仓库及发布包中所使用的第三方开源组件均遵守各自原许可证（详见 `third_party/` 与发布包内 `licenses/` 目录）。

---

## AI 生成声明

> **说明**：本项目的所有工作（包括架构设计、源码实现、构建脚本与说明文档）均由 AI 生成。
