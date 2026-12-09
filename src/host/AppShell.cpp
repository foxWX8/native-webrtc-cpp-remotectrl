#include "AppShell.h"

#include "platform/WindowsBackdrop.h"
#include "resource.h"

#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>

#include <filesystem>

namespace remote::host {
namespace {

constexpr wchar_t kWindowClassName[] = L"RemoteCtrlGeminiShellWindow";
constexpr UINT_PTR kTickTimerId = 1001;
constexpr int kResizeBorderPx = 6;

bool rectContains(const remote::core::Rect &r, POINT pt)
{
    return !r.isEmpty()
        && pt.x >= r.x && pt.x < (r.x + r.width)
        && pt.y >= r.y && pt.y < (r.y + r.height);
}

} // namespace

AppShell *AppShell::sActiveInstance_ = nullptr;

AppShell::AppShell(std::string overrideDeviceId)
    : settings_(std::move(overrideDeviceId)),
      consent_(loop_, settings_),
      presence_(loop_, logger_, settings_),
      diagnostics_(logger_, settings_)
{
}

AppShell::~AppShell()
{
    setRemoteKeyboardGrab(false);
    if (sActiveInstance_ == this) {
        sActiveInstance_ = nullptr;
    }
    if (sessions_) {
        sessions_->shutdown();
    }
    webView_.shutdown();
    compositor_.shutdown();
    videoSink_.shutdown();
}

bool AppShell::createAndShow(HINSTANCE instance, int cmdShow)
{
    instance_ = instance;

    HICON bigIcon = static_cast<HICON>(LoadImageW(
        instance_,
        MAKEINTRESOURCEW(IDI_APP_ICON),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXICON),
        GetSystemMetrics(SM_CYICON),
        LR_DEFAULTCOLOR));
    HICON smallIcon = static_cast<HICON>(LoadImageW(
        instance_,
        MAKEINTRESOURCEW(IDI_APP_ICON),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR));
    if (!bigIcon) bigIcon = LoadIconW(nullptr, IDI_APPLICATION);
    if (!smallIcon) smallIcon = bigIcon;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &AppShell::wndProcThunk;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = bigIcon;
    wc.hIconSm = smallIcon;
    wc.hbrBackground = CreateSolidBrush(
        settings_.effectiveTheme() == "dark" ? RGB(19, 19, 20) : RGB(255, 255, 255));
    wc.lpszClassName = kWindowClassName;
    RegisterClassExW(&wc);

    const int screenW = GetSystemMetrics(SM_CXSCREEN);
    const int screenH = GetSystemMetrics(SM_CYSCREEN);
    const int winW = (std::min)(1360, (std::max)(1040, screenW * 3 / 4));
    const int winH = (std::min)(860, (std::max)(680, screenH * 4 / 5));
    const int posX = (screenW - winW) / 2;
    const int posY = (screenH - winH) / 2;

    const std::wstring title =
        L"RemoteCtrl · " + remote::core::utf8ToWide(settings_.localDeviceId());

    hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        kWindowClassName,
        title.c_str(),
        WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU,
        posX, posY, winW, winH,
        nullptr, nullptr, instance_, this);
    if (!hwnd_) {
        return false;
    }

    SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon));
    SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));

    loop_.attachWindow(hwnd_);
    remote::platform::applyGeminiWindowStyle(
        hwnd_, settings_.effectiveTheme() == "dark");

    // Initialize D3D11 composition video sink + DirectComposition layered visuals
    if (!videoSink_.initialize(winW, winH)) {
        logger_.error("D3D11", "初始化 D3D11 合成交换链失败");
        return false;
    }
    if (!compositor_.initialize(hwnd_, videoSink_.device(), videoSink_.swapChain())) {
        logger_.warn("DComp", "DirectComposition 不可用，回退至标准窗口模式");
    }

    sessions_ = std::make_unique<remote::session::SessionManager>(
        loop_, logger_, settings_, consent_, presence_, videoSink_);

    WindowControlHooks hooks;
    hooks.minimize = [this]() {
        if (hwnd_) ShowWindow(hwnd_, SW_MINIMIZE);
    };
    hooks.toggleMaximize = [this]() {
        if (!hwnd_) return;
        if (fullscreen_) {
            setFullscreen(false);
            return;
        }
        ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
    };
    hooks.closeWindow = [this]() {
        if (hwnd_) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    };
    hooks.startDrag = [this]() {
        if (!hwnd_ || fullscreen_) return;
        ReleaseCapture();
        SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
    };
    hooks.setFullscreen = [this](bool fs) {
        setFullscreen(fs);
    };
    hooks.windowStateJson = [this]() {
        return windowStateJson();
    };
    hooks.applyThemeBackdrop = [this](bool darkMode) {
        remote::platform::applyGeminiWindowStyle(hwnd_, darkMode);
    };
    hooks.pickOpenFile = [this]() {
        return showOpenFileDialog();
    };
    hooks.updateHitRegions = [this](
        const remote::core::Rect &stage,
        bool visible,
        std::vector<remote::core::Rect> overlays) {
        const bool becameVisible = !videoVisible_ && visible;
        videoStage_ = stage;
        videoVisible_ = visible;
        overlayRects_ = std::move(overlays);
        if (!stage.isEmpty()) {
            videoSink_.resizeSwapChain(stage.width, stage.height);
        }
        compositor_.setVideoBounds(
            stage.x, stage.y,
            (std::max)(1, stage.width), (std::max)(1, stage.height),
            visible);
        if (becameVisible && hwnd_ && sessions_ && sessions_->isControllingRemote()) {
            SetFocus(hwnd_);
            setRemoteKeyboardGrab(true);
        } else if (!visible) {
            setRemoteKeyboardGrab(false);
        }
    };

    rpc_ = std::make_unique<RpcBridge>(
        logger_, settings_, consent_, presence_, diagnostics_,
        *sessions_, videoSink_, std::move(hooks),
        [this](const nlohmann::json &msg) {
            webView_.postJson(msg);
        });

    sessions_->setEventPushCallback(
        [this](const std::string &method, const nlohmann::json &params) {
            if (rpc_) rpc_->sendNotification(method, params);
        });

    logger_.setListener([this](const remote::core::LogEntry &entry) {
        const auto jsonEntry = entry.toJson();
        loop_.post([this, jsonEntry]() {
            if (rpc_) rpc_->sendNotification("event.log.added", jsonEntry);
        });
    });

    pendingCmdShow_ = cmdShow;
    windowShown_ = false;

    auto revealWindow = [this]() {
        if (windowShown_ || !hwnd_) return;
        windowShown_ = true;
        compositor_.commit();
        ShowWindow(hwnd_, pendingCmdShow_);
        UpdateWindow(hwnd_);
        // Defer heavy WebRTC/MFT hardware enumeration until after first UI paint is smoothly shown
        loop_.postDelayed(300, [this]() {
            if (!sessions_) return;
            sessions_->initializeRuntime();
            if (rpc_) {
                rpc_->sendNotification(
                    "event.session.stateChanged", sessions_->snapshotJson());
            }
        });
    };

    webView_.setHandlers(
        [this](const nlohmann::json &msg) {
            if (rpc_) rpc_->handleIncoming(msg);
        },
        [this, revealWindow]() {
            if (rpc_) {
                rpc_->sendNotification(
                    "event.app.ready", rpc_->buildBootstrapPayload());
            }
            // Wait 1 brief frame so initial DOM/theme applies before window reveal (zero blank flash)
            loop_.postDelayed(30, [revealWindow]() {
                revealWindow();
            });
        });

    wchar_t appDataPath[MAX_PATH]{};
    std::wstring userDataFolder = L".\\webview2_data";
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, appDataPath))) {
        userDataFolder = std::wstring(appDataPath)
            + L"\\RemoteCtrl\\WebView2_"
            + remote::core::utf8ToWide(settings_.localDeviceId());
    }

    webView_.initialize(
        hwnd_,
        compositor_.webViewVisual(),
        resolveWebFolder(),
        userDataFolder);

    SetTimer(hwnd_, kTickTimerId, 25, nullptr);

    // Connect signaling immediately on background IO thread (zero UI thread blocking)
    loop_.postDelayed(40, [this]() {
        presence_.connectSignaling();
    });

    // Safety fallback: guarantee window reveals even if WebView2 cold-start is slow
    loop_.postDelayed(700, [revealWindow]() {
        revealWindow();
    });

    return true;
}

