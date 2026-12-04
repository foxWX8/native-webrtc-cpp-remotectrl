#include "ClipboardMonitor.h"
#include "core/Types.h"

#include <cstring>

namespace remote::platform {

std::string ClipboardMonitor::readTextUtf8()
{
    if (!OpenClipboard(nullptr)) {
        return {};
    }
    std::string result;
    if (HANDLE handle = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto *wide = static_cast<const wchar_t *>(GlobalLock(handle))) {
            result = remote::core::wideToUtf8(wide);
            GlobalUnlock(handle);
        }
    }
    CloseClipboard();
    return result;
}

bool ClipboardMonitor::writeTextUtf8(const std::string &text)
{
    const std::wstring wide = remote::core::utf8ToWide(text);
    if (!OpenClipboard(nullptr)) {
        return false;
    }
    EmptyClipboard();
    const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) {
        CloseClipboard();
        return false;
    }
    void *dst = GlobalLock(mem);
    if (!dst) {
        GlobalFree(mem);
        CloseClipboard();
        return false;
    }
    std::memcpy(dst, wide.c_str(), bytes);
    GlobalUnlock(mem);
    if (!SetClipboardData(CF_UNICODETEXT, mem)) {
        GlobalFree(mem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

} // namespace remote::platform
