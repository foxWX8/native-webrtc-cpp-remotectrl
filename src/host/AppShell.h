#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include "core/EventLoop.h"
#include "core/Logger.h"
#include "core/Types.h"
#include "host/Compositor.h"
#include "host/RpcBridge.h"
#include "host/WebViewHost.h"
#include "media/D3D11VideoSink.h"
#include "services/ConsentService.h"
#include "services/DiagnosticsService.h"
#include "services/PresenceService.h"
#include "services/SettingsService.h"
#include "session/SessionManager.h"

#include <memory>
#include <string>
#include <vector>

namespace remote::host {

class AppShell final
{
public:
    explicit AppShell(std::string overrideDeviceId = {});
    ~AppShell();

    AppShell(const AppShell &) = delete;
    AppShell &operator=(const AppShell &) = delete;

    bool createAndShow(HINSTANCE instance, int cmdShow);
    int runMessageLoop();

private:
    static LRESULT CALLBACK wndProcThunk(
        HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK lowLevelKeyboardProc(
        int nCode, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void setRemoteKeyboardGrab(bool active);
    bool isPointOnRemoteVideo(POINT clientPt) const;
    void flushPendingPointerMove();
    void handleMouseForSessionOrWeb(UINT msg, WPARAM wParam, LPARAM lParam);
    void handleKeyForRemote(UINT msg, WPARAM wParam, LPARAM lParam);

    void setFullscreen(bool enabled);
    nlohmann::json windowStateJson() const;
    std::string showOpenFileDialog() const;
    std::wstring resolveWebFolder() const;

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    int pendingCmdShow_ = SW_SHOWNORMAL;
    bool windowShown_ = false;
    bool fullscreen_ = false;
    WINDOWPLACEMENT savedPlacement_{sizeof(WINDOWPLACEMENT)};

    remote::core::EventLoop loop_;
    remote::core::Logger logger_;
    remote::services::SettingsService settings_;
    remote::services::ConsentService consent_;
    remote::services::PresenceService presence_;
    remote::services::DiagnosticsService diagnostics_;

    remote::media::D3D11VideoSink videoSink_;
    Compositor compositor_;
    WebViewHost webView_;

    std::unique_ptr<remote::session::SessionManager> sessions_;
    std::unique_ptr<RpcBridge> rpc_;

    remote::core::Rect videoStage_{0, 0, 1280, 720};
    bool videoVisible_ = false;
    std::vector<remote::core::Rect> overlayRects_;
    bool remoteDragActive_ = false;
    bool webDragActive_ = false;
    bool mouseTracking_ = false;
    bool hasPendingPointerMove_ = false;
    double pendingPointerNx_ = 0.5;
    double pendingPointerNy_ = 0.5;
    int64_t lastPointerSendMs_ = 0;
    int64_t lastWebHoverForwardMs_ = 0;

    HHOOK keyboardHook_ = nullptr;
    bool remoteKeyboardGrabbed_ = false;
    static AppShell *sActiveInstance_;
};

} // namespace remote::host
