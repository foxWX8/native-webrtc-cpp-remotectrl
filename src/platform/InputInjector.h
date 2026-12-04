#pragma once

#include "core/Types.h"

#include <cstdint>
#include <string>
#include <unordered_set>

namespace remote::platform {

class InputInjector final
{
public:
    bool setTargetDisplay(int displayIndex);
    remote::core::Rect targetDisplayGeometry() const;
    static remote::core::Point mapNormalizedToDisplay(
        const remote::core::Rect &displayGeometry,
        double normalizedX, double normalizedY);

    bool pointerMove(double normalizedX, double normalizedY);
    bool pointerButton(
        const std::string &button, bool down,
        double normalizedX, double normalizedY);
    bool wheel(int deltaX, int deltaY);
    bool key(
        uint32_t scanCode, uint32_t virtualKey,
        bool extended, bool down);
    void releaseAll();

    std::string lastError() const;

private:
    void setError(std::string error);

    std::unordered_set<uint32_t> pressedScanCodes_;
    std::unordered_set<uint32_t> pressedVirtualKeys_;
    std::unordered_set<std::string> pressedMouseButtons_;
    std::string lastError_;
    remote::core::Rect targetDisplayGeometry_;
};

} // namespace remote::platform
