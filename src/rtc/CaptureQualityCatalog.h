#pragma once

#include <nlohmann/json.hpp>

#include <array>
#include <string_view>

namespace remote::media {

struct CaptureQualityProfile
{
    const char *preset;
    const char *label;
    int width;
    int height;
    int fps;
    int minBitrateBps;
    int maxBitrateBps;
};

class CaptureQualityCatalog final
{
public:
    static constexpr size_t size() noexcept { return profiles_.size(); }
    static const CaptureQualityProfile &defaultProfile() noexcept;
    static const CaptureQualityProfile &profile(std::string_view preset) noexcept;
    static bool contains(std::string_view preset) noexcept;
    static nlohmann::json toJsonArray();

private:
    static constexpr std::array<CaptureQualityProfile, 7> profiles_{{
        {"720p30", "720p 30 fps", 1280, 720, 30, 1'500'000, 8'000'000},
        {"720p60", "720p 60 fps", 1280, 720, 60, 2'500'000, 12'000'000},
        {"1080p30", "1080p 30 fps", 1920, 1080, 30, 2'500'000, 14'000'000},
        {"1080p60", "1080p 60 fps", 1920, 1080, 60, 4'000'000, 24'000'000},
        {"2k30", "2K 30 fps", 2560, 1440, 30, 5'000'000, 28'000'000},
        {"2k60", "2K 60 fps", 2560, 1440, 60, 8'000'000, 36'000'000},
        {"4k30", "4K 30 fps", 3840, 2160, 30, 12'000'000, 48'000'000},
    }};
};

} // namespace remote::media