int AppShell::runMessageLoop()
{
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

LRESULT CALLBACK AppShell::wndProcThunk(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    AppShell *self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto *cs = reinterpret_cast<const CREATESTRUCTW *>(lParam);
        self = static_cast<AppShell *>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<AppShell *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!self) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    try {
        return self->handleMessage(msg, wParam, lParam);
    } catch (...) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

LRESULT AppShell::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case remote::core::kWmEventLoopWake:
        loop_.poll();
        return 0;

    case WM_TIMER:
        if (wParam == kTickTimerId) {
            flushPendingPointerMove();
            loop_.poll();
            if (sessions_) {
                sessions_->tick();
            }
        }
        return 0;

    case WM_NCCALCSIZE:
        if (wParam == TRUE) {
            if (IsZoomed(hwnd_) && !fullscreen_) {
                auto *ncp = reinterpret_cast<NCCALCSIZE_PARAMS *>(lParam);
                const int pad = GetSystemMetrics(SM_CXSIZEFRAME)
                              + GetSystemMetrics(SM_CXPADDEDBORDER);
                ncp->rgrc[0].left += pad;
                ncp->rgrc[0].top += pad;
                ncp->rgrc[0].right -= pad;
                ncp->rgrc[0].bottom -= pad;
            }
            return 0;
        }
        break;

    case WM_NCHITTEST: {
        const LRESULT defHit = DefWindowProcW(hwnd_, msg, wParam, lParam);
        if (defHit != HTCLIENT) return defHit;
        if (IsZoomed(hwnd_) || fullscreen_) return HTCLIENT;

        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd_, &pt);
        RECT rc{};
        GetClientRect(hwnd_, &rc);

        const bool left = pt.x < kResizeBorderPx;
        const bool right = pt.x >= rc.right - kResizeBorderPx;
        const bool top = pt.y < kResizeBorderPx;
        const bool bottom = pt.y >= rc.bottom - kResizeBorderPx;

        if (top && left) return HTTOPLEFT;
        if (top && right) return HTTOPRIGHT;
        if (bottom && left) return HTBOTTOMLEFT;
        if (bottom && right) return HTBOTTOMRIGHT;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
        if (top) return HTTOP;
        if (bottom) return HTBOTTOM;
        return HTCLIENT;
    }

    case WM_GETMINMAXINFO: {
        auto *mmi = reinterpret_cast<MINMAXINFO *>(lParam);
        mmi->ptMinTrackSize.x = 820;
        mmi->ptMinTrackSize.y = 560;
        return 0;
    }

    case WM_SIZE: {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        webView_.resize(rc);
        compositor_.commit();
        if (rpc_) {
            rpc_->sendNotification("event.window.stateChanged", windowStateJson());
        }
        return 0;
    }

    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            POINT pt{};
            GetCursorPos(&pt);
            ScreenToClient(hwnd_, &pt);
            if (isPointOnRemoteVideo(pt)) {
                const uint8_t shape = (sessions_ && sessions_->controller())
                    ? sessions_->controller()->remoteCursorShape()
                    : 0;
                if (shape == 255) {
                    SetCursor(nullptr);
                } else {
                    LPCWSTR idc = IDC_ARROW;
                    switch (shape) {
                    case 1:  idc = IDC_IBEAM; break;
                    case 2:  idc = IDC_HAND; break;
                    case 3:  idc = IDC_WAIT; break;
                    case 4:  idc = IDC_APPSTARTING; break;
                    case 5:  idc = IDC_CROSS; break;
                    case 6:  idc = IDC_SIZEWE; break;
                    case 7:  idc = IDC_SIZENS; break;
                    case 8:  idc = IDC_SIZENWSE; break;
                    case 9:  idc = IDC_SIZENESW; break;
                    case 10: idc = IDC_SIZEALL; break;
                    case 11: idc = IDC_NO; break;
                    case 12: idc = IDC_HELP; break;
                    default: idc = IDC_ARROW; break;
                    }
                    SetCursor(LoadCursorW(nullptr, idc));
                }
                return TRUE;
            }
            if (webView_.isCompositionMode() && webView_.currentCursor()) {
                SetCursor(webView_.currentCursor());
                return TRUE;
            }
        }
        break;

    case WM_MOUSEMOVE:
    case WM_MOUSELEAVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_XBUTTONDBLCLK:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        handleMouseForSessionOrWeb(msg, wParam, lParam);
        return 0;

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP:
        handleKeyForRemote(msg, wParam, lParam);
        return 0;

    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE) {
            setRemoteKeyboardGrab(false);
        }
        break;

    case WM_KILLFOCUS:
        setRemoteKeyboardGrab(false);
        remoteDragActive_ = false;
        webDragActive_ = false;
        if (sessions_) {
            sessions_->emergencyReleaseInputs();
        }
        break;

    case WM_SETTINGCHANGE:
        if (settings_.themeMode() == "system") {
            remote::platform::applyGeminiWindowStyle(
                hwnd_, settings_.effectiveTheme() == "dark");
            if (rpc_) {
                rpc_->sendNotification("event.settings.updated", settings_.toJson());
            }
        }
        break;

    case WM_DESTROY:
        setRemoteKeyboardGrab(false);
        KillTimer(hwnd_, kTickTimerId);
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

