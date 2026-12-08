#include "SettingsService.h"
#include "rtc/CaptureQualityCatalog.h"

#include <algorithm>

namespace remote::services {
namespace {

std::string detectComputerHostName()
{
    wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD len = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(buf, &len) && len > 0) {
        return remote::core::wideToUtf8(std::wstring_view(buf, len));
    }
    return "我的电脑";
}

} // namespace

SettingsService::SettingsService(std::string overrideDeviceId)
{
    std::string seedId = remote::core::trim(overrideDeviceId);
    if (seedId.empty()) {
        seedId = remote::core::trim(remote::core::getEnvUtf8("REMOTE_DEVICE_ID"));
    }
    if (seedId.empty()) {
        const std::string seed = remote::core::machineIdSeed();
        seedId = seed.size() >= 9
            ? (seed.substr(0, 3) + "-" + seed.substr(3, 3) + "-" + seed.substr(6, 3))
            : ("RC-" + seed);
    }
    if (seedId.size() > 128) seedId.resize(128);
    profileKey_ = seedId;

    localDeviceId_ = overrideDeviceId.empty()
        ? store_.getString("deviceName." + profileKey_, seedId)
        : seedId;
    if (localDeviceId_.empty()) localDeviceId_ = seedId;

    const std::string defaultAlias = detectComputerHostName();
    localDeviceName_ = store_.getString("deviceAlias." + profileKey_, defaultAlias);
    if (remote::core::trim(localDeviceName_).empty()) {
        localDeviceName_ = defaultAlias;
    }

    themeMode_ = store_.getString("ui.themeMode", "system");
    if (themeMode_ != "system" && themeMode_ != "light" && themeMode_ != "dark") {
        themeMode_ = "system";
    }

    signalingHost_ = store_.getString(
        "signaling.host",
        remote::core::trim(remote::core::getEnvUtf8("REMOTE_SIGNAL_HOST", "qzly.cloud")));
    const int p = store_.getInt("signaling.port", 8001);
    signalingPort_ = (p >= 1 && p <= 65535) ? p : 8001;
    signalingSecret_ = store_.getString(
        "signaling.secret",
        remote::core::trim(remote::core::getEnvUtf8("REMOTE_SIGNAL_SECRET")));
    webBaseUrl_ = store_.getString(
        "signaling.webBaseUrl",
        remote::core::trim(remote::core::getEnvUtf8("REMOTE_WEB_BASE_URL", "https://qzly.cloud/rc")));

    iceConfig_.stunUrl = store_.getString(
        "ice.stunUrl",
        remote::core::trim(remote::core::getEnvUtf8("REMOTE_STUN_URL", "stun:qzly.cloud:3478")));
    iceConfig_.turnUrl = store_.getString(
        "ice.turnUrl",
        remote::core::trim(remote::core::getEnvUtf8("REMOTE_TURN_URL", "turn:qzly.cloud:3478")));
    iceConfig_.turnUsername = store_.getString(
        "ice.turnUsername",
        remote::core::trim(remote::core::getEnvUtf8("REMOTE_TURN_USERNAME", "")));
    iceConfig_.turnPassword = store_.getString(
        "ice.turnPassword",
        remote::core::getEnvUtf8("REMOTE_TURN_PASSWORD", ""));

    defaultQuality_ = store_.getString("media.defaultQuality", "2k30");
    allowInputDefault_ = store_.getBool("security.allowInput." + profileKey_, true);
    allowClipboardDefault_ = store_.getBool("security.allowClipboard." + profileKey_, true);
    unattendedAutoAccept_ = store_.getBool("security.unattended." + profileKey_, false);

    const auto trustedJson = store_.getJson("security.trusted." + profileKey_);
    if (trustedJson.is_array()) {
        for (const auto &item : trustedJson) {
            if (item.is_string()) {
                trustedDevices_.push_back(item.get<std::string>());
            }
        }
    }

    const auto recentJson = store_.getJson("history.recent." + profileKey_);
    if (recentJson.is_array()) {
        for (const auto &item : recentJson) {
            if (item.is_object()) {
                const std::string pid = item.value("peerId", std::string{});
                if (!pid.empty()) {
                    recentPeers_.push_back({
                        pid,
                        item.value("alias", std::string{}),
                        item.value("lastConnectedMs", int64_t{0})
                    });
                }
            }
        }
    }

    const auto remarksJson = store_.getJson("history.remarks." + profileKey_);
    if (remarksJson.is_object()) {
        for (auto it = remarksJson.begin(); it != remarksJson.end(); ++it) {
            if (it.value().is_string()) {
                const std::string val = remote::core::trim(it.value().get<std::string>());
                if (!val.empty()) {
                    peerRemarks_[it.key()] = val;
                }
            }
        }
    }
}

