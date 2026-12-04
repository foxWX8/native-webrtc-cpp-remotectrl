# RemoteCtrl v2.0 — Pure C++20 WebRTC 远程桌面系统

一套零 Qt 依赖的高性能 Windows 远程控制桌面客户端与跨平台高并发 WebSocket 信令服务端。

- **原生客户端 (`RemoteCtrl_rtc.exe`)**：纯 `C++20` + `Win32` + `DirectComposition` + `D3D11` + `WebView2` + `libwebrtc`，采用仿 Google Gemini 官网设计语言（支持浅色 / 深色 / 跟随系统主题），D3D11 60fps 硬件合成零遮挡悬浮控制栏。
- **跨平台高并发服务端 (`remote_signaling_server`)**：基于 `Boost.Asio` + `Boost.Beast` 实现标准 **RFC 6455 WebSocket (`ws://`)**，在 Windows 自动启用 **IOCP**、在 Linux 自动启用 **`epoll`** 多核 Worker 线程池与 64 路缓存行对齐分片注册表，支持十万级长连接扩展。

---

## 直接下载使用（免编译）

前往本仓库右侧 **[Releases](../../releases)** 页面下载最新打包好的压缩包（例如 `RemoteCtrl-v2.0.0-win64.zip`）：

1. 解压后直接双击运行 **`RemoteCtrl_rtc.exe`**（要求 Windows 10 / 11 64 位系统，内置 Microsoft Edge WebView2 Runtime）。
2. 打开左侧栏 **“设置与诊断”** 配置你自己的服务器：
   - **局域网 / 本机快速联调**：直接双击压缩包内的 `remote_signaling_server.exe`（默认监听 `0.0.0.0:8001`），客户端填写宿主机局域网 IP 与端口 `8001` 点击 **“保存并连接”**。
   - **跨公网异地远控**：将服务端部署至你的云服务器，并在客户端设置页填写你的 **信令服务器地址** 及自建 **STUN / TURN (coturn)** 账号密码即可穿透对称型 NAT。

---

## 核心特性

- **浏览器免安装直连远控（v2.1 新增）**：桌面客户端主页点击 **“生成网页远控链接”** 即可一键生成带 30 分钟动态口令的专属链接（如 `http://<你的服务器>:8001/rc#id=...&key=...`），对方在任意电脑/平板浏览器打开链接即可直接远程控制桌面，支持物理键盘扫描码映射、画质/多屏切换、聊天与 50 MB 文件互传。
- **DirectComposition + D3D11 硬件视频合成**：`IDXGIFactory2::CreateSwapChainForComposition` 驱动底层 60fps 远端桌面渲染，透明 WebView2 图层悬浮于上方，解决传统子窗口遮挡悬浮菜单问题。
- **W3C Perfect Negotiation 与三通道隔离**：
  - `ctl`（可靠有序）：会话控制握手、双向纯文本剪贴板、实时聊天；
  - `rt`（无序零重传）：高频鼠标移动与滚轮事件，消除队头阻塞；
  - `file`（原生二进制流）：50 MB 以内文件 16 KB 分片 + SCTP 水位背压直传至 `Downloads\RemoteCtrl`。
- **受控安全机制**：默认 30 秒倒计时交互式授权确认框、受信任设备白名单、实时撤销键鼠权限，以及全局紧急释放热键 **`Ctrl + Shift + X`**。
- **多档画质与多屏秒切**：内置 `720p30`、`720p60`、`1080p30`、`1080p60`、`2K30`、`2K60`、`4K30` 档位，支持 `RTCRtpSender::set_track` 免重协商无缝切换显示器。
- **双行联系人管理**：支持本机自定义名称广播与伙伴备注改名（上方显示名称，下方小字显示设备 ID）。

---

## 服务端部署指南（Linux / Windows）

### 1. Linux 云服务器编译与运行（推荐 Ubuntu 22.04 / 24.04）

服务端仅依赖 C++20 编译器与 Boost 1.80+ 头文件（`libboost-dev`），零图形库依赖：

```bash
sudo apt update && sudo apt install -y build-essential cmake libboost-dev

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target remote_signaling_server -j2

# 启动高并发 epoll WebSocket 信令服务（可选 --secret 开启 HMAC-SHA256 鉴权）
./build/remote_signaling_server --host 0.0.0.0 --port 8001 --threads 8 --max-conns 100000
```

健康检查接口：
```bash
curl http://127.0.0.1:8001/health
```

### 2. Windows 编译全部目标（客户端 + 服务端 + 测试集）

环境要求：Visual Studio 2022/2026 (MSVC C++20)、CMake 3.24+、Ninja、`Boost 1.80+`、`libwebrtc` x64 开发包。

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
 ├─ signaling/   # 跨平台 Boost.Beast WebSocket 服务端 (IOCP/epoll) 与异步客户端
 ├─ rtc/         # PeerSession (Perfect Negotiation)、ChannelRouter、FileChannel、统计采集
 ├─ media/       # D3D11VideoSink、CapturePipeline 桌面采集、AudioPipeline
 ├─ services/    # SettingsService、ConsentService、PresenceService、DiagnosticsService
 ├─ session/     # SessionStateMachine、ControllerSession、HostSession、SessionManager
 └─ host/        # AppShell、Compositor (DirectComposition)、WebViewHost、JSON-RPC 2.0 Bridge
web/             # 仿 Google Gemini 风格前端（浅色/深色自适应 Tokens + ES Modules）
tests/           # 状态机测试与多线程 WebSocket 并发压测套件
```