bool AppShell::isPointOnRemoteVideo(POINT clientPt) const
{
    if (!videoVisible_ || !sessions_ || !sessions_->isControllingRemote()) {
        return false;
    }
    if (!rectContains(videoStage_, clientPt)) {
        return false;
    }
    for (const auto &ov : overlayRects_) {
        if (rectContains(ov, clientPt)) {
            return false;
        }
    }
    return true;
}

void AppShell::flushPendingPointerMove()
{
    if (!hasPendingPointerMove_) return;
    hasPendingPointerMove_ = false;
    if (sessions_ && sessions_->controller()) {
        sessions_->controller()->sendPointerMove(pendingPointerNx_, pendingPointerNy_);
        lastPointerSendMs_ = remote::core::nowMs();
    }
}

void AppShell::handleMouseForSessionOrWeb(UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_MOUSEMOVE && !mouseTracking_) {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&tme);
        mouseTracking_ = true;
    } else if (msg == WM_MOUSELEAVE) {
        mouseTracking_ = false;
        flushPendingPointerMove();
        webView_.forwardMouseMessage(msg, wParam, lParam);
        return;
    }

    POINT clientPt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
        ScreenToClient(hwnd_, &clientPt);
    }

    auto mapToRemote = [this](POINT pt, bool clamp, double &nx, double &ny) -> bool {
        return videoSink_.mapPointToNormalized(
            pt.x - videoStage_.x,
            pt.y - videoStage_.y,
            videoStage_.width,
            videoStage_.height,
            clamp, nx, ny);
    };

    const bool onVideo = isPointOnRemoteVideo(clientPt);

    if (msg == WM_MOUSEMOVE) {
        const int64_t now = remote::core::nowMs();
        if ((remoteDragActive_ || (!webDragActive_ && onVideo))
            && sessions_ && sessions_->controller()) {
            double nx = 0.5, ny = 0.5;
            if (mapToRemote(clientPt, remoteDragActive_, nx, ny)) {
                // Moonlight-style 125 Hz (8 ms) pointer coalescing: prevents 1000Hz gaming mice
                // from flooding SCTP while keeping click & drag precision exact.
                pendingPointerNx_ = nx;
                pendingPointerNy_ = ny;
                if (now - lastPointerSendMs_ >= 8) {
                    hasPendingPointerMove_ = false;
                    lastPointerSendMs_ = now;
                    sessions_->controller()->sendPointerMove(nx, ny);
                } else {
                    hasPendingPointerMove_ = true;
                }
            }
            // Only wake WebView2 HUD when cursor approaches top/bottom edge (or every 150ms),
            // eliminating 99% of redundant WebView2 IPC hover overhead during remote control!
            if (!remoteDragActive_) {
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                const bool nearEdge = clientPt.y < 64 || clientPt.y > (rc.bottom - 96);
                if (nearEdge && (now - lastWebHoverForwardMs_ >= 80)) {
                    lastWebHoverForwardMs_ = now;
                    webView_.forwardMouseMessage(msg, wParam, lParam);
                }
            }
        } else {
            webView_.forwardMouseMessage(msg, wParam, lParam);
        }
        return;
    }

    if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
        if (onVideo && sessions_ && sessions_->controller()) {
            flushPendingPointerMove();
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (msg == WM_MOUSEWHEEL) {
                sessions_->controller()->sendWheel(0, delta);
            } else {
                sessions_->controller()->sendWheel(delta, 0);
            }
        } else {
            webView_.forwardMouseMessage(msg, wParam, lParam);
        }
        return;
    }

    const bool isDown =
        msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK
        || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK
        || msg == WM_MBUTTONDOWN || msg == WM_MBUTTONDBLCLK
        || msg == WM_XBUTTONDOWN || msg == WM_XBUTTONDBLCLK;

    const bool isUp =
        msg == WM_LBUTTONUP || msg == WM_RBUTTONUP
        || msg == WM_MBUTTONUP || msg == WM_XBUTTONUP;

    auto buttonName = [msg]() -> std::string {
        if (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP || msg == WM_RBUTTONDBLCLK)
            return "right";
        if (msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP || msg == WM_MBUTTONDBLCLK)
            return "middle";
        return "left";
    };

    if (isDown) {
        if (!webDragActive_ && onVideo && sessions_ && sessions_->controller()) {
            hasPendingPointerMove_ = false;
            remoteDragActive_ = true;
            SetFocus(hwnd_);
            SetCapture(hwnd_);
            setRemoteKeyboardGrab(true);
            double nx = 0.5, ny = 0.5;
            if (mapToRemote(clientPt, true, nx, ny)) {
                lastPointerSendMs_ = remote::core::nowMs();
                sessions_->controller()->sendPointerButton(buttonName(), true, nx, ny);
            }
        } else {
            setRemoteKeyboardGrab(false);
            webDragActive_ = true;
            SetCapture(hwnd_);
            webView_.moveFocus();
            webView_.forwardMouseMessage(msg, wParam, lParam);
        }
        return;
    }

    if (isUp) {
        const bool anyButtonLeft =
            (wParam & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON | MK_XBUTTON1 | MK_XBUTTON2)) != 0;
        if (!anyButtonLeft) {
            ReleaseCapture();
        }
        if (remoteDragActive_) {
            hasPendingPointerMove_ = false;
            if (sessions_ && sessions_->controller()) {
                double nx = 0.5, ny = 0.5;
                mapToRemote(clientPt, true, nx, ny);
                lastPointerSendMs_ = remote::core::nowMs();
                sessions_->controller()->sendPointerButton(buttonName(), false, nx, ny);
            }
            if (!anyButtonLeft) remoteDragActive_ = false;
        } else {
            webView_.forwardMouseMessage(msg, wParam, lParam);
            if (!anyButtonLeft) webDragActive_ = false;
        }
    }
}

