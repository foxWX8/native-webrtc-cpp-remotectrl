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

#include <string>

int APIENTRY wWinMain(
    HINSTANCE instance, HINSTANCE, LPWSTR, int cmdShow)
{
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
