#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <winsock2.h>

#include "core/Types.h"
#include "host/AppShell.h"

#include <shlobj.h>

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>

namespace {

LONG WINAPI unhandledCrashFilter(EXCEPTION_POINTERS *ep)
{
    if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    wchar_t appData[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, appData))) {
        std::filesystem::path dir = std::filesystem::path(appData) / L"RemoteCtrl";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::ofstream out(dir / L"crash.log", std::ios::app);
        if (out.is_open()) {
            HMODULE mod = nullptr;
            wchar_t modPath[MAX_PATH]{};
            GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(ep->ExceptionRecord->ExceptionAddress),
                &mod);
            if (mod) {
                GetModuleFileNameW(mod, modPath, MAX_PATH);
            }
            const uintptr_t base = reinterpret_cast<uintptr_t>(mod);
            const uintptr_t addr = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
            out << "[" << remote::core::formatLocalTime("%Y-%m-%d %H:%M:%S") << "] "
                << "code=0x" << std::hex << ep->ExceptionRecord->ExceptionCode
                << " addr=0x" << addr
                << " offset=0x" << (mod ? (addr - base) : 0)
                << " module=" << remote::core::wideToUtf8(modPath) << "\n";
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

int APIENTRY wWinMain(
    HINSTANCE instance, HINSTANCE, LPWSTR, int cmdShow)
{
    SetUnhandledExceptionFilter(&unhandledCrashFilter);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WSADATA wsaData{};
    WSAStartup(MAKEWORD(2, 2), &wsaData);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    std::string overrideDeviceId;
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const std::string arg = remote::core::wideToUtf8(argv[i]);
            if ((arg == "--device-id" || arg == "-d") && i + 1 < argc) {
                overrideDeviceId = remote::core::wideToUtf8(argv[++i]);
            } else if (arg.rfind("--device-id=", 0) == 0) {
                overrideDeviceId = arg.substr(12);
            }
        }
        LocalFree(argv);
    }

    int exitCode = 1;
    {
        remote::host::AppShell app(overrideDeviceId);
        if (app.createAndShow(instance, cmdShow)) {
            exitCode = app.runMessageLoop();
        }
    }

    CoUninitialize();
    WSACleanup();
    return exitCode;
}
