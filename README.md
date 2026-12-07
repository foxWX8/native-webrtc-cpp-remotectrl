# RemoteCtrl — 纯 C++20 原生 WebRTC 远程桌面系统

一套**完全不依赖 Qt** 的高性能 Windows 远程桌面控制客户端与跨平台高并发 WebSocket 信令服务端，专为低延迟远程办公与**远程视频剪辑**场景打造。

- **原生 Windows 客户端 (`RemoteCtrl_rtc.exe`)**：100% 纯 `C++20` + `Win32` + `DirectComposition` + `D3D11` + `WebView2` + `libwebrtc` 打造，**零 Qt / 零第三方桌面框架依赖**；采用 Google Gemini 风格界面（支持浅色 / 深色 / 跟随系统主题），内置多分辨率高清应用图标与 D3D11 60fps 硬件合成零遮挡悬浮控制栏。
- **跨平台高并发服务端 (`remote_signaling_server`)**：基于 `Boost.Asio` + `Boost.Beast` 实现标准 **RFC 6455 WebSocket (`ws://`)** 与免安装浏览器远控入口（`/rc`），在 Windows 自动启用 **IOCP**、在 Linux 自动启用 **`epoll`** 多核 Worker 线程池与 64 路缓存行对齐分片表，轻松支撑高并发长连接。

---

## 直接下载使用（免安装、免编译）

前往本仓库右侧 **[Releases](../../releases)** 页面下载最新版免安装压缩包（例如 **`RemoteCtrl-v2.1.5-win64.zip`**）：

1. 解压后直接双击运行 **`RemoteCtrl_rtc.exe`**（支持 Windows 10 / 11 64 位系统，利用系统内置 Microsoft Edge WebView2 Runtime，无需额外安装运行库）。
2. 打开左侧栏 **“设置与诊断”** 配置你自己的服务器：
   - **局域网 / 本机快速联调**：直接运行压缩包内的 `start_signaling_server.bat`（默认监听 `0.0.0.0:8001`），客户端填写宿主机局域网 IP 与端口 `8001` 点击 **“保存并连接”**。
   - **跨公网异地远控**：将 `remote_signaling_server` 部署至你的云服务器，并在服务端通过环境变量配置你的 **STUN / TURN (coturn)**，客户端只需填写信令服务器地址即可自动继承服务端下发的穿透配置（也可在客户端本地自定义覆盖）。

---

## 核心特性

- **视频编解码优先 H.265（HEVC）**：客户端与新版浏览器均优先协商 **`video/H265`（HEVC）** 硬件编解码（同等 2K/4K 清晰度下码率降低 35%~45%），对端不支持时自动无感回退 `H.264 -> VP9/VP8`。
- **60fps 无缝实时切换 & 多屏秒切**：内置 `720p30`、`720p60`、`1080p30`、`1080p60`、`2K30`、`2K60`、`4K30` 档位；切换 30/60 帧或切换显示器时底层自动热替换 DXGI 采集器与轨道（`RTCRtpSender::set_track`），无需重协商、不黑屏。
- **剪辑级高保真立体声 + 双向语音交流**：
  - 被控端默认通过 **WASAPI Loopback** 采集原声无损立体声系统音频（256 kbps Opus，关闭语音降噪/回声滤镜），完整还原 Premiere / DaVinci / 剪映等时间线声音；
  - 支持 **`共享系统声音` / `系统声音 + 麦克风对话` / `仅麦克风对话` / `静音`** 四种模式实时热切换，双方可边剪辑边实时全双工语音沟通。
