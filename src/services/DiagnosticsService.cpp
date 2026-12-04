#include "DiagnosticsService.h"
#include "core/Types.h"

#include <filesystem>
#include <fstream>

namespace remote::services {

DiagnosticsService::DiagnosticsService(
    const remote::core::Logger &logger,
    const SettingsService &settings)
    : logger_(logger), settings_(settings)
{
}

nlohmann::json DiagnosticsService::buildRedactedReport(
    const nlohmann::json &sessionSummary,
    const nlohmann::json &statsSummary) const
{
    return {
        {"exportedAt", remote::core::formatLocalTime("%Y-%m-%d %H:%M:%S")},
        {"version", "2.0.0"},
        {"platform", "Windows x64 (DirectComposition + D3D11 + WebView2)"},
        {"deviceId", settings_.localDeviceId()},
        {"signalingPort", settings_.signalingPort()},
        {"session", sessionSummary},
        {"stats", statsSummary},
        {"recentLogs", logger_.recentJson(150)}
    };
}

std::string DiagnosticsService::exportReportToDisk(
    const nlohmann::json &sessionSummary,
    const nlohmann::json &statsSummary) const
{
    auto dir = remote::core::knownFolderPath(FOLDERID_Downloads) / L"RemoteCtrl";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) return {};

    const std::wstring fileName =
        L"RemoteCtrl_Diagnostics_"
        + remote::core::utf8ToWide(remote::core::formatLocalTime("%Y%m%d_%H%M%S"))
        + L".json";
    const auto fullPath = dir / fileName;
    std::ofstream out(fullPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return {};
    try {
        out << buildRedactedReport(sessionSummary, statsSummary).dump(
            2, ' ', false, nlohmann::json::error_handler_t::replace);
    } catch (...) {
        return {};
    }
    if (!out) return {};
    return remote::core::wideToUtf8(fullPath.wstring());
}

} // namespace remote::services
