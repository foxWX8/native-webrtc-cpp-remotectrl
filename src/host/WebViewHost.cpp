#include "WebViewHost.h"

#include "core/Types.h"

#include <shellapi.h>
#include <windowsx.h>
#include <wrl/event.h>

#include <filesystem>

namespace remote::host {

WebViewHost::~WebViewHost()
{
    shutdown();
}

void WebViewHost::setHandlers(MessageHandler onMessage, ReadyHandler onReady)
{
    onMessage_ = std::move(onMessage);
    onReady_ = std::move(onReady);
}

bool WebViewHost::initialize(
    HWND parentHwnd,
    IDCompositionVisual *rootVisualTarget,
    const std::wstring &webRootFolder,
    const std::wstring &userDataFolder)
{
    parentHwnd_ = parentHwnd;
    currentCursor_ = LoadCursorW(nullptr, IDC_ARROW);

    std::error_code ec;
    std::filesystem::create_directories(userDataFolder, ec);

    const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        userDataFolder.c_str(),
        nullptr,
        Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, parentHwnd, rootVisualTarget, webRootFolder](
                HRESULT result, ICoreWebView2Environment *env) -> HRESULT {
                if (FAILED(result) || !env) {
                    return S_OK;
                }
                environment_ = env;

                // Prefer DirectComposition visual hosting so floating UI layers above D3D11 video!
                Microsoft::WRL::ComPtr<ICoreWebView2Environment3> env3;
                if (rootVisualTarget && SUCCEEDED(env->QueryInterface(IID_PPV_ARGS(&env3))) && env3) {
                    const HRESULT compHr = env3->CreateCoreWebView2CompositionController(
                        parentHwnd,
                        Microsoft::WRL::Callback<
                            ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
                            [this, parentHwnd, rootVisualTarget, webRootFolder](
                                HRESULT cRes,
                                ICoreWebView2CompositionController *compCtrl) -> HRESULT {
                                if (SUCCEEDED(cRes) && compCtrl) {
                                    compositionController_ = compCtrl;
                                    compositionController_->put_RootVisualTarget(rootVisualTarget);
                                    compositionController_.As(&controller_);

                                    EventRegistrationToken cursorToken{};
                                    compositionController_->add_CursorChanged(
                                        Microsoft::WRL::Callback<ICoreWebView2CursorChangedEventHandler>(
                                            [this](ICoreWebView2CompositionController *sender, IUnknown *) -> HRESULT {
                                                HCURSOR cur = nullptr;
                                                if (SUCCEEDED(sender->get_Cursor(&cur)) && cur) {
                                                    currentCursor_ = cur;
                                                }
                                                return S_OK;
                                            })
                                            .Get(),
                                        &cursorToken);

                                    configureController(parentHwnd, webRootFolder);
                                }
                                return S_OK;
                            })
                            .Get());
                    if (SUCCEEDED(compHr)) {
                        return S_OK;
                    }
                }

                // Fallback to standard windowed controller if DComp controller is unavailable
                env->CreateCoreWebView2Controller(
                    parentHwnd,
                    Microsoft::WRL::Callback<
                        ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [this, parentHwnd, webRootFolder](
                            HRESULT wRes, ICoreWebView2Controller *ctrl) -> HRESULT {
                            if (SUCCEEDED(wRes) && ctrl) {
                                controller_ = ctrl;
                                configureController(parentHwnd, webRootFolder);
                            }
                            return S_OK;
                        })
                        .Get());
                return S_OK;
            })
            .Get());

    return SUCCEEDED(hr);
}