bool SettingsService::setLocalDeviceName(const std::string &name)
{
    std::string norm = remote::core::trim(name);
    if (norm.empty() || norm.size() > 64) return false;
    const bool valid = std::all_of(norm.begin(), norm.end(), [](unsigned char c) {
        return c >= 0x20 && c != '\n' && c != '\r' && c != 0x7F;
    });
    if (!valid) return false;
    localDeviceName_ = norm;
    store_.setString("deviceAlias." + profileKey_, localDeviceName_);
    return true;
}

bool SettingsService::setLocalDeviceId(const std::string &id)
{
    std::string norm = remote::core::trim(id);
    if (norm.empty() || norm.size() > 128) return false;
    const bool valid = std::all_of(norm.begin(), norm.end(), [](unsigned char c) {
        return c >= 0x20 && c != '\n' && c != '\r' && c != 0x7F;
    });
    if (!valid) return false;
    localDeviceId_ = norm;
    store_.setString("deviceName." + profileKey_, localDeviceId_);
    return true;
}

std::string SettingsService::effectiveTheme() const
{
    if (themeMode_ == "light" || themeMode_ == "dark") {
        return themeMode_;
    }
    return remote::core::systemPrefersDarkMode() ? "dark" : "light";
}

bool SettingsService::setThemeMode(const std::string &mode)
{
    if (mode != "system" && mode != "light" && mode != "dark") return false;
    themeMode_ = mode;
    store_.setString("ui.themeMode", themeMode_);
    return true;
}

bool SettingsService::setSignalingEndpoint(const std::string &host, int port)
{
    const std::string clean = remote::core::trim(host);
    if (clean.empty() || port < 1 || port > 65535) return false;
    signalingHost_ = clean;
    signalingPort_ = port;
    store_.setString("signaling.host", signalingHost_);
    store_.setInt("signaling.port", signalingPort_);
    return true;
}

void SettingsService::setSignalingSecret(const std::string &secret)
{
    signalingSecret_ = remote::core::trim(secret);
    store_.setString("signaling.secret", signalingSecret_);
}

void SettingsService::setWebBaseUrl(const std::string &url)
{
    webBaseUrl_ = remote::core::trim(url);
    while (!webBaseUrl_.empty() && webBaseUrl_.back() == '/') {
        webBaseUrl_.pop_back();
    }
    store_.setString("signaling.webBaseUrl", webBaseUrl_);
}

std::string SettingsService::buildWebShareUrl(const std::string &accessKey) const
{
    std::string base = webBaseUrl_;
    if (base.empty()) {
        if (signalingPort_ == 443) {
            base = "https://" + signalingHost_ + "/rc";
        } else if (signalingPort_ == 80) {
            base = "http://" + signalingHost_ + "/rc";
        } else {
            base = "http://" + signalingHost_ + ":" + std::to_string(signalingPort_) + "/rc";
        }
    }
    return base + "#id=" + localDeviceId_ + "&key=" + accessKey;
}

void SettingsService::setIceConfig(
    const std::string &stunUrl,
    const std::string &turnUrl,
    const std::string &turnUsername,
    const std::string &turnPassword,
    bool updatePassword)
{
    iceConfig_.stunUrl = remote::core::trim(stunUrl);
    iceConfig_.turnUrl = remote::core::trim(turnUrl);
    iceConfig_.turnUsername = remote::core::trim(turnUsername);
    store_.setString("ice.stunUrl", iceConfig_.stunUrl);
    store_.setString("ice.turnUrl", iceConfig_.turnUrl);
    store_.setString("ice.turnUsername", iceConfig_.turnUsername);
    if (updatePassword) {
        iceConfig_.turnPassword = turnPassword;
        store_.setString("ice.turnPassword", iceConfig_.turnPassword);
    }
}

