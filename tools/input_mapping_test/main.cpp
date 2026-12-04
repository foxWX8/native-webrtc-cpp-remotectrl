#include "platform/InputInjector.h"

#include <iostream>

namespace {

bool expectPoint(
    const char *name,
    const remote::core::Point &actual,
    const remote::core::Point &expected)
{
    if (actual == expected) {
        return true;
    }
    std::cerr << name << " expected (" << expected.x << "," << expected.y
              << ") but got (" << actual.x << "," << actual.y << ")\n";
    return false;
}

} // namespace

int main()
{
    using remote::core::Rect;
    using remote::platform::InputInjector;

    bool ok = true;
    const Rect leftDisplay{-1920, 0, 1920, 1080};
    ok &= expectPoint("left top", InputInjector::mapNormalizedToDisplay(leftDisplay, 0.0, 0.0), {-1920, 0});
    ok &= expectPoint("left bottom-right", InputInjector::mapNormalizedToDisplay(leftDisplay, 1.0, 1.0), {-1, 1079});
    ok &= expectPoint("left center", InputInjector::mapNormalizedToDisplay(leftDisplay, 0.5, 0.5), {-960, 540});

    const Rect rightDisplay{1920, -200, 2560, 1440};
    ok &= expectPoint("right top", InputInjector::mapNormalizedToDisplay(rightDisplay, 0.0, 0.0), {1920, -200});
    ok &= expectPoint("right bottom-right", InputInjector::mapNormalizedToDisplay(rightDisplay, 1.0, 1.0), {4479, 1239});
    ok &= expectPoint("right clamped", InputInjector::mapNormalizedToDisplay(rightDisplay, 2.0, -1.0), {4479, -200});

    if (ok) {
        std::cout << "Input display mapping checks passed\n";
        return 0;
    }
    return 1;
}
