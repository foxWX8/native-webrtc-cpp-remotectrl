#pragma once

#include "core/Logger.h"
#include "core/Types.h"
#include "services/ConsentService.h"
#include "services/DiagnosticsService.h"
#include "services/PresenceService.h"
#include "services/SettingsService.h"
#include "session/SessionManager.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace remote::host {

struct WindowControlHooks
{
    std::function<void()> minimize;
    std::function<void()> toggleMaximize;
    std::function<void()> closeWindow;
    std::function<void()> startDrag;
    std::function<void(bool fullscreen)> setFullscreen;
    std::function<nlohmann::json()> windowStateJson;
    std::function<void(bool darkMode)> applyThemeBackdrop;
    std::function<std::string()> pickOpenFile;
    std::function<void(
        const remote::core::Rect &videoStage,
        bool videoVisible,
        std::vector<remote::core::Rect> overlays)> updateHitRegions;
};

// JSON-RPC 2.0 Host Bridge between WebView2 UI and C++ Services/SessionManager
class RpcBridge final
{
public:
    using SendJsonCallback = std::function<void(const nlohmann::json &message)>;

    RpcBridge(
        remote::core::Logger &logger,
        remote::services::SettingsService &settings,
        remote::services::ConsentService &consent,
        remote::services::PresenceService &presence,
        remote::services::DiagnosticsService &diagnostics,
        remote::session::SessionManager &sessions,
        remote::media::D3D11VideoSink &videoSink,
        WindowControlHooks windowHooks,
        SendJsonCallback sendJson);

    void handleIncoming(const nlohmann::json &request);
    void sendNotification(const std::string &method, const nlohmann::json &params);
    nlohmann::json buildBootstrapPayload() const;

private:
    nlohmann::json dispatchMethod(
        const std::string &method, const nlohmann::json &params);

    remote::core::Logger &logger_;
    remote::services::SettingsService &settings_;
    remote::services::ConsentService &consent_;
    remote::services::PresenceService &presence_;
    remote::services::DiagnosticsService &diagnostics_;
    remote::session::SessionManager &sessions_;
    remote::media::D3D11VideoSink &videoSink_;
    WindowControlHooks windowHooks_;
    SendJsonCallback sendJson_;
};

} // namespace remote::host
