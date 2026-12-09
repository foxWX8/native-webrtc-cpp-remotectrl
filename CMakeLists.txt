cmake_minimum_required(VERSION 3.24)

project(RemoteCtrl_rtc VERSION 2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(WIN32)
    add_compile_definitions(UNICODE _UNICODE)
endif()

function(remote_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4
            /bigobj
            /EHsc
            /utf-8
            /permissive-
            /Zc:__cplusplus
            /external:anglebrackets
            /external:W0
            /wd4702
        )
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(Boost)

add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/json"
)

# ============================================================================
# 1. Cross-Platform High-Concurrency Boost.Beast WebSocket Server
#    Compiles natively on BOTH Windows (IOCP) and Linux (epoll)!
# ============================================================================
add_executable(remote_signaling_server
    src/signaling/PortableCrypto.h
    src/signaling/Protocol.h
    src/signaling/WebPortalHtml.h
    src/signaling/SignalingServer.cpp
    src/signaling/SignalingServer.h
    tools/signaling_server/main.cpp
)
target_include_directories(remote_signaling_server PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(remote_signaling_server PRIVATE
    nlohmann_json
    RemoteBoost::AsioBeast
)
remote_enable_warnings(remote_signaling_server)

# Cross-Platform WebSocket Protocol v2 & Multi-Threaded Concurrency Test
add_executable(remote_protocol_test
    tests/protocol_test.cpp
    src/signaling/SignalingClient.cpp
    src/signaling/SignalingServer.cpp
)
target_include_directories(remote_protocol_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(remote_protocol_test PRIVATE
    nlohmann_json
    RemoteBoost::AsioBeast
)
remote_enable_warnings(remote_protocol_test)

# ============================================================================
# 2. Windows Native Desktop Client (Win32 + DirectComposition + D3D11 + WebView2 + libwebrtc)
# ============================================================================
if(WIN32)
    include(WebRTC)
    include(WebView2)

    add_library(remote_core STATIC
        # Core Layer
        src/core/EventLoop.h
        src/core/Logger.h
        src/core/Result.h
        src/core/Types.h

        # Platform Layer
        src/platform/AudioCodec.h
        src/platform/ClipboardMonitor.cpp
        src/platform/ClipboardMonitor.h
        src/platform/InputInjector.cpp
        src/platform/InputInjector.h
        src/platform/WasapiAudioPlayout.cpp
        src/platform/WasapiAudioPlayout.h
        src/platform/WasapiLoopbackCapture.cpp
        src/platform/WasapiLoopbackCapture.h
        src/platform/WindowsBackdrop.cpp
        src/platform/WindowsBackdrop.h

        # Signaling Layer (Boost.Beast WebSocket + v1 TCP Fallback)
        src/signaling/PortableCrypto.h
        src/signaling/Protocol.h
        src/signaling/SignalingClient.cpp
        src/signaling/SignalingClient.h

        # RTC Transport Layer
        src/rtc/CaptureQualityCatalog.cpp
        src/rtc/CaptureQualityCatalog.h
        src/rtc/ChannelRouter.cpp
        src/rtc/ChannelRouter.h
        src/rtc/ConnectionStatsCollector.cpp
        src/rtc/ConnectionStatsCollector.h
        src/rtc/FileChannel.cpp
        src/rtc/FileChannel.h
        src/rtc/PeerSession.cpp
        src/rtc/PeerSession.h

        # Media & D3D11 Composition Layer
        src/media/AudioPipeline.cpp
        src/media/AudioPipeline.h
        src/media/CapturePipeline.cpp
        src/media/CapturePipeline.h
        src/media/D3D11VideoSink.cpp
        src/media/D3D11VideoSink.h

        # Services Layer
        src/services/ConsentService.cpp
        src/services/ConsentService.h
        src/services/DiagnosticsService.cpp
        src/services/DiagnosticsService.h
        src/services/PresenceService.cpp
        src/services/PresenceService.h
        src/services/SettingsService.cpp
        src/services/SettingsService.h

        # Domain Session Layer
        src/session/ControllerSession.cpp
        src/session/ControllerSession.h
        src/session/HostSession.cpp
        src/session/HostSession.h
        src/session/SessionManager.cpp
        src/session/SessionManager.h
        src/session/SessionStateMachine.cpp
        src/session/SessionStateMachine.h
    )

    target_include_directories(remote_core PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )

    target_link_libraries(remote_core PUBLIC
        nlohmann_json
        RemoteBoost::AsioBeast
        WebRTC::Native
        ws2_32
        mswsock
        bcrypt
        user32
        gdi32
        ole32
        shell32
        dwmapi
        comdlg32
        mfplat
        mfuuid
        mmdevapi
        d3d11
        dxgi
        d3dcompiler
        dcomp
    )
    remote_enable_warnings(remote_core)

    add_executable(RemoteCtrl_rtc WIN32
        src/main.cpp
        src/host/AppShell.cpp
        src/host/AppShell.h
        src/host/Compositor.cpp
        src/host/Compositor.h
        src/host/RpcBridge.cpp
        src/host/RpcBridge.h
        src/host/WebViewHost.cpp
        src/host/WebViewHost.h
        resources/app.rc
    )

    target_include_directories(RemoteCtrl_rtc PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/resources"
    )

    target_link_libraries(RemoteCtrl_rtc PRIVATE
        remote_core
        WebView2::Static
        shlwapi
    )
    remote_enable_warnings(RemoteCtrl_rtc)
    webrtc_deploy_runtime(RemoteCtrl_rtc)

    add_custom_command(TARGET RemoteCtrl_rtc POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/web"
            "$<TARGET_FILE_DIR:RemoteCtrl_rtc>/web"
        COMMENT "Deploying Gemini-style web/ frontend"
        VERBATIM
    )

    add_executable(remote_input_mapping_test
        tools/input_mapping_test/main.cpp
    )
    target_link_libraries(remote_input_mapping_test PRIVATE remote_core)
    remote_enable_warnings(remote_input_mapping_test)
    webrtc_deploy_runtime(remote_input_mapping_test)

    add_executable(remote_state_machine_test
        tests/state_machine_test.cpp
    )
    target_link_libraries(remote_state_machine_test PRIVATE remote_core)
    remote_enable_warnings(remote_state_machine_test)
    webrtc_deploy_runtime(remote_state_machine_test)

    add_executable(remote_webrtc_negotiation_test
        tests/webrtc_negotiation_test.cpp
        src/signaling/SignalingServer.cpp
    )
    target_link_libraries(remote_webrtc_negotiation_test PRIVATE remote_core)
    remote_enable_warnings(remote_webrtc_negotiation_test)
    webrtc_deploy_runtime(remote_webrtc_negotiation_test)
endif()