bool SettingsService::setDefaultQuality(const std::string &preset)
{
    const std::string norm = remote::core::toLowerAscii(remote::core::trim(preset));
    if (!remote::media::CaptureQualityCatalog::contains(norm)) return false;
    defaultQuality_ = norm;
    store_.setString("media.defaultQuality", defaultQuality_);
    return true;
}

void SettingsService::setAllowInputByDefault(bool enabled)
{
    allowInputDefault_ = enabled;
    store_.setBool("security.allowInput." + profileKey_, enabled);
}

void SettingsService::setAllowClipboardByDefault(bool enabled)
{
    allowClipboardDefault_ = enabled;
    store_.setBool("security.allowClipboard." + profileKey_, enabled);
}

void SettingsService::setUnattendedAutoAccept(bool enabled)
{
    unattendedAutoAccept_ = enabled;
    store_.setBool("security.unattended." + profileKey_, enabled);
}

bool SettingsService::isTrustedDevice(const std::string &peerId) const
{
    return std::find(trustedDevices_.begin(), trustedDevices_.end(), peerId)
           != trustedDevices_.end();
}

void SettingsService::addTrustedDevice(const std::string &peerId)
{
    const std::string clean = remote::core::trim(peerId);
    if (clean.empty() || isTrustedDevice(clean)) return;
    trustedDevices_.push_back(clean);
    saveLists();
}

void SettingsService::removeTrustedDevice(const std::string &peerId)
{
    const auto it =
        std::remove(trustedDevices_.begin(), trustedDevices_.end(), peerId);
    if (it != trustedDevices_.end()) {
        trustedDevices_.erase(it, trustedDevices_.end());
        saveLists();
    }
}

void SettingsService::recordRecentPeer(
    const std::string &peerId, const std::string &knownName)
{
    const std::string clean = remote::core::trim(peerId);
    // Skip empty, self, or ephemeral one-time browser portal IDs (web-xxxxxx)
    if (clean.empty() || clean == localDeviceId_ || clean.rfind("web-", 0) == 0) {
        return;
    }

    std::string existingAlias;
    for (const auto &e : recentPeers_) {
        if (e.peerId == clean && e.alias != clean) {
            existingAlias = e.alias;
            break;
        }
    }

    std::string chosenAlias = resolvePeerName(clean, knownName);
    if (chosenAlias.empty() || chosenAlias == clean) {
        chosenAlias = !existingAlias.empty() ? existingAlias : std::string{};
    }

    recentPeers_.erase(
        std::remove_if(
            recentPeers_.begin(), recentPeers_.end(),
            [&clean](const RecentPeerEntry &e) { return e.peerId == clean; }),
        recentPeers_.end());
    recentPeers_.insert(
        recentPeers_.begin(), {clean, chosenAlias, remote::core::nowMs()});
    if (recentPeers_.size() > 16) {
        recentPeers_.resize(16);
    }
    saveLists();
}

void SettingsService::removeRecentPeer(const std::string &peerId)
{
    recentPeers_.erase(
        std::remove_if(
            recentPeers_.begin(), recentPeers_.end(),
            [&peerId](const RecentPeerEntry &e) { return e.peerId == peerId; }),
        recentPeers_.end());
    saveLists();
}

size_t SettingsService::purgeOfflineRecentPeers(
    const std::vector<RecentPeerEntry> &queried,
    const std::vector<std::string> &onlinePeerIds)
{
    const size_t before = recentPeers_.size();
    recentPeers_.erase(
        std::remove_if(
            recentPeers_.begin(), recentPeers_.end(),
            [&](const RecentPeerEntry &e) {
                if (std::find(onlinePeerIds.begin(), onlinePeerIds.end(), e.peerId)
                    != onlinePeerIds.end()) return false;
                // Preserve connections added or used again while the query was in flight.
                return std::any_of(queried.begin(), queried.end(), [&](const RecentPeerEntry &q) {
                    return q.peerId == e.peerId && q.lastConnectedMs == e.lastConnectedMs;
                });
            }),
        recentPeers_.end());

    const size_t removed = before - recentPeers_.size();
    if (removed) saveLists();
    return removed;
}

