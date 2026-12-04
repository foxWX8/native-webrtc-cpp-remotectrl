include_guard(GLOBAL)

set(REMOTE_WEBVIEW2_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2/build/native"
    CACHE PATH "Path to Microsoft.Web.WebView2 build/native directory")

set(_wv2_include "${REMOTE_WEBVIEW2_ROOT}/include")
set(_wv2_lib "${REMOTE_WEBVIEW2_ROOT}/x64/WebView2LoaderStatic.lib")

if(NOT EXISTS "${_wv2_include}/WebView2.h")
    message(FATAL_ERROR
        "WebView2.h not found at ${_wv2_include}. "
        "Ensure third_party/webview2 is populated.")
endif()

if(NOT TARGET WebView2::Static)
    add_library(WebView2::Static STATIC IMPORTED GLOBAL)
    set_target_properties(WebView2::Static PROPERTIES
        IMPORTED_LOCATION "${_wv2_lib}"
        INTERFACE_INCLUDE_DIRECTORIES "${_wv2_include}"
    )
endif()
