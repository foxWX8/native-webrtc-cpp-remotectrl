#pragma once

#include "core/Types.h"
#include "rtc/PeerSession.h"

#include <nlohmann/json.hpp>

#include <string>
#include <unordered_map>
#include <vector>

namespace remote::services {

struct RecentPeerEntry
{
    std::string peerId;
    std::string alias;
    int64_t lastConnectedMs = 0;

    nlohmann::json toJson() const
    {
        return {
            {"peerId", peerId},
            {"alias", alias},
            {"lastConnectedMs", lastConnectedMs}
        };
    }
};

class SettingsService final
{
public:
    explicit SettingsService(std::string overrideDeviceId = {});

    const std::string &localDeviceId() const noexcept { return localDeviceId_; }
    bool setLocalDeviceId(const std::string &id);

    const std::string &localDeviceName() const noexcept { return localDeviceName_; }
    bool setLocalDeviceName(const std::string &name);

    const std::string &themeMode() const noexcept { return themeMode_; } // "system", "light", "dark"
    std::string effectiveTheme() const; // "light" or "dark"
    bool setThemeMode(const std::string &mode);

    const std::string &signalingHost() const noexcept { return signalingHost_; }
    int signalingPort() const noexcept { return signalingPort_; }
    bool setSignalingEndpoint(const std::string &host, int port);
    const std::string &signalingSecret() const noexcept { return signalingSecret_; }
    void setSignalingSecret(const std::string &secret);

    const std::string &webBaseUrl() const noexcept { return webBaseUrl_; }
    void setWebBaseUrl(const std::string &url);
    std::string buildWebShareUrl(const std::string &accessKey) const;

    const remote::rtc::IceServerConfig &iceConfig() const noexcept { return iceConfig_; }
    void setIceConfig(
        const std::string &stunUrl,
        const std::string &turnUrl,
        const std::string &turnUsername,
        const std::string &turnPassword,
        bool updatePassword);

    const std::string &defaultQuality() const noexcept { return defaultQuality_; }
    bool setDefaultQuality(const std::string &preset);

    bool allowInputByDefault() const noexcept { return allowInputDefault_; }
    void setAllowInputByDefault(bool enabled);

    bool allowClipboardByDefault() const noexcept { return allowClipboardDefault_; }
    void setAllowClipboardByDefault(bool enabled);

    bool unattendedAutoAccept() const noexcept { return unattendedAutoAccept_; }
    void setUnattendedAutoAccept(bool enabled);

    bool isTrustedDevice(const std::string &peerId) const;
    void addTrustedDevice(const std::string &peerId);
    void removeTrustedDevice(const std::string &peerId);
    const std::vector<std::string> &trustedDevices() const noexcept { return trustedDevices_; }

    void recordRecentPeer(const std::string &peerId, const std::string &knownName = {});
    void removeRecentPeer(const std::string &peerId);
    size_t purgeOfflineRecentPeers(const std::vector<RecentPeerEntry> &queried,
                                   const std::vector<std::string> &onlinePeerIds);
    void setPeerRemark(const std::string &peerId, const std::string &remark);
    void learnPeerDeviceName(const std::string &peerId, const std::string &deviceName);
    std::string resolvePeerName(const std::string &peerId, const std::string &liveName = {}) const;
    const std::vector<RecentPeerEntry> &recentPeers() const noexcept { return recentPeers_; }

    nlohmann::json toJson() const;

private:
    void saveLists();

    remote::core::ConfigStore store_;
    std::string profileKey_;
    std::string localDeviceId_;
    std::string localDeviceName_;
    std::string themeMode_ = "system";
    std::string signalingHost_ = "127.0.0.1";
    int signalingPort_ = 8001;
    std::string signalingSecret_;
    std::string webBaseUrl_;
    remote::rtc::IceServerConfig iceConfig_;
    std::string defaultQuality_ = "2k30";
    bool allowInputDefault_ = true;
    bool allowClipboardDefault_ = true;
    bool unattendedAutoAccept_ = false;
    std::vector<std::string> trustedDevices_;
    std::vector<RecentPeerEntry> recentPeers_;
    std::unordered_map<std::string, std::string> peerRemarks_;
};

} // namespace remote::services
