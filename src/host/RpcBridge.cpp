#include "RpcBridge.h"
#include "platform/ClipboardMonitor.h"

#include <stdexcept>

namespace remote::host {
namespace {

remote::core::Rect parseRect(const nlohmann::json &j)
{
    if (!j.is_object()) return {};
    return {
        j.value("x", 0),
        j.value("y", 0),
        j.value("width", 0),
        j.value("height", 0)
    };
}

} // namespace

RpcBridge::RpcBridge(
    remote::core::Logger &logger,
    remote::services::SettingsService &settings,
    remote::services::ConsentService &consent,
    remote::services::PresenceService &presence,
    remote::services::DiagnosticsService &diagnostics,
    remote::session::SessionManager &sessions,
    remote::media::D3D11VideoSink &videoSink,
    WindowControlHooks windowHooks,
    SendJsonCallback sendJson)
    : logger_(logger),
      settings_(settings),
      consent_(consent),
      presence_(presence),
      diagnostics_(diagnostics),
      sessions_(sessions),
      videoSink_(videoSink),
      windowHooks_(std::move(windowHooks)),
      sendJson_(std::move(sendJson))
{
}

void RpcBridge::handleIncoming(const nlohmann::json &request)
{
    if (!request.is_object()) return;

    const std::string method = request.value("method", std::string{});
    if (method.empty()) return;

    const nlohmann::json params =
        request.contains("params") && request["params"].is_object()
            ? request["params"]
            : nlohmann::json::object();

    const bool hasId = request.contains("id") && !request["id"].is_null();
    const nlohmann::json reqId = hasId ? request["id"] : nlohmann::json();

    try {
        nlohmann::json result = dispatchMethod(method, params);
        if (hasId && sendJson_) {
            sendJson_({
                {"jsonrpc", "2.0"},
                {"id", reqId},
                {"result", std::move(result)}
            });
        }
    } catch (const std::exception &ex) {
        if (hasId && sendJson_) {
            sendJson_({
                {"jsonrpc", "2.0"},
                {"id", reqId},
                {"error", {
                    {"code", -32000},
                    {"message", ex.what()}
                }}
            });
        }
    }
}

void RpcBridge::sendNotification(
    const std::string &method, const nlohmann::json &params)
{
    if (!sendJson_) return;
    sendJson_({
        {"jsonrpc", "2.0"},
        {"method", method},
        {"params", params}
    });
}

nlohmann::json RpcBridge::buildBootstrapPayload() const
{
    return {
        {"settings", settings_.toJson()},
        {"presence", presence_.snapshotJson()},
        {"session", sessions_.snapshotJson()},
        {"stats", sessions_.statsSnapshotJson()},
        {"consentPrompt", consent_.pendingJson()},
        {"logs", logger_.recentJson(80)},
        {"window", windowHooks_.windowStateJson ? windowHooks_.windowStateJson()
                                                : nlohmann::json::object()}
    };
}

nlohmann::json RpcBridge::dispatchMethod(
    const std::string &method, const nlohmann::json &params)
{
    if (method == "app.bootstrap") {
        return buildBootstrapPayload();
    }

    if (method == "ui.setHitRegions") {
        if (windowHooks_.updateHitRegions) {
            const auto stage = parseRect(params.value("videoStage", nlohmann::json::object()));
            const bool visible = params.value("videoVisible", false);
            std::vector<remote::core::Rect> overlays;
            if (params.contains("overlays") && params["overlays"].is_array()) {
                for (const auto &item : params["overlays"]) {
                    const auto r = parseRect(item);
                    if (!r.isEmpty()) overlays.push_back(r);
                }
            }
            windowHooks_.updateHitRegions(stage, visible, std::move(overlays));
        }
        return {{"ok", true}};
    }

    if (method == "signaling.connect") {
        presence_.connectSignaling(
            params.value("host", std::string{}),
            params.value("port", 0));
        sendNotification("event.settings.updated", settings_.toJson());
        return {{"ok", true}};
    }

    if (method == "signaling.disconnect") {
        presence_.disconnectSignaling();
        return {{"ok", true}};
    }

    if (method == "session.connect") {
        std::string err;
        if (!sessions_.connectToPeer(params.value("peerId", std::string{}), err)) {
            throw std::runtime_error(err.empty() ? "无法发起连接" : err);
        }
        sendNotification("event.settings.updated", settings_.toJson());
        return {{"ok", true}};
    }

    if (method == "session.disconnect") {
        sessions_.disconnectSession(
            params.value("reason", std::string("用户主动断开")), true);
        return {{"ok", true}};
    }

    if (method == "session.createWebLink") {
        const std::string key = consent_.generateWebAccessKey(30 * 60 * 1000);
        const std::string url = settings_.buildWebShareUrl(key);
        remote::platform::ClipboardMonitor::writeTextUtf8(url);
        logger_.success("WebLink", "已生成 30 分钟网页远控分享链接", url);
        return {{"url", url}, {"expiresMinutes", 30}};
    }

    if (method == "consent.respond") {
        const bool ok = sessions_.respondConsent(
            params.value("inviteId", std::string{}),
            params.value("approved", false),
            params.value("rememberTrusted", false));
        sendNotification("event.settings.updated", settings_.toJson());
        return {{"ok", ok}};
    }

    if (method == "session.setQuality") {
        const bool ok = sessions_.setQualityPreset(
            params.value("preset", std::string{}));
        if (!ok) throw std::runtime_error("不支持的画质档位");
        return {{"ok", true}};
    }

    if (method == "session.selectDisplay") {
        std::string err;
        if (!sessions_.selectDisplay(params.value("index", 0), err)) {
            throw std::runtime_error(err.empty() ? "切换显示器失败" : err);
        }
        return {{"ok", true}};
    }

    if (method == "session.refreshDisplays") {
        sessions_.refreshDisplays();
        return sessions_.snapshotJson();
    }

    if (method == "session.setAudio") {
        if (params.contains("mode")) {
            sessions_.setAudioMode(params.value("mode", std::string("off")));
        }
        if (params.contains("remoteMuted")) {
            sessions_.setRemoteAudioMuted(params.value("remoteMuted", false));
        }
        return {{"ok", true}};
    }

    if (method == "session.setPermissions") {
        const auto perms =
            remote::signaling::SessionPermissions::fromJson(params);
        sessions_.setHostPermissions(perms);
        sendNotification("event.settings.updated", settings_.toJson());
        return {{"ok", true}};
    }

    if (method == "session.releaseInputs") {
        sessions_.emergencyReleaseInputs();
        return {{"ok", true}};
    }

    if (method == "session.sendKey") {
        if (sessions_.isControllingRemote() && sessions_.controller()) {
            sessions_.controller()->sendKey(
                params.value("scanCode", 0U),
                params.value("virtualKey", 0U),
                params.value("extended", false),
                params.value("down", false));
        }
        return {{"ok", true}};
    }

    if (method == "session.setVideoOptions") {
        if (params.contains("stretchToFill")) {
            videoSink_.setStretchToFill(params.value("stretchToFill", false));
        }
        if (params.contains("smoothScaling")) {
            videoSink_.setSmoothScaling(params.value("smoothScaling", true));
        }
        sendNotification("event.session.stateChanged", sessions_.snapshotJson());
        return {{"ok", true}};
    }

    if (method == "session.sendChat") {
        if (!sessions_.sendChat(params.value("text", std::string{}))) {
            throw std::runtime_error("发送聊天消息失败，控制通道尚未就绪");
        }
        return {{"ok", true}};
    }

    if (method == "session.pickAndSendFile") {
        if (!windowHooks_.pickOpenFile) {
            throw std::runtime_error("文件选择器不可用");
        }
        const std::string path = windowHooks_.pickOpenFile();
        if (path.empty()) {
            return {{"cancelled", true}};
        }
        std::string err;
        if (!sessions_.sendFile(path, err)) {
            throw std::runtime_error(err.empty() ? "发送文件失败" : err);
        }
        return {{"cancelled", false}, {"path", path}};
    }

    if (method == "settings.update") {
        if (params.contains("themeMode")) {
            if (settings_.setThemeMode(params.value("themeMode", std::string("system")))
                && windowHooks_.applyThemeBackdrop) {
                windowHooks_.applyThemeBackdrop(settings_.effectiveTheme() == "dark");
            }
        }
        if (params.contains("localDeviceName")) {
            const std::string nextName = params.value("localDeviceName", std::string{});
            if (nextName != settings_.localDeviceName()) {
                if (!settings_.setLocalDeviceName(nextName)) {
                    throw std::runtime_error("设备名称长度需为 1~64 个有效字符");
                }
                presence_.reconnectWithNewIdentity();
            }
        }
        if (params.contains("localDeviceId")) {
            const std::string nextId = params.value("localDeviceId", std::string{});
            if (nextId != settings_.localDeviceId()) {
                if (!settings_.setLocalDeviceId(nextId)) {
                    throw std::runtime_error("设备 ID 长度需为 3~64 个有效字符");
                }
                presence_.reconnectWithNewIdentity();
            }
        }
        if (params.contains("signalingHost") || params.contains("signalingPort")) {
            const std::string host = params.value("signalingHost", settings_.signalingHost());
            const int port = params.value("signalingPort", settings_.signalingPort());
            if (!settings_.setSignalingEndpoint(host, port)) {
                throw std::runtime_error("信令服务器地址或端口无效");
            }
        }
        if (params.contains("signalingSecret")) {
            settings_.setSignalingSecret(params.value("signalingSecret", std::string{}));
        }
        if (params.contains("webBaseUrl")) {
            settings_.setWebBaseUrl(params.value("webBaseUrl", std::string{}));
        }
        if (params.contains("stunUrl") || params.contains("turnUrl")
            || params.contains("turnUsername") || params.contains("turnPassword")) {
            const auto &cur = settings_.iceConfig();
            settings_.setIceConfig(
                params.value("stunUrl", cur.stunUrl),
                params.value("turnUrl", cur.turnUrl),
                params.value("turnUsername", cur.turnUsername),
                params.value("turnPassword", std::string{}),
                params.contains("turnPassword"));
        }
        if (params.contains("defaultQuality")) {
            sessions_.setQualityPreset(params.value("defaultQuality", settings_.defaultQuality()));
        }
        bool hostPermsUpdated = false;
        if (params.contains("allowInputByDefault") || params.contains("allowInputDefault")) {
            const bool val = params.contains("allowInputByDefault")
                ? params.value("allowInputByDefault", true)
                : params.value("allowInputDefault", true);
            settings_.setAllowInputByDefault(val);
            hostPermsUpdated = true;
        }
        if (params.contains("allowClipboardByDefault") || params.contains("allowClipboardDefault")) {
            const bool val = params.contains("allowClipboardByDefault")
                ? params.value("allowClipboardByDefault", true)
                : params.value("allowClipboardDefault", true);
            settings_.setAllowClipboardByDefault(val);
            hostPermsUpdated = true;
        }
        if (hostPermsUpdated) {
            remote::signaling::SessionPermissions perms;
            perms.screen = true;
            perms.input = settings_.allowInputByDefault();
            perms.clipboard = settings_.allowClipboardByDefault();
            perms.file = true;
            sessions_.setHostPermissions(perms);
        }
        if (params.contains("unattendedAutoAccept")) {
            settings_.setUnattendedAutoAccept(params.value("unattendedAutoAccept", false));
        }
        const auto updated = settings_.toJson();
        sendNotification("event.settings.updated", updated);
        return updated;
    }

    if (method == "settings.removeTrusted") {
        settings_.removeTrustedDevice(params.value("peerId", std::string{}));
        const auto updated = settings_.toJson();
        sendNotification("event.settings.updated", updated);
        return updated;
    }

    if (method == "settings.setPeerRemark") {
        settings_.setPeerRemark(
            params.value("peerId", std::string{}),
            params.value("remark", std::string{}));
        const auto updated = settings_.toJson();
        sendNotification("event.settings.updated", updated);
        sendNotification("event.presence.updated", presence_.snapshotJson());
        return updated;
    }

    if (method == "settings.removeRecent") {
        settings_.removeRecentPeer(params.value("peerId", std::string{}));
        const auto updated = settings_.toJson();
        sendNotification("event.settings.updated", updated);
        return updated;
    }

    if (method == "presence.refreshAndClean") {
        presence_.refreshAndCleanOfflinePeers();
        return {};
    }

    if (method == "diagnostics.export") {
        const std::string savedPath = diagnostics_.exportReportToDisk(
            sessions_.snapshotJson(), sessions_.statsSnapshotJson());
        if (savedPath.empty()) {
            throw std::runtime_error("导出诊断报告失败");
        }
        logger_.success("Diagnostics", "已导出脱敏诊断报告", savedPath);
        return {{"savedPath", savedPath}};
    }

    if (method == "window.minimize") {
        if (windowHooks_.minimize) windowHooks_.minimize();
        return {{"ok", true}};
    }
    if (method == "window.toggleMaximize") {
        if (windowHooks_.toggleMaximize) windowHooks_.toggleMaximize();
        return {{"ok", true}};
    }
    if (method == "window.close") {
        if (windowHooks_.closeWindow) windowHooks_.closeWindow();
        return {{"ok", true}};
    }
    if (method == "window.startDrag") {
        if (windowHooks_.startDrag) windowHooks_.startDrag();
        return {{"ok", true}};
    }
    if (method == "window.setFullscreen") {
        if (windowHooks_.setFullscreen) {
            windowHooks_.setFullscreen(params.value("fullscreen", false));
        }
        return {{"ok", true}};
    }

    throw std::runtime_error("未知 RPC 方法: " + method);
}

} // namespace remote::host