void SettingsService::setPeerRemark(
    const std::string &peerId, const std::string &remark)
{
    const std::string id = remote::core::trim(peerId);
    if (id.empty()) return;
    const std::string cleanRemark = remote::core::trim(remark);
    if (cleanRemark.empty()) {
        peerRemarks_.erase(id);
    } else {
        peerRemarks_[id] = cleanRemark.substr(0, 64);
    }
    for (auto &r : recentPeers_) {
        if (r.peerId == id) {
            r.alias = cleanRemark;
        }
    }
    saveLists();
}

void SettingsService::learnPeerDeviceName(
    const std::string &peerId, const std::string &deviceName)
{
    const std::string id = remote::core::trim(peerId);
    const std::string nm = remote::core::trim(deviceName);
    if (id.empty() || nm.empty() || nm == id) return;
    if (peerRemarks_.find(id) != peerRemarks_.end()) {
        // User set a manual remark; keep user's custom remark!
        return;
    }
    bool changed = false;
    for (auto &r : recentPeers_) {
        if (r.peerId == id && r.alias != nm) {
            r.alias = nm;
            changed = true;
        }
    }
    if (changed) {
        saveLists();
    }
}

std::string SettingsService::resolvePeerName(
    const std::string &peerId, const std::string &liveName) const
{
    if (auto it = peerRemarks_.find(peerId); it != peerRemarks_.end() && !it->second.empty()) {
        return it->second;
    }
    const std::string cleanLive = remote::core::trim(liveName);
    if (!cleanLive.empty() && cleanLive != peerId) {
        return cleanLive;
    }
    for (const auto &r : recentPeers_) {
        if (r.peerId == peerId && !r.alias.empty() && r.alias != peerId) {
            return r.alias;
        }
    }
    return {};
}

void SettingsService::saveLists()
{
    nlohmann::json trustedArr = nlohmann::json::array();
    for (const auto &t : trustedDevices_) trustedArr.push_back(t);
    store_.setJson("security.trusted." + profileKey_, std::move(trustedArr));

    nlohmann::json recentArr = nlohmann::json::array();
    for (const auto &r : recentPeers_) recentArr.push_back(r.toJson());
    store_.setJson("history.recent." + profileKey_, std::move(recentArr));

    nlohmann::json remarksObj = nlohmann::json::object();
    for (const auto &[k, v] : peerRemarks_) {
        if (!v.empty()) remarksObj[k] = v;
    }
    store_.setJson("history.remarks." + profileKey_, std::move(remarksObj));
}

nlohmann::json SettingsService::toJson() const
{
    nlohmann::json trustedArr = nlohmann::json::array();
    for (const auto &t : trustedDevices_) trustedArr.push_back(t);

    nlohmann::json recentArr = nlohmann::json::array();
    for (const auto &r : recentPeers_) {
        nlohmann::json item = r.toJson();
        item["displayName"] = resolvePeerName(r.peerId, r.alias);
        recentArr.push_back(std::move(item));
    }

    nlohmann::json remarksObj = nlohmann::json::object();
    for (const auto &[k, v] : peerRemarks_) {
        if (!v.empty()) remarksObj[k] = v;
    }

    return {
        {"localDeviceId", localDeviceId_},
        {"localDeviceName", localDeviceName_},
        {"themeMode", themeMode_},
        {"effectiveTheme", effectiveTheme()},
        {"signalingHost", signalingHost_},
        {"signalingPort", signalingPort_},
        {"webBaseUrl", webBaseUrl_},
        {"hasSignalingSecret", !signalingSecret_.empty()},
        {"stunUrl", iceConfig_.stunUrl},
        {"turnUrl", iceConfig_.turnUrl},
        {"turnUsername", iceConfig_.turnUsername},
        {"hasTurnPassword", !iceConfig_.turnPassword.empty()},
        {"defaultQuality", defaultQuality_},
        {"allowInputByDefault", allowInputDefault_},
        {"allowClipboardByDefault", allowClipboardDefault_},
        {"allowInputDefault", allowInputDefault_},
        {"allowClipboardDefault", allowClipboardDefault_},
        {"unattendedAutoAccept", unattendedAutoAccept_},
        {"trustedDevices", std::move(trustedArr)},
        {"recentPeers", std::move(recentArr)},
        {"peerRemarks", std::move(remarksObj)},
        {"qualityOptions", remote::media::CaptureQualityCatalog::toJsonArray()}
    };
}

} // namespace remote::services
