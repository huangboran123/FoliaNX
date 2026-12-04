# FoliaNX — 辞曲新境 · Nintendo Switch 原生音乐平台

面向 Nintendo Switch（Atmosphère / hbmenu）的原生多音源沉浸式歌词音乐播放器，UI 架构与全屏视觉体验直接移植自开源项目 [Folia (`chthollyphile/folia-major`)](https://github.com/chthollyphile/folia-major)，并遵循 **完全零后端、Switch 本机直连** 原则以 C++17 从零重构。

## 核心架构特性

1. **完全无后端、Switch 原生直连**
   - **本地 SD 曲库**：扫描 `sdmc:/music`（可自定义），借助 FFmpeg `libavformat` 统一读取 MP3 / FLAC / AAC / M4A / OGG / OPUS / WAV / ALAC 的元数据、内嵌封面与内嵌歌词，自动挂载同目录 `.lrc` / `.yrc` / `.qrc` / `.ttml`。
   - **网易云音乐原生直连**：完全在 Switch 本地使用 `mbedTLS` 实现 **WEAPI & EAPI（AES-128-CBC/ECB + RSA-1024 + MD5）** 协议加密，通过 `switch-curl` 直接连接官方接口，支持扫码登录（本机渲染二维码）、账号歌单、每日推荐、热歌探索、全站搜索、音质降级取流与 YRC 逐字歌词。
   - **QQ 音乐匿名直连**：直连 `u.y.qq.com/cgi-bin/musicu.fcg`（纯 JSON POST），支持公开搜歌与榜单探索。
   - **Navidrome / OpenSubsonic 原生直连**：可选连接自建曲库（标准 `/rest/*` + `md5(password+salt)`）。
   - **AMLL TTML DB 在线逐字歌词**：直连 `https://api.amll.dev/v1/lyrics/*` 自动补全高质量逐字歌词、翻译、罗马音与对唱分轨。
   - **本机加密保险箱**：登录凭据与 Cookie 使用 `AES-256-GCM + PBKDF2-SHA256` 加密保存在 `sdmc:/switch/FoliaNX/vault.fnx`。

2. **FFmpeg + libnx `audren` 原生音频管线**
   - 独立音频解码/渲染线程，支持自定义 `libcurl` HTTP Range 流式缓冲与快速拖动跳转。
   - 全程掌握 48kHz 立体声浮点 PCM：提供毫秒级精准播放时钟（逐字歌词零漂移）、实时 256 点 FFT 频谱与低/中/高频能量包络、10 段 Biquad EQ、轻量 Schroeder 混响、黑胶底噪、磁带抖动（Wow/Flutter）以及双音轨平滑 Crossfade。

3. **直接移植 Folia 的沉浸式 UI 与 OpenGL 60fps 歌词舞台**
   - **首页曲库 (`Home`)**：跟随专辑主色调流动的流体底色、极简顶栏音源/导航胶囊、探索/本地/网易云/QQ/搜索/扫码登录/设置视图，以及底部紧凑浮动胶囊播放条。
   - **全屏歌词舞台 (`Visualizer Stage`)**：OpenGL Shader 渲染多色球流体渐变背景（`Fluid` / `Monet` / 胶片微粒 / 鼓点能量呼吸）+ 4 套 Folia 经典舞台主题（**经典 Classic**、**流光 Lumiere**、**浮名 Fume**〔衬线体〕、**云阶 Partita**），支持逐字高亮扫光与弹簧平滑滚动。
   - **标志性右下角悬浮面板 (`UnifiedPanel`)**：复刻 Folia `PanelShell + SongHeader + TabDock` 玻璃态浮层，支持一键切换 `封面 / 视觉与音效 / 播放队列 / 歌词匹配 / 账号`。
   - **Switch 专属增强**：完整 Joy-Con / Pro 手柄 + 掌机触屏操作，以及基于 `lblSwitchBacklightOff/On` 的掌机暗屏省电听歌模式。

## 工程目录

- `core/`：平台无关的纯 C++17 核心层（数据模型、歌词解析、封面取色、FFT/DSP、网易云 WEAPI/EAPI、QQ/Navidrome/AMLL/本地音源、AES-GCM 保险箱），可在 PC 端独立做离线单元测试。
- `app/`：Switch 应用层（`FFmpeg + libnx audren` 音频引擎、OpenGL 流体着色器、Borealis + NanoVG 移植的 Folia 全套界面）。
- `resources/shaders/`：OpenGL 动态流体背景着色器。
- `switch/`：devkitA64 + Borealis + FFmpeg Switch 交叉编译配置。

## 构建参考

### PC 核心离线测试
```bash
cmake -S . -B build-host
```

### Switch NRO 交叉编译（devkitPro / WSL）
```bash
cmake -S switch -B build-switch \
  -DCMAKE_TOOLCHAIN_FILE=switch/switch-toolchain.cmake \
  -DFOLIANX_BOREALIS_DIR=/mnt/e/MyProject/SwitchHomeBrew/.build-tools/quarkdrive-nx/borealis/source \
  -DMEDIA_PORTLIBS=/opt/qdnx-media/opt/devkitpro/portlibs/switch \
  -DGLFW_PORTLIBS=/opt/qdnx-borealis/opt/devkitpro/portlibs/switch \
  -DFOLIANX_FONTS_DIR=/mnt/e/MyProject/SwitchHomeBrew/.build-tools/fonts
```
