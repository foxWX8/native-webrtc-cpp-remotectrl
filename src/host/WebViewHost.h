#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <dcomp.h>
#include <wrl/client.h>

#include <WebView2.h>
#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace remote::host {

class WebViewHost final
{
public:
    using MessageHandler = std::function<void(const nlohmann::json &message)>;
    using ReadyHandler = std::function<void()>;

    WebViewHost() = default;
    ~WebViewHost();

    WebViewHost(const WebViewHost &) = delete;
    WebViewHost &operator=(const WebViewHost &) = delete;

    void setHandlers(MessageHandler onMessage, ReadyHandler onReady);

    bool initialize(
        HWND parentHwnd,
        IDCompositionVisual *rootVisualTarget,
        const std::wstring &webRootFolder,
        const std::wstring &userDataFolder);

    void shutdown();
    void resize(const RECT &bounds);
    void moveFocus();

    bool isCompositionMode() const noexcept { return compositionController_ != nullptr; }
    HCURSOR currentCursor() const noexcept { return currentCursor_; }

    // Forwards Win32 mouse / wheel / leave messages to CompositionController
    bool forwardMouseMessage(UINT message, WPARAM wParam, LPARAM lParam);

    void postJson(const nlohmann::json &payload);

private:
    void configureController(
        HWND parentHwnd,
        const std::wstring &webRootFolder);
    void flushPendingMessages();

    HWND parentHwnd_ = nullptr;
    Microsoft::WRL::ComPtr<ICoreWebView2Environment> environment_;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2CompositionController> compositionController_;
    Microsoft::WRL::ComPtr<ICoreWebView2> webView_;

    HCURSOR currentCursor_ = nullptr;
    bool documentReady_ = false;
    std::vector<std::wstring> pendingMessages_;

    MessageHandler onMessage_;
    ReadyHandler onReady_;
};

} // namespace remote::host