- **浏览器免安装直连远控（`/rc`）**：客户端主页点击 **“生成网页远控链接”** 即可一键生成带 30 分钟动态口令的专属链接（`http://<你的服务器>:8001/rc#id=...&key=...`），对方在任意电脑/平板浏览器打开链接即可直接观看桌面并远程控制，支持键鼠操作、声音/麦克风开关、画质切换、聊天与 50 MB 文件互传。
- **精准网络路由识别（`LAN` / `P2P` / `TURN`）**：基于实际活动候选对与网段自动识别 **局域网直连（`LAN`）**、**公网打洞直连（`P2P`）** 与 **中继转发（`TURN`）**；当打洞失败自动回退至 `TURN` 中继时，远控画面上方会弹出自动渐隐的非阻塞提示条。
- **全焦点键鼠控制与三通道数据隔离**：
  - 支持 Win32 原生窗口与 WebView2 焦点兜底双通道物理扫描码转发，完整支持主键盘、小键盘与视频剪辑组合快捷键；
  - `ctl`（可靠有序）承载控制信令、双向纯文本剪贴板与实时聊天；`rt`（无序零重传）承载高频鼠标移动与滚轮消除队头阻塞；`file`（二进制流）支持 **50 MB 以内文件** 16 KB 分片背压直传至 `Downloads\RemoteCtrl`。
- **受控安全与联系人管理**：支持 30 秒倒计时交互授权弹窗、受信任白名单、无人值守开关、实时撤销键鼠/剪贴板权限、全局紧急释放热键 **`Ctrl + Shift + X`**，以及侧栏**在线联系人一键刷新与离线缓存清理**。

---

## 服务端部署指南（Linux / Windows）

### 1. Linux 云服务器编译与运行（推荐 Ubuntu 22.04 / 24.04）

服务端仅依赖 C++20 编译器与 Boost 1.80+ 头文件（`libboost-dev`），**零图形库依赖**：

```bash
sudo apt update && sudo apt install -y build-essential cmake libboost-dev

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target remote_signaling_server -j2

# 可选：通过环境变量配置 STUN / TURN（服务端会自动下发给客户端与网页端）
export REMOTE_STUN_URL="stun:<你的服务器IP>:3478"
export REMOTE_TURN_URL="turn:<你的服务器IP>:3478"
export REMOTE_TURN_USERNAME="<你的TURN用户名>"
export REMOTE_TURN_PASSWORD="<你的TURN密码>"

# 启动高并发 epoll WebSocket 信令与网页端服务（可选 --secret 开启 HMAC-SHA256 鉴权）
./build/remote_signaling_server --host 0.0.0.0 --port 8001 --threads 8 --max-conns 100000
```

健康检查与网页端入口：
```bash
curl http://127.0.0.1:8001/health
# 浏览器访问: http://<你的服务器IP>:8001/rc
```

### 2. Windows 编译全部目标（原生客户端 + 服务端 + 测试集）

环境要求：Visual Studio 2022/2026（MSVC C++20）、CMake 3.24+、Ninja、`Boost 1.80+`、`libwebrtc` x64 开发包（**无需安装 Qt**）。

```powershell
cmake -S . -B build/win64-release -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DBOOST_ROOT="C:/path/to/boost_1_89_0" `
  -DREMOTE_WEBRTC_ROOT="C:/path/to/libwebrtc-x64-release"

cmake --build build/win64-release --parallel
```

---

## 目录结构

```text
src/
 ├─ core/        # EventLoop、Logger、Result、ConfigStore 基础库
 ├─ platform/    # Win32 SendInput 注入、WASAPI 系统内录、剪贴板、DWM 窗口样式
 ├─ signaling/   # 跨平台 Boost.Beast WebSocket 服务端 (IOCP/epoll)、内嵌网页端与异步客户端
 ├─ rtc/         # PeerSession (Perfect Negotiation / H.265)、ChannelRouter、FileChannel、统计采集
 ├─ media/       # D3D11VideoSink、CapturePipeline 桌面采集、AudioPipeline (双轨音频)
 ├─ services/    # SettingsService、ConsentService、PresenceService、DiagnosticsService
 ├─ session/     # SessionStateMachine、ControllerSession、HostSession、SessionManager
 └─ host/        # AppShell、Compositor (DirectComposition)、WebViewHost、JSON-RPC 2.0 Bridge
resources/       # Windows 原生多分辨率应用图标 (app.ico) 与版本资源 (app.rc)
web/             # Google Gemini 风格前端（浅色/深色自适应 Tokens + ES Modules）
tests/           # 状态机测试与多线程 WebSocket 并发压测套件
```
