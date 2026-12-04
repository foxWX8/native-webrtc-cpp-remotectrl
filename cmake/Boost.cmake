# Cross-platform Boost 1.89 configuration (Header-only Asio + Beast: IOCP on Windows, epoll on Linux)
set(REMOTE_BOOST_CANDIDATES
    "${BOOST_ROOT}"
    "$ENV{BOOST_ROOT}"
    "E:/boost1.8/boost_1_89_0"
    "C:/boost/boost_1_89_0"
    "/usr/local/include"
    "/usr/include"
)

set(REMOTE_BOOST_INCLUDE_DIR "")
foreach(_cand IN LISTS REMOTE_BOOST_CANDIDATES)
    if(_cand AND EXISTS "${_cand}/boost/beast/websocket.hpp")
        set(REMOTE_BOOST_INCLUDE_DIR "${_cand}")
        break()
    endif()
endforeach()

if(NOT REMOTE_BOOST_INCLUDE_DIR)
    find_package(Boost 1.80 QUIET)
    if(Boost_FOUND)
        set(REMOTE_BOOST_INCLUDE_DIR "${Boost_INCLUDE_DIRS}")
    endif()
endif()

if(NOT REMOTE_BOOST_INCLUDE_DIR)
    message(FATAL_ERROR "Boost (Asio + Beast) not found. Set -DBOOST_ROOT=/path/to/boost_1_89_0")
endif()

message(STATUS "RemoteCtrl_rtc Boost headers: ${REMOTE_BOOST_INCLUDE_DIR}")

find_package(Threads REQUIRED)

add_library(RemoteBoost::AsioBeast INTERFACE IMPORTED)
target_include_directories(RemoteBoost::AsioBeast SYSTEM INTERFACE
    "${REMOTE_BOOST_INCLUDE_DIR}"
)

target_compile_definitions(RemoteBoost::AsioBeast INTERFACE
    BOOST_ALL_NO_LIB
    BOOST_ASIO_NO_DEPRECATED
    BOOST_ERROR_CODE_HEADER_ONLY
)

if(WIN32)
    target_compile_definitions(RemoteBoost::AsioBeast INTERFACE
        _WIN32_WINNT=0x0A00
    )
    target_link_libraries(RemoteBoost::AsioBeast INTERFACE
        ws2_32
        mswsock
        Threads::Threads
    )
else()
    target_link_libraries(RemoteBoost::AsioBeast INTERFACE
        Threads::Threads
    )
endif()