void WebViewHost::configureController(
    HWND parentHwnd, const std::wstring &webRootFolder)
{
    if (!controller_) return;

    Microsoft::WRL::ComPtr<ICoreWebView2Controller2> ctrl2;
    if (SUCCEEDED(controller_.As(&ctrl2)) && ctrl2) {
        // Fully transparent WebView2 background so D3D11 video shows through in session view!
        const COREWEBVIEW2_COLOR transparent{0, 0, 0, 0};
        ctrl2->put_DefaultBackgroundColor(transparent);
    }

    RECT rc{};
    GetClientRect(parentHwnd, &rc);
    controller_->put_Bounds(rc);
    controller_->put_IsVisible(TRUE);

    if (FAILED(controller_->get_CoreWebView2(&webView_)) || !webView_) {
        return;
    }

    Microsoft::WRL::ComPtr<ICoreWebView2Settings> settings;
    if (SUCCEEDED(webView_->get_Settings(&settings)) && settings) {
        settings->put_AreDefaultContextMenusEnabled(FALSE);
        settings->put_IsStatusBarEnabled(FALSE);
        settings->put_IsZoomControlEnabled(FALSE);
    }

    Microsoft::WRL::ComPtr<ICoreWebView2_3> webView3;
    if (SUCCEEDED(webView_.As(&webView3)) && webView3) {
        webView3->SetVirtualHostNameToFolderMapping(
            L"app.local",
            webRootFolder.c_str(),
            COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
    }

    EventRegistrationToken msgToken{};
    webView_->add_WebMessageReceived(
        Microsoft::WRL::Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [this](ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *args) -> HRESULT {
                if (!args) return S_OK;
                LPWSTR rawJson = nullptr;
                if (SUCCEEDED(args->get_WebMessageAsJson(&rawJson)) && rawJson) {
                    const std::string utf8 = remote::core::wideToUtf8(rawJson);
                    CoTaskMemFree(rawJson);
                    try {
                        auto parsed = nlohmann::json::parse(utf8);
                        if (parsed.is_string()) {
                            parsed = nlohmann::json::parse(parsed.get<std::string>());
                        }
                        if (parsed.is_object() && onMessage_) {
                            onMessage_(parsed);
                        }
                    } catch (...) {
                    }
                }
                return S_OK;
            })
            .Get(),
        &msgToken);

    EventRegistrationToken navToken{};
    webView_->add_NavigationCompleted(
        Microsoft::WRL::Callback<ICoreWebView2NavigationCompletedEventHandler>(
            [this](ICoreWebView2 *, ICoreWebView2NavigationCompletedEventArgs *) -> HRESULT {
                documentReady_ = true;
                flushPendingMessages();
                if (onReady_) {
                    onReady_();
                }
                return S_OK;
            })
            .Get(),
        &navToken);

    EventRegistrationToken newWinToken{};
    webView_->add_NewWindowRequested(
        Microsoft::WRL::Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *args) -> HRESULT {
                if (!args) return S_OK;
                LPWSTR rawUri = nullptr;
                if (SUCCEEDED(args->get_Uri(&rawUri)) && rawUri) {
                    const std::wstring uri(rawUri);
                    CoTaskMemFree(rawUri);
                    if (uri.rfind(L"https://", 0) == 0 || uri.rfind(L"http://", 0) == 0) {
                        ShellExecuteW(nullptr, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        args->put_Handled(TRUE);
                    }
                }
                return S_OK;
            })
            .Get(),
        &newWinToken);

    webView_->Navigate(L"https://app.local/index.html");
}

void WebViewHost::shutdown()
{
    documentReady_ = false;
    pendingMessages_.clear();
    if (compositionController_) {
        compositionController_->put_RootVisualTarget(nullptr);
        compositionController_.Reset();
    }
    if (controller_) {
        controller_->Close();
        controller_.Reset();
    }
    webView_.Reset();
    environment_.Reset();
}

void WebViewHost::resize(const RECT &bounds)
{
    if (controller_) {
        controller_->put_Bounds(bounds);
    }
}

void WebViewHost::moveFocus()
{
    if (controller_) {
        controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    }
}

bool WebViewHost::forwardMouseMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    if (!compositionController_) {
        return false;
    }

    POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    UINT32 mouseData = 0;

    if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) {
        ScreenToClient(parentHwnd_, &pt);
        mouseData = static_cast<UINT32>(GET_WHEEL_DELTA_WPARAM(wParam));
    } else if (message == WM_XBUTTONDOWN || message == WM_XBUTTONUP || message == WM_XBUTTONDBLCLK) {
        mouseData = static_cast<UINT32>(GET_XBUTTON_WPARAM(wParam));
    } else if (message == WM_MOUSELEAVE) {
        pt = {-1, -1};
    }

    const auto vk = static_cast<COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS>(
        LOWORD(wParam) & 0x007F);
    const auto kind = static_cast<COREWEBVIEW2_MOUSE_EVENT_KIND>(message);

    return SUCCEEDED(compositionController_->SendMouseInput(kind, vk, mouseData, pt));
}

void WebViewHost::postJson(const nlohmann::json &payload)
{
    std::string serialized;
    try {
        serialized = payload.dump(
            -1, ' ', false, nlohmann::json::error_handler_t::replace);
    } catch (...) {
        return;
    }
    const std::wstring wide = remote::core::utf8ToWide(serialized);
    if (!documentReady_ || !webView_) {
        if (pendingMessages_.size() < 256) {
            pendingMessages_.push_back(wide);
        }
        return;
    }
    webView_->PostWebMessageAsJson(wide.c_str());
}

void WebViewHost::flushPendingMessages()
{
    if (!webView_) return;
    for (const auto &msg : pendingMessages_) {
        webView_->PostWebMessageAsJson(msg.c_str());
    }
    pendingMessages_.clear();
}

} // namespace remote::host
