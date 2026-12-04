#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace remote::platform {

void applyGeminiWindowStyle(HWND handle, bool darkMode);

} // namespace remote::platform