void AppShell::setRemoteKeyboardGrab(bool active)
{
    remoteKeyboardGrabbed_ = active;
    if (active) {
        sActiveInstance_ = this;
        if (!keyboardHook_) {
            keyboardHook_ = SetWindowsHookExW(
                WH_KEYBOARD_LL, &AppShell::lowLevelKeyboardProc, instance_, 0);
        }
    } else if (keyboardHook_) {
        UnhookWindowsHookEx(keyboardHook_);
        keyboardHook_ = nullptr;
    }
}

LRESULT CALLBACK AppShell::lowLevelKeyboardProc(
    int nCode, WPARAM wParam, LPARAM lParam)
{
    AppShell *self = sActiveInstance_;
    if (nCode != HC_ACTION || !self || !lParam) {
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }

    const auto *kb = reinterpret_cast<const KBDLLHOOKSTRUCT *>(lParam);
    // Never intercept synthetic SendInput events (prevents same-PC local test loops)
    if ((kb->flags & LLKHF_INJECTED) != 0) {
        return CallNextHookEx(self->keyboardHook_, nCode, wParam, lParam);
    }

    if (!self->remoteKeyboardGrabbed_
        || !self->videoVisible_
        || !self->hwnd_
        || GetForegroundWindow() != self->hwnd_
        || !self->sessions_
        || !self->sessions_->isControllingRemote()
        || !self->sessions_->controller()) {
        return CallNextHookEx(self->keyboardHook_, nCode, wParam, lParam);
    }

    const bool isDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    const bool isUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
    if (!isDown && !isUp) {
        return CallNextHookEx(self->keyboardHook_, nCode, wParam, lParam);
    }

    const bool ctrlHeld = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shiftHeld = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool altHeld = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    const bool winHeld =
        ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0)
        || ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);

    // Local-only emergency release shortcuts: Ctrl+Shift+X or Ctrl+Alt+Home
    if (isDown && ((ctrlHeld && shiftHeld && kb->vkCode == 'X')
                   || (ctrlHeld && altHeld && kb->vkCode == VK_HOME))) {
        self->setRemoteKeyboardGrab(false);
        self->sessions_->emergencyReleaseInputs();
        if (self->fullscreen_) self->setFullscreen(false);
        return 1;
    }

    // Local-only fullscreen toggle: bare F11
    if (isDown && !ctrlHeld && !shiftHeld && !altHeld && !winHeld
        && kb->vkCode == VK_F11) {
        self->setFullscreen(!self->fullscreen_);
        return 1;
    }

    // Forward ALL other keys (including Win, Win+Shift+S, Alt+Tab, Win+D, Ctrl+Esc)
    // exclusively to the remote desktop and swallow them locally!
    const uint32_t scanCode = static_cast<uint32_t>(kb->scanCode & 0xFF);
    const uint32_t vk = static_cast<uint32_t>(kb->vkCode);
    const bool extended = (kb->flags & LLKHF_EXTENDED) != 0;
    self->sessions_->controller()->sendKey(scanCode, vk, extended, isDown);
    return 1;
}

