#pragma once

#include <string>

namespace remote::platform {

class ClipboardMonitor final
{
public:
    static std::string readTextUtf8();
    static bool writeTextUtf8(const std::string &text);
};

} // namespace remote::platform
