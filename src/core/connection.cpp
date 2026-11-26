#include "engine/connection.h"

#include "engine/logger.h"

#include <algorithm>

namespace engine {

Connection::Connection(int socket_fd, const std::string& client_ip)
    : socket_fd_(socket_fd),
      client_ip_(client_ip),
      connect_time_(std::chrono::steady_clock::now()),
      timeout_(std::chrono::milliseconds(30000)) {
    setTimeout(timeout_);
}

Connection::~Connection() {
    close();
}

ssize_t Connection::read(char* buffer, size_t size) {
    if (socket_fd_ < 0) {
        return -1;
    }
    for (;;) {
        int result = ::recv(socket_fd_, buffer, static_cast<int>(size), 0);
        if (result >= 0) {
            return static_cast<ssize_t>(result);
        }
        int err = lastSocketError();
        if (isRecoverableSocketError(err)) {
            continue;  // EINTR / would-block: retry
        }
        // Log once so dropped connections can be attributed (timeout, reset,
        // or a real socket error) instead of failing silently.
        static const char* const names[] = {"none"};
        (void)names;
        Logger::debug("socket read failed fd=" + std::to_string(socket_fd_) +
                      " err=" + std::to_string(err) +
                      (isTimeoutSocketError(err) ? " (timeout)" : "") +
                      (isConnectionClosedError(err) ? " (closed)" : ""));
        return -1;
    }
}

ssize_t Connection::write(const char* buffer, size_t size) {
    if (socket_fd_ < 0) {
        return -1;
    }
    for (;;) {
        int result = ::send(socket_fd_, buffer, static_cast<int>(size), 0);
        if (result >= 0) {
            return static_cast<ssize_t>(result);
        }
        int err = lastSocketError();
        if (isRecoverableSocketError(err)) {
            continue;
        }
        Logger::warning("socket write failed fd=" + std::to_string(socket_fd_) +
                        " err=" + std::to_string(err) +
                        " of " + std::to_string(size) + " bytes");
        return -1;
    }
}

bool Connection::writeAll(const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t written = write(data.data() + sent, data.size() - sent);
        if (written <= 0) {
            return false;
        }
        sent += static_cast<size_t>(written);
    }
    return true;
}

void Connection::close() {
    if (socket_fd_ >= 0) {
        closeSocket(socket_fd_);
        socket_fd_ = -1;
    }
}

void Connection::shutdown() {
    if (socket_fd_ >= 0) {
#ifdef _WIN32
        ::shutdown(socket_fd_, SD_BOTH);
#else
        ::shutdown(socket_fd_, SHUT_RDWR);
#endif
    }
}

bool Connection::isOpen() const {
    return socket_fd_ >= 0;
}

std::chrono::milliseconds Connection::getDuration() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - connect_time_);
}

void Connection::setTimeout(std::chrono::milliseconds timeout) {
    timeout_ = timeout;

#ifdef _WIN32
    DWORD millis = static_cast<DWORD>(timeout.count());
    ::setsockopt(socket_fd_, SOL_SOCKET, SO_RCVTIMEO,
                 reinterpret_cast<const char*>(&millis), sizeof(millis));
    ::setsockopt(socket_fd_, SOL_SOCKET, SO_SNDTIMEO,
                 reinterpret_cast<const char*>(&millis), sizeof(millis));
#else
    struct timeval tv;
    tv.tv_sec = static_cast<long>(timeout.count() / 1000);
    tv.tv_usec = static_cast<long>((timeout.count() % 1000) * 1000);
    ::setsockopt(socket_fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(socket_fd_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

void Connection::setNoDelay(bool enabled) {
    if (socket_fd_ < 0) {
        return;
    }
#ifdef _WIN32
    BOOL flag = enabled ? TRUE : FALSE;
    ::setsockopt(socket_fd_, IPPROTO_TCP, TCP_NODELAY,
                 reinterpret_cast<const char*>(&flag), sizeof(flag));
#else
    int flag = enabled ? 1 : 0;
    ::setsockopt(socket_fd_, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));
#endif
}

}  // namespace engine