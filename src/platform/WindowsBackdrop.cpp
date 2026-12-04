#include "WindowsBackdrop.h"

#include <dwmapi.h>

namespace remote::platform {

void applyGeminiWindowStyle(HWND handle, bool darkMode)
{
    if (!handle) {
        return;
    }

    const MARGINS margins{0, 0, 0, 1};
    DwmExtendFrameIntoClientArea(handle, &margins);

    constexpr DWORD kDwmUseImmersiveDarkMode = 20;
    constexpr DWORD kDwmWindowCornerPreference = 33;
    constexpr DWORD kDwmBorderColor = 34;
    constexpr int kRoundCorners = 2;

    const BOOL darkFlag = darkMode ? TRUE : FALSE;
    DwmSetWindowAttribute(
        handle, kDwmUseImmersiveDarkMode, &darkFlag, sizeof(darkFlag));

    const int cornerPreference = kRoundCorners;
    DwmSetWindowAttribute(
        handle, kDwmWindowCornerPreference,
        &cornerPreference, sizeof(cornerPreference));

    const COLORREF borderColor =
        darkMode ? RGB(45, 47, 49) : RGB(218, 220, 224);
    DwmSetWindowAttribute(
        handle, kDwmBorderColor, &borderColor, sizeof(borderColor));
}

} // namespace remote::platform
