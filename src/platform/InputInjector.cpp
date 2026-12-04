#include "InputInjector.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace remote::platform {
namespace {

struct MonitorEntry
{
    RECT rect{};
    bool primary = false;
};

BOOL CALLBACK collectMonitor(
    HMONITOR monitor, HDC, LPRECT, LPARAM context)
{
    auto *monitors = reinterpret_cast<std::vector<MonitorEntry> *>(context);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info)) {
        monitors->push_back({
            info.rcMonitor,
            (info.dwFlags & MONITORINFOF_PRIMARY) != 0
        });
    }
    return TRUE;
}

std::vector<MonitorEntry> availableMonitors()
{
    std::vector<MonitorEntry> monitors;
    EnumDisplayMonitors(
        nullptr, nullptr, collectMonitor,
        reinterpret_cast<LPARAM>(&monitors));
    const auto primary = std::find_if(
        monitors.begin(), monitors.end(),
        [](const MonitorEntry &entry) { return entry.primary; });
    if (primary != monitors.end() && primary != monitors.begin()) {
        std::rotate(monitors.begin(), primary, primary + 1);
    }
    return monitors;
}

bool sendWindowsInput(INPUT &input)
{
    return SendInput(1, &input, sizeof(INPUT)) == 1;
}

DWORD buttonFlag(const std::string &button, bool down)
{
    if (button == "left") {
        return down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
    }
    if (button == "right") {
        return down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    }
    if (button == "middle") {
        return down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
    }
    return 0;
}

} // namespace

bool InputInjector::setTargetDisplay(int displayIndex)
{
    targetDisplayGeometry_ = {};
    const auto monitors = availableMonitors();
    if (displayIndex < 0
        || displayIndex >= static_cast<int>(monitors.size())) {
        setError("目标显示器索引无效");
        return false;
    }
    const RECT rect = monitors[static_cast<size_t>(displayIndex)].rect;
    targetDisplayGeometry_ = {
        rect.left, rect.top,
        rect.right - rect.left, rect.bottom - rect.top
    };
    return !targetDisplayGeometry_.isEmpty();
}

remote::core::Rect InputInjector::targetDisplayGeometry() const
{
    return targetDisplayGeometry_;
}

remote::core::Point InputInjector::mapNormalizedToDisplay(
    const remote::core::Rect &displayGeometry,
    double normalizedX, double normalizedY)
{
    if (displayGeometry.isEmpty()) {
        return {};
    }
    const double x = std::clamp(normalizedX, 0.0, 1.0);
    const double y = std::clamp(normalizedY, 0.0, 1.0);
    return {
        displayGeometry.left()
            + static_cast<int>(std::lround(x * (displayGeometry.width - 1))),
        displayGeometry.top()
            + static_cast<int>(std::lround(y * (displayGeometry.height - 1)))
    };
}

bool InputInjector::pointerMove(double normalizedX, double normalizedY)
{
    if (targetDisplayGeometry_.isEmpty() && !setTargetDisplay(0)) {
        return false;
    }
    const int virtualX = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int virtualY = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int virtualWidth = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int virtualHeight = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (virtualWidth <= 1 || virtualHeight <= 1) {
        setError("无法读取 Windows 虚拟桌面几何信息");
        return false;
    }
    const auto target = mapNormalizedToDisplay(
        targetDisplayGeometry_, normalizedX, normalizedY);
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = static_cast<LONG>(std::lround(
        (target.x - virtualX) * 65535.0 / (virtualWidth - 1)));
    input.mi.dy = static_cast<LONG>(std::lround(
        (target.y - virtualY) * 65535.0 / (virtualHeight - 1)));
    input.mi.dwFlags =
        MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    if (sendWindowsInput(input)) {
        return true;
    }
    setError("SendInput 鼠标移动失败：" + std::to_string(GetLastError()));
    return false;
}

bool InputInjector::pointerButton(
    const std::string &button, bool down,
    double normalizedX, double normalizedY)
{
    const DWORD flag = buttonFlag(button, down);
    if (flag == 0 || !pointerMove(normalizedX, normalizedY)) {
        return false;
    }
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flag;
    if (!sendWindowsInput(input)) {
        setError("SendInput 鼠标按键失败：" + std::to_string(GetLastError()));
        return false;
    }
    if (down) {
        pressedMouseButtons_.insert(button);
    } else {
        pressedMouseButtons_.erase(button);
    }
    return true;
}

bool InputInjector::wheel(int deltaX, int deltaY)
{
    bool success = true;
    if (deltaY != 0) {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = MOUSEEVENTF_WHEEL;
        input.mi.mouseData = static_cast<DWORD>(deltaY);
        success = sendWindowsInput(input) && success;
    }
    if (deltaX != 0) {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        input.mi.mouseData = static_cast<DWORD>(deltaX);
        success = sendWindowsInput(input) && success;
    }
    if (!success) {
        setError("SendInput 滚轮失败：" + std::to_string(GetLastError()));
    }
    return success;
}

bool InputInjector::key(
    uint32_t scanCode, uint32_t virtualKey, bool extended, bool down)
{
    if (scanCode == 0 && virtualKey == 0) {
        setError("键盘扫描码无效");
        return false;
    }
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    if (scanCode != 0) {
        input.ki.wScan = static_cast<WORD>(scanCode);
        input.ki.dwFlags = KEYEVENTF_SCANCODE;
    } else {
        input.ki.wVk = static_cast<WORD>(virtualKey);
    }
    if (extended) {
        input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    if (!down) {
        input.ki.dwFlags |= KEYEVENTF_KEYUP;
    }
    if (!sendWindowsInput(input)) {
        setError("SendInput 键盘事件失败：" + std::to_string(GetLastError()));
        return false;
    }
    if (scanCode != 0) {
        const uint32_t encoded = scanCode | (extended ? 0x10000u : 0u);
        if (down) {
            pressedScanCodes_.insert(encoded);
        } else {
            pressedScanCodes_.erase(encoded);
        }
    } else if (virtualKey != 0) {
        const uint32_t encoded = virtualKey | (extended ? 0x10000u : 0u);
        if (down) {
            pressedVirtualKeys_.insert(encoded);
        } else {
            pressedVirtualKeys_.erase(encoded);
        }
    }
    return true;
}

void InputInjector::releaseAll()
{
    const auto scanKeys = pressedScanCodes_;
    for (uint32_t encoded : scanKeys) {
        key(encoded & 0xffffu, 0, (encoded & 0x10000u) != 0, false);
    }
    const auto virtualKeys = pressedVirtualKeys_;
    for (uint32_t encoded : virtualKeys) {
        key(0, encoded & 0xffffu, (encoded & 0x10000u) != 0, false);
    }
    const auto buttons = pressedMouseButtons_;
    for (const std::string &button : buttons) {
        const DWORD flag = buttonFlag(button, false);
        if (flag != 0) {
            INPUT input{};
            input.type = INPUT_MOUSE;
            input.mi.dwFlags = flag;
            sendWindowsInput(input);
        }
    }
    pressedScanCodes_.clear();
    pressedVirtualKeys_.clear();
    pressedMouseButtons_.clear();
}

std::string InputInjector::lastError() const
{
    return lastError_;
}

void InputInjector::setError(std::string error)
{
    lastError_ = std::move(error);
}

} // namespace remote::platform