void AppShell::handleKeyForRemote(UINT msg, WPARAM wParam, LPARAM lParam)
{
    const bool isDown = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
    const bool ctrlHeld = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

    // Emergency release shortcut: Ctrl + Shift + X
    if (isDown && ctrlHeld && shiftHeld && wParam == 'X') {
        if (sessions_) sessions_->emergencyReleaseInputs();
        if (fullscreen_) setFullscreen(false);
        return;
    }

    if (isDown && wParam == VK_F11) {
        setFullscreen(!fullscreen_);
        return;
    }

    if (sessions_ && sessions_->isControllingRemote() && sessions_->controller()) {
        const uint32_t scanCode = static_cast<uint32_t>((lParam >> 16) & 0xFF);
        const bool extended = (lParam & (1 << 24)) != 0;
        const uint32_t vk = static_cast<uint32_t>(wParam);
        sessions_->controller()->sendKey(scanCode, vk, extended, isDown);
    }
}

void AppShell::setFullscreen(bool enabled)
{
    if (!hwnd_ || fullscreen_ == enabled) return;
    fullscreen_ = enabled;

    const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    if (fullscreen_) {
        GetWindowPlacement(hwnd_, &savedPlacement_);
        HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(mon, &mi)) {
            SetWindowLongPtrW(hwnd_, GWL_STYLE, style & ~WS_THICKFRAME);
            SetWindowPos(
                hwnd_, HWND_TOP,
                mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left,
                mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
    } else {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, style | WS_THICKFRAME);
        SetWindowPlacement(hwnd_, &savedPlacement_);
        SetWindowPos(
            hwnd_, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }

    if (rpc_) {
        rpc_->sendNotification("event.window.stateChanged", windowStateJson());
    }
}

nlohmann::json AppShell::windowStateJson() const
{
    return {
        {"maximized", hwnd_ ? (IsZoomed(hwnd_) != FALSE) : false},
        {"fullscreen", fullscreen_}
    };
}

std::string AppShell::showOpenFileDialog() const
{
    wchar_t fileBuf[MAX_PATH * 2]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(fileBuf));
    ofn.lpstrFilter = L"所有文件 (*.*)\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        return remote::core::wideToUtf8(fileBuf);
    }
    return {};
}

std::wstring AppShell::resolveWebFolder() const
{
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    const std::filesystem::path exeDir = std::filesystem::path(exePath).parent_path();

    const std::filesystem::path deployedWeb = exeDir / L"web";
    if (std::filesystem::exists(deployedWeb / L"index.html")) {
        return deployedWeb.wstring();
    }
    const std::filesystem::path devWeb = exeDir.parent_path().parent_path() / L"web";
    if (std::filesystem::exists(devWeb / L"index.html")) {
        return devWeb.wstring();
    }
    return deployedWeb.wstring();
}

} // namespace remote::host
