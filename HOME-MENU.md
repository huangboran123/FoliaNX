# 在 Nintendo Switch 上安装与启动 浮叶音乐（FoliaNX）

## 方式一：SD 卡解压即用（推荐）

1. 将 `FoliaNX-Switch.zip` 直接解压到 Switch SD 卡根目录。
2. 确认文件位于以下路径：
   ```text
   sdmc:/switch/FoliaNX/FoliaNX.nro
   ```
3. 如需播放本地无损或 MP3 音乐，将音频文件（及可选同名 `.lrc` / `.yrc` / `.ttml` 歌词）放入：
   ```text
   sdmc:/music/
   ```
4. 在 Switch 上**按住 R 键打开任意已安装游戏（应用模式 / Title Override）**进入 Homebrew Menu，启动 **浮叶音乐**。
   > 建议使用应用模式（非相册 Applet 模式）运行，可获得完整可用内存、流畅的 60fps OpenGL 流体渲染与系统软键盘搜索体验。

## 方式二：在 Switch HOME 菜单创建图标入口（可选）

本发布包提供原生 `.nro` 程序（不含也不依赖任何主机密钥）。如需在 HOME 主界面直接点击图标启动：

- **使用 Sphaira（本机直接创建）**：打开 Sphaira → Homebrew 列表选中 **浮叶音乐** → 按 **X** → 选择 **Install Forwarder** → 确认后即可返回 HOME 菜单直接启动。
- **使用 NTON（PC 本地生成转发 NSP）**：
  ```powershell
  nton build "E:/MyProject/SwitchHomeBrew/FoliaNX/dist/FoliaNX.nro" --sdmc "/switch/FoliaNX/FoliaNX.nro"
  ```
- 后续升级只需覆盖 `sdmc:/switch/FoliaNX/FoliaNX.nro`，无需重建桌面入口。
