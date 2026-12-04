include_guard(GLOBAL)

option(REMOTE_ENABLE_WEBRTC "Build with the libwebrtc native runtime" ON)
set(REMOTE_WEBRTC_ROOT "" CACHE PATH
    "Directory containing libwebrtc include/ and lib/ folders")

if(NOT REMOTE_ENABLE_WEBRTC)
    message(FATAL_ERROR
        "REMOTE_ENABLE_WEBRTC=OFF is not supported by the current application. "
        "Configure REMOTE_WEBRTC_ROOT instead.")
endif()

if(NOT REMOTE_WEBRTC_ROOT AND DEFINED ENV{LIBWEBRTC_ROOT})
    file(TO_CMAKE_PATH "$ENV{LIBWEBRTC_ROOT}" REMOTE_WEBRTC_ROOT)
endif()

# Convenience discovery for the development package already present on this
# workstation. CI and other workstations should pass -DREMOTE_WEBRTC_ROOT=...
if(NOT REMOTE_WEBRTC_ROOT AND WIN32)
    set(_local_webrtc_root
        "E:/libwebrtc-win-x64-release/libwebrtc-x64-release")
    if(EXISTS "${_local_webrtc_root}/include/libwebrtc.h")
        set(REMOTE_WEBRTC_ROOT "${_local_webrtc_root}" CACHE PATH
            "Directory containing libwebrtc include/ and lib/ folders" FORCE)
    endif()
endif()

set(_webrtc_header "${REMOTE_WEBRTC_ROOT}/include/libwebrtc.h")
set(_webrtc_dll "${REMOTE_WEBRTC_ROOT}/lib/libwebrtc.dll")
set(_webrtc_implib "${REMOTE_WEBRTC_ROOT}/lib/libwebrtc.dll.lib")

foreach(_required_file IN ITEMS
        "${_webrtc_header}"
        "${_webrtc_dll}"
        "${_webrtc_implib}")
    if(NOT EXISTS "${_required_file}")
        message(FATAL_ERROR
            "libwebrtc package is incomplete: ${_required_file} was not found.\n"
            "Set REMOTE_WEBRTC_ROOT to the package directory containing "
            "include/ and lib/.")
    endif()
endforeach()

if(NOT TARGET WebRTC::Native)
    add_library(WebRTC::Native SHARED IMPORTED GLOBAL)
    set_target_properties(WebRTC::Native PROPERTIES
        IMPORTED_LOCATION "${_webrtc_dll}"
        IMPORTED_IMPLIB "${_webrtc_implib}"
        INTERFACE_INCLUDE_DIRECTORIES "${REMOTE_WEBRTC_ROOT}/include"
        INTERFACE_COMPILE_DEFINITIONS
            "LIB_WEBRTC_API_DLL;RTC_DESKTOP_DEVICE"
        INTERFACE_LINK_LIBRARIES
            "ws2_32;vfw32;d3d11;dxgi;d3dcompiler"
    )
endif()

function(webrtc_deploy_runtime target)
    if(NOT TARGET "${target}")
        message(FATAL_ERROR "webrtc_deploy_runtime: unknown target ${target}")
    endif()

    add_custom_command(TARGET "${target}" POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${_webrtc_dll}"
            "$<TARGET_FILE_DIR:${target}>"
        COMMENT "Deploying libwebrtc.dll"
        VERBATIM
    )
endfunction()

message(STATUS "RemoteCtrl_rtc libwebrtc: ${REMOTE_WEBRTC_ROOT}")

