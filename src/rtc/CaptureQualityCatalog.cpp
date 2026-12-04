#include "CaptureQualityCatalog.h"

namespace remote::media {

const CaptureQualityProfile &CaptureQualityCatalog::defaultProfile() noexcept
{
    return profiles_[4]; // 2k30
}

const CaptureQualityProfile &CaptureQualityCatalog::profile(
    std::string_view preset) noexcept
{
    for (const auto &candidate : profiles_) {
        if (preset == candidate.preset) {
            return candidate;
        }
    }
    return defaultProfile();
}

bool CaptureQualityCatalog::contains(std::string_view preset) noexcept
{
    for (const auto &candidate : profiles_) {
        if (preset == candidate.preset) {
            return true;
        }
    }
    return false;
}

nlohmann::json CaptureQualityCatalog::toJsonArray()
{
    nlohmann::json arr = nlohmann::json::array();
    for (const auto &p : profiles_) {
        arr.push_back({
            {"preset", p.preset},
            {"label", p.label},
            {"width", p.width},
            {"height", p.height},
            {"fps", p.fps},
            {"minBitrateMbps", p.minBitrateBps / 1'000'000.0},
            {"maxBitrateMbps", p.maxBitrateBps / 1'000'000.0}
        });
    }
    return arr;
}

} // namespace remote::media
