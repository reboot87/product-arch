#pragma once

// Platform compatibility layer.
//
// The engine targets Windows (MSVC v141 / VS2017 and newer) and POSIX
// (Linux / macOS) with zero third-party dependencies. Every OS specific
// primitive is isolated here so the rest of the codebase stays portable.

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <BaseTsd.h>
#  ifndef ENGINE_SSIZE_T_DEFINED
#    define ENGINE_SSIZE_T_DEFINED
typedef SSIZE_T ssize_t;
typedef int socklen_t;
#  endif
#else
#  include <sys/socket.h>
#  include <sys/types.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <arpa/inet.h>
#  include <unistd.h>
#  include <fcntl.h>
#  include <sys/time.h>
#endif

#include <cerrno>
#include <cstddef>
#include <cstring>

namespace engine {

// Cross-platform socket close.
inline int closeSocket(int fd) {
    if (fd < 0) {
        return 0;
    }
#ifdef _WIN32
    return ::closesocket(fd);
#else
    return ::close(fd);
#endif
}

// Portable last-error value for socket operations.
inline int lastSocketError() {
#ifdef _WIN32
    return ::WSAGetLastError();
#else
    return errno;
#endif
}

// True when the error means "interrupted, retry".
inline bool isRecoverableSocketError(int err) {
#ifdef _WIN32
    return err == WSAEINTR || err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
#else
    return err == EINTR || err == EAGAIN || err == EWOULDBLOCK;
#endif
}

// True when the error means "the peer went away".
inline bool isConnectionClosedError(int err) {
#ifdef _WIN32
    return err == WSAECONNRESET || err == WSAECONNABORTED || err == WSAENOTCONN;
#else
    return err == ECONNRESET || err == ECONNABORTED || err == EPIPE || err == ENOTCONN;
#endif
}

// True when the error means "the operation timed out".
inline bool isTimeoutSocketError(int err) {
#ifdef _WIN32
    return err == WSAETIMEDOUT || err == WSAEWOULDBLOCK;
#else
    return err == ETIMEDOUT || err == EAGAIN || err == EWOULDBLOCK;
#endif
}

// Maximum accepted size of a single HTTP request head.
constexpr size_t kMaxRequestHeadBytes = 16u * 1024u;

// Maximum accepted size of a single HTTP request body.
constexpr size_t kMaxBodyBytes = 1024u * 1024u;

// Maximum accepted number of HTTP headers.
constexpr size_t kMaxHeaderCount = 100u;

}  // namespace engine
