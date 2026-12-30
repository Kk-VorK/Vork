#pragma once

// Cross-platform abstraction layer for vork.
// Header-only; centralizes memory, file, socket, peer identity, hardware
// and operating-system-dependent utility primitives.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <afunix.h>
#include <bcrypt.h>
#include <sddl.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/random.h>
#endif
#if defined(__APPLE__)
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif
#endif

namespace vork::platform {

#if defined(_WIN32)
inline constexpr bool kIsWindows = true;
inline constexpr bool kIsMacOS = false;
inline constexpr bool kIsLinux = false;
#elif defined(__APPLE__)
inline constexpr bool kIsWindows = false;
inline constexpr bool kIsMacOS = true;
inline constexpr bool kIsLinux = false;
#else
inline constexpr bool kIsWindows = false;
inline constexpr bool kIsMacOS = false;
inline constexpr bool kIsLinux = true;
#endif

#if defined(_WIN32)
inline constexpr bool kHasMemoryLock = true;
inline constexpr bool kHasDumpExclusion = false;
#elif defined(__APPLE__)
inline constexpr bool kHasMemoryLock = true;
inline constexpr bool kHasDumpExclusion = false;
#else
inline constexpr bool kHasMemoryLock = true;
#if defined(MADV_DONTDUMP)
inline constexpr bool kHasDumpExclusion = true;
#else
inline constexpr bool kHasDumpExclusion = false;
#endif
#endif

// ---------------------------------------------------------------------------
// Memory and pages
// ---------------------------------------------------------------------------

[[nodiscard]] inline std::size_t page_size() noexcept {
    static const std::size_t cached = []() noexcept -> std::size_t {
#if defined(_WIN32)
        SYSTEM_INFO si{};
        ::GetSystemInfo(&si);
        return (si.dwPageSize > 0) ? static_cast<std::size_t>(si.dwPageSize) : 4096u;
#else
        const long sz = ::sysconf(_SC_PAGESIZE);
        return (sz > 0) ? static_cast<std::size_t>(sz) : 4096u;
#endif
    }();
    return cached;
}

[[nodiscard]] inline bool lock_memory(void* addr, std::size_t len) noexcept {
    if (!addr || len == 0) return false;
#if defined(_WIN32)
    return ::VirtualLock(addr, len) != 0;
#else
    return ::mlock(addr, len) == 0;
#endif
}

[[nodiscard]] inline bool unlock_memory(void* addr, std::size_t len) noexcept {
    if (!addr || len == 0) return false;
#if defined(_WIN32)
    return ::VirtualUnlock(addr, len) != 0;
#else
    return ::munlock(addr, len) == 0;
#endif
}

[[nodiscard]] inline bool exclude_from_core_dumps(void* addr, std::size_t len) noexcept {
#if !defined(_WIN32) && !defined(__APPLE__) && defined(MADV_DONTDUMP)
    if (!addr || len == 0) return false;
    return ::madvise(addr, len, MADV_DONTDUMP) == 0;
#else
    (void)addr;
    (void)len;
    return false;
#endif
}

[[nodiscard]] inline bool restore_core_dumps(void* addr, std::size_t len) noexcept {
#if !defined(_WIN32) && !defined(__APPLE__) && defined(MADV_DODUMP)
    if (!addr || len == 0) return false;
    return ::madvise(addr, len, MADV_DODUMP) == 0;
#else
    (void)addr;
    (void)len;
    return false;
#endif
}

// ---------------------------------------------------------------------------
// Files, synchronization and atomic writes
// ---------------------------------------------------------------------------

#if defined(_WIN32)
using FileHandle = void*;
// CreateFileW reports failure with INVALID_HANDLE_VALUE (converted to
// std::nullopt by open_file), so nullptr is a valid constexpr sentinel.
inline constexpr FileHandle kInvalidFileHandle = nullptr;
#else
using FileHandle = int;
inline constexpr FileHandle kInvalidFileHandle = -1;
#endif

enum class FileOpenMode {
    ReadOnly,
    WriteTruncate,
    WriteExclusive,
    Append
};

namespace detail {

inline void assign_error(std::error_code* ec, std::error_code value) noexcept {
    if (ec) *ec = value;
}

inline std::error_code error_errno(int err) noexcept {
#if defined(_WIN32)
    (void)err;
    return std::error_code(static_cast<int>(::GetLastError()), std::system_category());
#else
    return std::error_code(err, std::generic_category());
#endif
}

inline std::error_code error_wsa() noexcept {
#if defined(_WIN32)
    return std::error_code(::WSAGetLastError(), std::system_category());
#else
    return std::error_code(errno, std::generic_category());
#endif
}

inline std::uint64_t current_pid() noexcept {
#if defined(_WIN32)
    return static_cast<std::uint64_t>(::GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

inline std::atomic<std::uint64_t>& temp_counter() noexcept {
    static std::atomic<std::uint64_t> counter{0};
    return counter;
}

} // namespace detail

[[nodiscard]] inline std::optional<FileHandle> open_file(
    const std::filesystem::path& path,
    FileOpenMode mode,
    unsigned posix_mode = 0600,
    std::error_code* ec = nullptr) noexcept {
#if defined(_WIN32)
    DWORD access = GENERIC_READ;
    DWORD disposition = OPEN_EXISTING;
    switch (mode) {
        case FileOpenMode::ReadOnly:
            access = GENERIC_READ;
            disposition = OPEN_EXISTING;
            break;
        case FileOpenMode::WriteTruncate:
            access = GENERIC_WRITE;
            disposition = CREATE_ALWAYS;
            break;
        case FileOpenMode::WriteExclusive:
            access = GENERIC_WRITE;
            disposition = CREATE_NEW;
            break;
        case FileOpenMode::Append:
            access = FILE_APPEND_DATA | SYNCHRONIZE | GENERIC_READ;
            disposition = OPEN_ALWAYS;
            break;
    }
    SECURITY_ATTRIBUTES sa{};
    PSECURITY_DESCRIPTOR sd = nullptr;
    const bool with_sd = ::ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"D:P(A;;FA;;;OW)(A;;FA;;;SY)", SDDL_REVISION_1, &sd, nullptr) != 0;
    if (with_sd) {
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = sd;
        sa.bInheritHandle = FALSE;
    }
    const HANDLE h = ::CreateFileW(
        path.c_str(), access, FILE_SHARE_READ, with_sd ? &sa : nullptr,
        disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    const DWORD creation_error = (h == INVALID_HANDLE_VALUE) ? ::GetLastError() : 0;
    if (sd) ::LocalFree(sd);
    if (h == INVALID_HANDLE_VALUE) {
        detail::assign_error(ec, std::error_code(
            static_cast<int>(creation_error), std::system_category()));
        return std::nullopt;
    }
    (void)posix_mode;
    return static_cast<FileHandle>(h);
#else
    int flags = O_RDONLY;
    switch (mode) {
        case FileOpenMode::ReadOnly:
            flags = O_RDONLY;
            break;
        case FileOpenMode::WriteTruncate:
            flags = O_WRONLY | O_CREAT | O_TRUNC;
            break;
        case FileOpenMode::WriteExclusive:
            flags = O_WRONLY | O_CREAT | O_EXCL;
            break;
        case FileOpenMode::Append:
            flags = O_WRONLY | O_CREAT | O_APPEND;
            break;
    }
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int fd = -1;
    do {
        fd = ::open(path.c_str(), flags, static_cast<mode_t>(posix_mode & 0777u));
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        detail::assign_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
#ifndef O_CLOEXEC
    const int fd_flags = ::fcntl(fd, F_GETFD);
    if (fd_flags >= 0) (void)::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC);
#endif
    return fd;
#endif
}

inline void close_file(FileHandle fd) noexcept {
    if (fd == kInvalidFileHandle) return;
#if defined(_WIN32)
    ::CloseHandle(static_cast<HANDLE>(fd));
#else
    ::close(fd);
#endif
}

[[nodiscard]] inline bool file_size(FileHandle fd, std::uint64_t& size) noexcept {
    size = 0;
    if (fd == kInvalidFileHandle) return false;
#if defined(_WIN32)
    LARGE_INTEGER li{};
    if (!::GetFileSizeEx(static_cast<HANDLE>(fd), &li) || li.QuadPart < 0) return false;
    size = static_cast<std::uint64_t>(li.QuadPart);
    return true;
#else
    struct stat st{};
    if (::fstat(fd, &st) != 0 || st.st_size < 0) return false;
    size = static_cast<std::uint64_t>(st.st_size);
    return true;
#endif
}

[[nodiscard]] inline bool write_all(
    FileHandle fd,
    std::span<const std::uint8_t> data) noexcept {
    if (fd == kInvalidFileHandle) return false;
    std::size_t written = 0;
#if defined(_WIN32)
    HANDLE h = static_cast<HANDLE>(fd);
    while (written < data.size()) {
        const std::size_t remaining = data.size() - written;
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(remaining, static_cast<std::size_t>(0xFFFFFFFFu)));
        DWORD n = 0;
        if (!::WriteFile(h, data.data() + written, chunk, &n, nullptr) || n == 0) return false;
        written += static_cast<std::size_t>(n);
    }
    return true;
#else
    while (written < data.size()) {
        const ssize_t n = ::write(fd, data.data() + written, data.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        written += static_cast<std::size_t>(n);
    }
    return true;
#endif
}

[[nodiscard]] inline bool sync_fd(FileHandle fd) noexcept {
    if (fd == kInvalidFileHandle) return false;
#if defined(_WIN32)
    return ::FlushFileBuffers(static_cast<HANDLE>(fd)) != 0;
#elif defined(__APPLE__)
    int rc = -1;
    do {
        rc = ::fcntl(fd, F_FULLFSYNC);
    } while (rc < 0 && errno == EINTR);
    if (rc == 0) return true;
    rc = ::fsync(fd);
    return rc == 0;
#else
    int rc = -1;
    do {
        rc = ::fdatasync(fd);
    } while (rc < 0 && errno == EINTR);
    if (rc == 0) return true;
    if (errno == EINVAL || errno == ENOSYS) {
        do {
            rc = ::fsync(fd);
        } while (rc < 0 && errno == EINTR);
        return rc == 0;
    }
    return false;
#endif
}

[[nodiscard]] inline bool read_file(
    const std::filesystem::path& path,
    std::vector<std::uint8_t>& output,
    std::error_code* ec = nullptr) noexcept {
    output.clear();
    std::error_code open_ec;
    auto fh = open_file(path, FileOpenMode::ReadOnly, 0, &open_ec);
    if (!fh) {
        detail::assign_error(ec, open_ec);
        return false;
    }
    std::uint64_t size = 0;
    if (!file_size(*fh, size) || size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        close_file(*fh);
        detail::assign_error(ec, std::make_error_code(std::errc::invalid_argument));
        return false;
    }
    output.resize(static_cast<std::size_t>(size));
    std::size_t read_count = 0;
    bool ok = true;
#if defined(_WIN32)
    HANDLE h = static_cast<HANDLE>(*fh);
    while (read_count < output.size()) {
        const std::size_t remaining = output.size() - read_count;
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(remaining, static_cast<std::size_t>(0xFFFFFFFFu)));
        DWORD n = 0;
        if (!::ReadFile(h, output.data() + read_count, chunk, &n, nullptr)) {
            ok = false;
            break;
        }
        if (n == 0) break;
        read_count += static_cast<std::size_t>(n);
    }
#else
    while (read_count < output.size()) {
        const ssize_t n = ::read(*fh, output.data() + read_count, output.size() - read_count);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (n == 0) break;
        read_count += static_cast<std::size_t>(n);
    }
#endif
    if (ok && read_count != output.size()) ok = false;
    if (!ok) output.clear();
    if (!ok) detail::assign_error(ec, std::make_error_code(std::errc::io_error));
    close_file(*fh);
    return ok;
}

namespace detail {
#if !defined(_WIN32)
inline bool sync_parent_directory(const std::filesystem::path& destination, std::error_code* ec) noexcept {
    std::filesystem::path parent = destination.parent_path();
    if (parent.empty()) parent = std::filesystem::path(".");
    int flags = O_RDONLY;
#ifdef O_DIRECTORY
    flags |= O_DIRECTORY;
#endif
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int dfd = -1;
    do {
        dfd = ::open(parent.c_str(), flags);
    } while (dfd < 0 && errno == EINTR);
    if (dfd < 0) {
        assign_error(ec, error_errno(errno));
        return false;
    }
    int rc = -1;
    do {
        rc = ::fsync(dfd);
    } while (rc < 0 && errno == EINTR);
    const int saved = (rc == 0) ? 0 : errno;
    ::close(dfd);
    if (rc != 0 && saved != EINVAL && saved != ENOTSUP && saved != EROFS) {
        assign_error(ec, error_errno(saved));
        return false;
    }
    return true;
}
#endif
} // namespace detail

[[nodiscard]] inline bool atomic_write_file(
    const std::filesystem::path& destination,
    std::span<const std::uint8_t> data,
    unsigned posix_mode = 0600,
    std::error_code* ec = nullptr) noexcept {
    if (destination.empty()) {
        detail::assign_error(ec, std::make_error_code(std::errc::invalid_argument));
        return false;
    }
    const std::uint64_t pid = detail::current_pid();
    for (int attempt = 0; attempt < 16; ++attempt) {
        const std::uint64_t seq = detail::temp_counter().fetch_add(1, std::memory_order_relaxed);
        std::filesystem::path tmp = destination;
        tmp += std::filesystem::path(".tmp." + std::to_string(pid) + "." + std::to_string(seq));

        std::error_code open_ec;
        auto fh = open_file(tmp, FileOpenMode::WriteExclusive, posix_mode, &open_ec);
        if (!fh) {
            if (open_ec == std::errc::file_exists) continue;
            detail::assign_error(ec, open_ec);
            return false;
        }

        bool ok = write_all(*fh, data);
        if (ok) ok = sync_fd(*fh);
        close_file(*fh);
        if (!ok) {
            std::filesystem::remove(tmp, open_ec);
            detail::assign_error(ec, std::make_error_code(std::errc::io_error));
            return false;
        }

#if defined(_WIN32)
        if (!::MoveFileExW(tmp.c_str(), destination.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const std::error_code err = std::error_code(
                static_cast<int>(::GetLastError()), std::system_category());
            ::DeleteFileW(tmp.c_str());
            detail::assign_error(ec, err);
            return false;
        }
        return true;
#else
        if (::rename(tmp.c_str(), destination.c_str()) != 0) {
            const int saved = errno;
            ::unlink(tmp.c_str());
            detail::assign_error(ec, detail::error_errno(saved));
            return false;
        }
        return detail::sync_parent_directory(destination, ec);
#endif
    }
    detail::assign_error(ec, std::make_error_code(std::errc::file_exists));
    return false;
}

// ---------------------------------------------------------------------------
// Sockets, timeouts and peer identity
// ---------------------------------------------------------------------------

#if defined(_WIN32)
using SocketHandle = std::uintptr_t;
inline constexpr SocketHandle kInvalidSocket = static_cast<SocketHandle>(~std::uintptr_t{0});
#else
using SocketHandle = int;
inline constexpr SocketHandle kInvalidSocket = -1;
#endif

inline void ensure_socket_runtime() noexcept {
#if defined(_WIN32)
    static std::once_flag flag;
    std::call_once(flag, []() noexcept {
        WSADATA wsa{};
        (void)::WSAStartup(MAKEWORD(2, 2), &wsa);
    });
#endif
}

namespace detail {
#if defined(_WIN32)
inline std::string utf16_to_utf8(const wchar_t* data, std::size_t len) noexcept {
    if (!data || len == 0) return {};
    const int needed = ::WideCharToMultiByte(
        CP_UTF8, 0, data, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    (void)::WideCharToMultiByte(
        CP_UTF8, 0, data, static_cast<int>(len), out.data(), needed, nullptr, nullptr);
    return out;
}

inline std::string socket_path_string(const std::filesystem::path& path) noexcept {
    const std::wstring& native = path.native();
    return utf16_to_utf8(native.c_str(), native.size());
}
#else
inline std::string socket_path_string(const std::filesystem::path& path) noexcept {
    return path.string();
}
#endif

inline bool fill_sockaddr_un(const std::filesystem::path& path, sockaddr_un& addr) noexcept {
    const std::string s = socket_path_string(path);
    if (s.empty() || s.size() >= sizeof(addr.sun_path)) return false;
    addr = {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, s.c_str(), s.size() + 1);
    return true;
}

#if defined(_WIN32)
inline bool configure_socket_common(SocketHandle) noexcept { return true; }
inline bool set_socket_nonblocking(SocketHandle) noexcept { return true; }
#else
inline bool set_fd_cloexec(int fd) noexcept {
    const int flags = ::fcntl(fd, F_GETFD);
    if (flags < 0) return false;
    return ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

inline bool set_fd_nonblocking(int fd) noexcept {
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0) return false;
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

inline bool configure_socket_common(SocketHandle s) noexcept {
    if (!set_fd_cloexec(s)) return false;
#if defined(SO_NOSIGPIPE)
    const int one = 1;
    (void)::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    return true;
}

inline bool set_socket_nonblocking(SocketHandle s) noexcept {
    return set_fd_nonblocking(s);
}
#endif

inline SocketHandle from_native_socket(
#if defined(_WIN32)
    SOCKET s
#else
    int s
#endif
) noexcept {
    if (s ==
#if defined(_WIN32)
        INVALID_SOCKET
#else
        -1
#endif
    ) return kInvalidSocket;
    return static_cast<SocketHandle>(s);
}

#if defined(_WIN32)
inline SOCKET to_native_socket(SocketHandle s) noexcept {
    return static_cast<SOCKET>(s);
}
#else
inline int to_native_socket(SocketHandle s) noexcept {
    return static_cast<int>(s);
}
#endif

inline bool send_flags_supported() noexcept { return true; }

} // namespace detail

inline void close_socket(SocketHandle s) noexcept {
    if (s == kInvalidSocket) return;
#if defined(_WIN32)
    (void)::closesocket(detail::to_native_socket(s));
#else
    ::close(s);
#endif
}

inline void shutdown_socket(SocketHandle s) noexcept {
    if (s == kInvalidSocket) return;
#if defined(_WIN32)
    (void)::shutdown(detail::to_native_socket(s), SD_BOTH);
#else
    (void)::shutdown(s, SHUT_RDWR);
#endif
}

[[nodiscard]] inline bool set_socket_timeouts(
    SocketHandle s,
    std::chrono::milliseconds recv_timeout,
    std::chrono::milliseconds send_timeout) noexcept {
    if (s == kInvalidSocket) return false;
    const auto recv_ms = std::max<std::int64_t>(0, recv_timeout.count());
    const auto send_ms = std::max<std::int64_t>(0, send_timeout.count());
#if defined(_WIN32)
    const DWORD r = static_cast<DWORD>(std::min<std::int64_t>(recv_ms, 0xFFFFFFFFLL));
    const DWORD t = static_cast<DWORD>(std::min<std::int64_t>(send_ms, 0xFFFFFFFFLL));
    const SOCKET native_sock = detail::to_native_socket(s);
    return ::setsockopt(native_sock, SOL_SOCKET, SO_RCVTIMEO,
                        reinterpret_cast<const char*>(&r), sizeof(r)) == 0 &&
           ::setsockopt(native_sock, SOL_SOCKET, SO_SNDTIMEO,
                        reinterpret_cast<const char*>(&t), sizeof(t)) == 0;
#else
    const auto to_timeval = [](std::int64_t ms) noexcept {
        timeval tv{};
        tv.tv_sec = static_cast<time_t>(ms / 1000);
        tv.tv_usec = static_cast<suseconds_t>((ms % 1000) * 1000);
        return tv;
    };
    const timeval rv = to_timeval(recv_ms);
    const timeval sv = to_timeval(send_ms);
    return ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &rv, sizeof(rv)) == 0 &&
           ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &sv, sizeof(sv)) == 0;
#endif
}

[[nodiscard]] inline bool set_tcp_nodelay(SocketHandle s, bool enable) noexcept {
    if (s == kInvalidSocket) return false;
#if defined(_WIN32)
    const BOOL v = enable ? TRUE : FALSE;
    return ::setsockopt(detail::to_native_socket(s), IPPROTO_TCP, TCP_NODELAY,
                        reinterpret_cast<const char*>(&v), sizeof(v)) == 0;
#else
    const int v = enable ? 1 : 0;
    return ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &v, sizeof(v)) == 0;
#endif
}

[[nodiscard]] inline bool wait_readable(
    SocketHandle s,
    std::chrono::milliseconds timeout) noexcept {
    if (s == kInvalidSocket) return false;
    const auto ms = std::max<std::int64_t>(0, timeout.count());
    const int ms_int = static_cast<int>(std::min<std::int64_t>(ms, 0x7FFFFFFFLL));
#if defined(_WIN32)
    WSAPOLLFD pfd{};
    pfd.fd = detail::to_native_socket(s);
    pfd.events = POLLRDNORM;
    const int rc = ::WSAPoll(&pfd, 1, ms_int);
    return rc > 0 && (pfd.revents & (POLLRDNORM | POLLERR | POLLHUP | POLLNVAL)) != 0;
#else
    pollfd pfd{};
    pfd.fd = s;
    pfd.events = POLLIN;
    int rc = -1;
    do {
        rc = ::poll(&pfd, 1, ms_int);
    } while (rc < 0 && errno == EINTR);
    return rc > 0 && (pfd.revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)) != 0;
#endif
}

[[nodiscard]] inline std::optional<SocketHandle> connect_unix(
    const std::filesystem::path& path,
    std::error_code* ec = nullptr) noexcept {
    ensure_socket_runtime();
    sockaddr_un addr{};
    if (!detail::fill_sockaddr_un(path, addr)) {
        detail::assign_error(ec, std::make_error_code(std::errc::invalid_argument));
        return std::nullopt;
    }
#if defined(_WIN32)
    const SOCKET fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
        detail::assign_error(ec, detail::error_wsa());
        return std::nullopt;
    }
    if (!detail::configure_socket_common(static_cast<SocketHandle>(fd)) ||
        ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        const std::error_code err = detail::error_wsa();
        (void)::closesocket(fd);
        detail::assign_error(ec, err);
        return std::nullopt;
    }
    return static_cast<SocketHandle>(fd);
#else
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        detail::assign_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
    if (!detail::configure_socket_common(fd)) {
        const int saved = errno;
        ::close(fd);
        detail::assign_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    int rc = -1;
    do {
        rc = ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    } while (rc < 0 && errno == EINTR);
    if (rc != 0) {
        const int saved = errno;
        ::close(fd);
        detail::assign_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    return fd;
#endif
}

[[nodiscard]] inline std::optional<SocketHandle> listen_unix(
    const std::filesystem::path& path,
    unsigned posix_mode = 0660,
    int backlog = 64,
    std::error_code* ec = nullptr) noexcept {
    ensure_socket_runtime();
    sockaddr_un addr{};
    if (!detail::fill_sockaddr_un(path, addr)) {
        detail::assign_error(ec, std::make_error_code(std::errc::invalid_argument));
        return std::nullopt;
    }
#if defined(_WIN32)
    (void)::DeleteFileW(path.c_str());
    const SOCKET fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
        detail::assign_error(ec, detail::error_wsa());
        return std::nullopt;
    }
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, backlog) != 0) {
        const std::error_code err = detail::error_wsa();
        (void)::closesocket(fd);
        (void)::DeleteFileW(path.c_str());
        detail::assign_error(ec, err);
        return std::nullopt;
    }
    (void)posix_mode;
    return static_cast<SocketHandle>(fd);
#else
    if (::unlink(path.c_str()) != 0 && errno != ENOENT) {
        detail::assign_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        detail::assign_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
    if (!detail::configure_socket_common(fd) || !detail::set_socket_nonblocking(fd) ||
        ::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::chmod(path.c_str(), static_cast<mode_t>(posix_mode & 0777u)) != 0 ||
        ::listen(fd, backlog) != 0) {
        const int saved = errno;
        ::close(fd);
        (void)::unlink(path.c_str());
        detail::assign_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    return fd;
#endif
}

[[nodiscard]] inline std::optional<SocketHandle> accept_socket(
    SocketHandle server,
    std::error_code* ec = nullptr) noexcept {
    if (server == kInvalidSocket) {
        detail::assign_error(ec, std::make_error_code(std::errc::invalid_argument));
        return std::nullopt;
    }
    ensure_socket_runtime();
#if defined(_WIN32)
    const SOCKET fd = ::accept(detail::to_native_socket(server), nullptr, nullptr);
    if (fd == INVALID_SOCKET) {
        detail::assign_error(ec, detail::error_wsa());
        return std::nullopt;
    }
    return static_cast<SocketHandle>(fd);
#else
    int fd = -1;
    do {
        fd = ::accept(server, nullptr, nullptr);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        detail::assign_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
    if (!detail::configure_socket_common(fd)) {
        const int saved = errno;
        ::close(fd);
        detail::assign_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    return fd;
#endif
}

[[nodiscard]] inline std::optional<SocketHandle> listen_tcp(
    std::string_view host,
    std::uint16_t port,
    int backlog = 128,
    std::error_code* ec = nullptr) noexcept {
    ensure_socket_runtime();
    const std::string host_str(host);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, host_str.c_str(), &addr.sin_addr) != 1) {
        detail::assign_error(ec, std::make_error_code(std::errc::invalid_argument));
        return std::nullopt;
    }
#if defined(_WIN32)
    const SOCKET fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
        detail::assign_error(ec, detail::error_wsa());
        return std::nullopt;
    }
    const BOOL opt = TRUE;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR,
                       reinterpret_cast<const char*>(&opt), sizeof(opt));
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, backlog) != 0) {
        const std::error_code err = detail::error_wsa();
        (void)::closesocket(fd);
        detail::assign_error(ec, err);
        return std::nullopt;
    }
    return static_cast<SocketHandle>(fd);
#else
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        detail::assign_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
    if (!detail::configure_socket_common(fd)) {
        const int saved = errno;
        ::close(fd);
        detail::assign_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    const int opt = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, backlog) != 0) {
        const int saved = errno;
        ::close(fd);
        detail::assign_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    return fd;
#endif
}

[[nodiscard]] inline std::optional<SocketHandle> connect_tcp(
    std::string_view host,
    std::uint16_t port,
    std::error_code* ec = nullptr) noexcept {
    ensure_socket_runtime();
    const std::string host_str(host);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, host_str.c_str(), &addr.sin_addr) != 1) {
        detail::assign_error(ec, std::make_error_code(std::errc::invalid_argument));
        return std::nullopt;
    }
#if defined(_WIN32)
    const SOCKET fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
        detail::assign_error(ec, detail::error_wsa());
        return std::nullopt;
    }
    if (!detail::configure_socket_common(static_cast<SocketHandle>(fd)) ||
        ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        const std::error_code err = detail::error_wsa();
        (void)::closesocket(fd);
        detail::assign_error(ec, err);
        return std::nullopt;
    }
    return static_cast<SocketHandle>(fd);
#else
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        detail::assign_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
    if (!detail::configure_socket_common(fd)) {
        const int saved = errno;
        ::close(fd);
        detail::assign_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    int rc = -1;
    do {
        rc = ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    } while (rc < 0 && errno == EINTR);
    if (rc != 0) {
        const int saved = errno;
        ::close(fd);
        detail::assign_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    return fd;
#endif
}

[[nodiscard]] inline std::uint16_t socket_local_port(SocketHandle s) noexcept {
    if (s == kInvalidSocket) return 0;
    sockaddr_in addr{};
#if defined(_WIN32)
    int len = sizeof(addr);
    if (::getsockname(detail::to_native_socket(s),
                      reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        return 0;
    }
#else
    socklen_t len = sizeof(addr);
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        return 0;
    }
#endif
    return ntohs(addr.sin_port);
}

[[nodiscard]] inline bool send_all(
    SocketHandle s,
    std::span<const std::uint8_t> data) noexcept {
    if (s == kInvalidSocket) return false;
    std::size_t sent = 0;
#if defined(_WIN32)
    const SOCKET fd = detail::to_native_socket(s);
    while (sent < data.size()) {
        const std::size_t remaining = data.size() - sent;
        const int chunk = static_cast<int>(
            std::min<std::size_t>(remaining, 0x7FFFFFFFu));
        const int n = ::send(fd, reinterpret_cast<const char*>(data.data() + sent), chunk, 0);
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
#else
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    while (sent < data.size()) {
        ssize_t n = -1;
        n = ::send(s, data.data() + sent, data.size() - sent, flags);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
#endif
}

[[nodiscard]] inline bool recv_all(
    SocketHandle s,
    std::span<std::uint8_t> destination) noexcept {
    if (s == kInvalidSocket) return false;
    std::size_t received = 0;
#if defined(_WIN32)
    const SOCKET fd = detail::to_native_socket(s);
    while (received < destination.size()) {
        const std::size_t remaining = destination.size() - received;
        const int chunk = static_cast<int>(
            std::min<std::size_t>(remaining, 0x7FFFFFFFu));
        const int n = ::recv(fd, reinterpret_cast<char*>(destination.data() + received), chunk, 0);
        if (n <= 0) return false;
        received += static_cast<std::size_t>(n);
    }
    return true;
#else
    while (received < destination.size()) {
        const ssize_t n = ::recv(s, destination.data() + received, destination.size() - received, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        received += static_cast<std::size_t>(n);
    }
    return true;
#endif
}

// Reads at least one available byte without requiring the buffer to be filled (for incremental
// frames such as HTTP or RESP). Returns std::nullopt on EOF, timeout or error.
[[nodiscard]] inline std::optional<std::size_t> recv_some(
    SocketHandle s,
    std::span<std::uint8_t> destination) noexcept {
    if (s == kInvalidSocket || destination.empty()) return std::nullopt;
#if defined(_WIN32)
    const int chunk = static_cast<int>(
        std::min<std::size_t>(destination.size(), 0x7FFFFFFFu));
    const int n = ::recv(detail::to_native_socket(s),
                         reinterpret_cast<char*>(destination.data()), chunk, 0);
#else
    ssize_t n = -1;
    do {
        n = ::recv(s, destination.data(), destination.size(), 0);
    } while (n < 0 && errno == EINTR);
#endif
    if (n <= 0) return std::nullopt;
    return static_cast<std::size_t>(n);
}

struct PeerIdentity {
    std::optional<std::uint64_t> uid;
    std::optional<std::uint64_t> gid;
    std::optional<std::uint64_t> pid;
    std::string subject;

    [[nodiscard]] bool valid() const noexcept { return !subject.empty(); }
};

[[nodiscard]] inline std::optional<PeerIdentity> peer_identity(SocketHandle s) noexcept {
    if (s == kInvalidSocket) return std::nullopt;
#if defined(_WIN32)
    ensure_socket_runtime();
    ULONG pid = 0;
    DWORD bytes_returned = 0;
    if (::WSAIoctl(detail::to_native_socket(s), SIO_AF_UNIX_GETPEERPID,
                   nullptr, 0, &pid, sizeof(pid), &bytes_returned,
                   nullptr, nullptr) == SOCKET_ERROR) {
        return std::nullopt;
    }
    PeerIdentity id{};
    id.pid = static_cast<std::uint64_t>(pid);
    HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process) {
        HANDLE token = nullptr;
        if (::OpenProcessToken(process, TOKEN_QUERY, &token)) {
            DWORD size = 0;
            (void)::GetTokenInformation(token, TokenUser, nullptr, 0, &size);
            if (size > 0) {
                std::vector<std::uint8_t> buf(size);
                if (::GetTokenInformation(token, TokenUser, buf.data(), size, &size)) {
                    auto* user = reinterpret_cast<TOKEN_USER*>(buf.data());
                    LPWSTR sid_text = nullptr;
                    if (::ConvertSidToStringSidW(user->User.Sid, &sid_text)) {
                        const std::wstring ws(sid_text);
                        id.subject = "sid:" + detail::utf16_to_utf8(ws.c_str(), ws.size());
                        ::LocalFree(sid_text);
                    }
                }
            }
            ::CloseHandle(token);
        }
        ::CloseHandle(process);
    }
    if (id.subject.empty()) id.subject = "pid:" + std::to_string(*id.pid);
    return id;
#elif defined(__APPLE__)
    uid_t uid = 0;
    gid_t gid = 0;
    if (::getpeereid(s, &uid, &gid) != 0) return std::nullopt;
    PeerIdentity id{};
    id.uid = static_cast<std::uint64_t>(uid);
    id.gid = static_cast<std::uint64_t>(gid);
#if defined(LOCAL_PEERPID) && defined(SOL_LOCAL)
    int pid = 0;
    socklen_t len = sizeof(pid);
    if (::getsockopt(s, SOL_LOCAL, LOCAL_PEERPID, &pid, &len) == 0 && pid >= 0) {
        id.pid = static_cast<std::uint64_t>(pid);
    }
#endif
    id.subject = "uid:" + std::to_string(*id.uid);
    return id;
#elif defined(SO_PEERCRED)
    struct ucred cred{};
    socklen_t len = sizeof(cred);
    if (::getsockopt(s, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) return std::nullopt;
    PeerIdentity id{};
    id.uid = static_cast<std::uint64_t>(cred.uid);
    id.gid = static_cast<std::uint64_t>(cred.gid);
    id.pid = static_cast<std::uint64_t>(cred.pid);
    id.subject = "uid:" + std::to_string(*id.uid);
    return id;
#else
    (void)s;
    return std::nullopt;
#endif
}

// ---------------------------------------------------------------------------
// Default paths and environment utilities
// ---------------------------------------------------------------------------

struct DefaultPaths {
    std::filesystem::path socket;
    std::filesystem::path data_dir;
    std::filesystem::path token_file;
};

namespace detail {
inline std::optional<std::filesystem::path> env_path(
    [[maybe_unused]] const char* posix_name,
    [[maybe_unused]] const wchar_t* win_name) noexcept {
#if defined(_WIN32)
    wchar_t buffer[32768];
    const DWORD n = ::GetEnvironmentVariableW(win_name, buffer, 32768);
    if (n > 0 && n < 32768) return std::filesystem::path(std::wstring(buffer, n));
    return std::nullopt;
#else
    const char* v = std::getenv(posix_name);
    if (v && *v) return std::filesystem::path(v);
    return std::nullopt;
#endif
}
} // namespace detail

// Returns the first non-empty environment value, preferring the new VORK_*
// variable and falling back to the legacy KLIB_* name.
[[nodiscard]] inline const char* env_value(const char* primary, const char* legacy) noexcept {
    auto lookup = [](const char* name) noexcept -> const char* {
        if (!name) return nullptr;
#if defined(_WIN32)
        char* value = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&value, &length, name) != 0 || !value) return nullptr;
        thread_local std::string buffer;
        buffer.assign(value);
        std::free(value);
        return buffer.empty() ? nullptr : buffer.c_str();
#else
        const char* v = std::getenv(name);
        return (v && *v) ? v : nullptr;
#endif
    };
    if (const char* v = lookup(primary)) return v;
    if (const char* v = lookup(legacy)) return v;
    return nullptr;
}

[[nodiscard]] inline const DefaultPaths& default_paths() noexcept {
    static const DefaultPaths paths = []() noexcept {
        DefaultPaths p{};
#if defined(_WIN32)
        std::filesystem::path base = detail::env_path(nullptr, L"ProgramData").value_or(
            std::filesystem::path(L"C:\\ProgramData"));
        base /= L"vorkd";
        p.socket = base / L"vortex.sock";
        p.data_dir = base / L"data";
        p.token_file = base / L"http.token";
#elif defined(__APPLE__)
        p.socket = "/var/run/vorkd/vortex.sock";
        p.data_dir = "/usr/local/var/lib/vorkd";
        p.token_file = "/usr/local/etc/vorkd/http.token";
#else
        p.socket = "/run/vorkd/vortex.sock";
        p.data_dir = "/var/lib/vorkd";
        p.token_file = "/etc/vorkd/http.token";
#endif
        if (auto v = detail::env_path("VORK_SOCKET", L"VORK_SOCKET")) p.socket = *v;
        else if (auto legacy = detail::env_path("KLIB_SOCKET", L"KLIB_SOCKET")) p.socket = *legacy;
        if (auto v = detail::env_path("VORK_DATA_DIR", L"VORK_DATA_DIR")) p.data_dir = *v;
        else if (auto legacy = detail::env_path("KLIB_DATA_DIR", L"KLIB_DATA_DIR")) p.data_dir = *legacy;
        if (auto v = detail::env_path("VORK_TOKEN_FILE", L"VORK_TOKEN_FILE")) p.token_file = *v;
        else if (auto legacy = detail::env_path("KLIB_TOKEN_FILE", L"KLIB_TOKEN_FILE")) p.token_file = *legacy;
        return p;
    }();
    return paths;
}

// ---------------------------------------------------------------------------
// Utilities: local time, randomness and signals
// ---------------------------------------------------------------------------

[[nodiscard]] inline bool localtime_safe(std::time_t t, std::tm& out) noexcept {
    out = std::tm{};
#if defined(_WIN32)
    return ::localtime_s(&out, &t) == 0;
#else
    return ::localtime_r(&t, &out) != nullptr;
#endif
}

[[nodiscard]] inline bool secure_random_bytes(std::span<std::uint8_t> out) noexcept {
    if (out.empty()) return true;
#if defined(_WIN32)
    std::size_t done = 0;
    while (done < out.size()) {
        const ULONG chunk = static_cast<ULONG>(
            std::min<std::size_t>(out.size() - done, 0xFFFFFFFFu));
        if (::BCryptGenRandom(nullptr, out.data() + done, chunk,
                              BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            return false;
        }
        done += static_cast<std::size_t>(chunk);
    }
    return true;
#elif defined(__APPLE__)
    ::arc4random_buf(out.data(), out.size());
    return true;
#else
    std::size_t done = 0;
#if defined(__linux__)
    while (done < out.size()) {
        const ssize_t n = ::getrandom(out.data() + done, out.size() - done, 0);
        if (n > 0) {
            done += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    if (done == out.size()) return true;
#endif
    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open("/dev/urandom", flags);
    if (fd < 0) return false;
    while (done < out.size()) {
        const ssize_t n = ::read(fd, out.data() + done, out.size() - done);
        if (n > 0) {
            done += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    ::close(fd);
    return done == out.size();
#endif
}

namespace detail {
inline void (*g_shutdown_handler)() noexcept = nullptr;

inline void shutdown_signal_trampoline(int) noexcept {
    if (g_shutdown_handler) g_shutdown_handler();
}

#if defined(_WIN32)
inline BOOL WINAPI console_ctrl_handler(DWORD type) noexcept {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        if (g_shutdown_handler) g_shutdown_handler();
        return TRUE;
    }
    return FALSE;
}
#endif
} // namespace detail

inline void install_shutdown_handler(void (*handler)() noexcept) noexcept {
    detail::g_shutdown_handler = handler;
#if defined(_WIN32)
    static std::once_flag flag;
    std::call_once(flag, []() noexcept {
        (void)::SetConsoleCtrlHandler(detail::console_ctrl_handler, TRUE);
    });
#else
    (void)std::signal(SIGINT, detail::shutdown_signal_trampoline);
#ifdef SIGTERM
    (void)std::signal(SIGTERM, detail::shutdown_signal_trampoline);
#endif
#endif
}

inline void suppress_sigpipe() noexcept {
#if !defined(_WIN32) && defined(SIGPIPE)
    (void)std::signal(SIGPIPE, SIG_IGN);
#endif
}

// ---------------------------------------------------------------------------
// Hardware
// ---------------------------------------------------------------------------

struct MemoryBytes {
    std::uint64_t total{0};
    std::uint64_t available{0};
};

namespace detail {
inline std::optional<double> read_first_double(const std::filesystem::path& path) noexcept {
    std::ifstream f(path);
    if (!f.is_open()) return std::nullopt;
    double v = 0.0;
    if (!(f >> v)) return std::nullopt;
    return v;
}

inline bool parse_kb_line(const std::string& line, std::uint64_t& kb) noexcept {
    std::istringstream ls(line);
    std::string key;
    std::uint64_t value = 0;
    if (!(ls >> key >> value)) return false;
    kb = value;
    return true;
}
} // namespace detail

[[nodiscard]] inline std::optional<double> hardware_cpu_temperature_c() noexcept {
#if defined(__linux__)
    if (auto direct = detail::read_first_double("/sys/class/thermal/thermal_zone0/temp");
        direct && *direct != 0.0) {
        return *direct / 1000.0;
    }
    std::error_code ec;
    try {
        const std::filesystem::path dir("/sys/class/thermal");
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (ec) break;
            const std::string name = entry.path().filename().string();
            if (name.rfind("thermal_zone", 0) != 0) continue;
            if (auto value = detail::read_first_double(entry.path() / "temp");
                value && *value != 0.0) {
                return *value / 1000.0;
            }
        }
    } catch (...) {
    }
    return std::nullopt;
#else
    return std::nullopt;
#endif
}

[[nodiscard]] inline std::optional<int> hardware_cpu_frequency_mhz() noexcept {
#if defined(__linux__)
    std::optional<double> khz =
        detail::read_first_double("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq");
    if (!khz || *khz <= 0.0) {
        khz = detail::read_first_double("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_cur_freq");
    }
    if (!khz || *khz <= 0.0) return std::nullopt;
    return static_cast<int>(*khz / 1000.0);
#elif defined(__APPLE__)
    std::uint64_t hz = 0;
    std::size_t size = sizeof(hz);
    if (::sysctlbyname("hw.cpufrequency", &hz, &size, nullptr, 0) != 0 || hz == 0) {
        return std::nullopt;
    }
    return static_cast<int>(hz / 1000000ULL);
#else
    return std::nullopt;
#endif
}

[[nodiscard]] inline std::optional<MemoryBytes> hardware_memory_bytes() noexcept {
    MemoryBytes out{};
#if defined(__linux__)
    std::ifstream f("/proc/meminfo");
    if (!f.is_open()) return std::nullopt;
    std::uint64_t kb_total = 0;
    std::uint64_t kb_available = 0;
    std::uint64_t kb_free = 0;
    std::uint64_t kb_buffers = 0;
    std::uint64_t kb_cached = 0;
    std::string line;
    while (std::getline(f, line)) {
        std::uint64_t kb = 0;
        if (!detail::parse_kb_line(line, kb)) continue;
        if (line.rfind("MemTotal:", 0) == 0) kb_total = kb;
        else if (line.rfind("MemAvailable:", 0) == 0) kb_available = kb;
        else if (line.rfind("MemFree:", 0) == 0) kb_free = kb;
        else if (line.rfind("Buffers:", 0) == 0) kb_buffers = kb;
        else if (line.rfind("Cached:", 0) == 0) kb_cached = kb;
    }
    if (kb_total == 0) return std::nullopt;
    if (kb_available == 0) kb_available = kb_free + kb_buffers + kb_cached;
    out.total = kb_total * 1024ULL;
    out.available = kb_available * 1024ULL;
    if (out.available > out.total) out.available = out.total;
    return out;
#elif defined(__APPLE__)
    std::uint64_t total = 0;
    std::size_t size = sizeof(total);
    if (::sysctlbyname("hw.memsize", &total, &size, nullptr, 0) != 0 || total == 0) {
        return std::nullopt;
    }
    out.total = total;
    const mach_port_t host = ::mach_host_self();
    vm_size_t page_size = 0;
    if (::host_page_size(host, &page_size) == KERN_SUCCESS && page_size > 0) {
        vm_statistics64_data_t vm{};
        mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
        if (::host_statistics64(host, HOST_VM_INFO64,
                                reinterpret_cast<host_info64_t>(&vm), &count) == KERN_SUCCESS) {
            const std::uint64_t pages =
                static_cast<std::uint64_t>(vm.free_count) +
                static_cast<std::uint64_t>(vm.inactive_count) +
                static_cast<std::uint64_t>(vm.speculative_count);
            out.available = pages * static_cast<std::uint64_t>(page_size);
            if (out.available > out.total) out.available = out.total;
        }
    }
    (void)::mach_port_deallocate(::mach_task_self(), host);
    return out;
#elif defined(_WIN32)
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (!::GlobalMemoryStatusEx(&ms) || ms.ullTotalPhys == 0) return std::nullopt;
    out.total = static_cast<std::uint64_t>(ms.ullTotalPhys);
    out.available = static_cast<std::uint64_t>(ms.ullAvailPhys);
    return out;
#else
    return std::nullopt;
#endif
}

[[nodiscard]] inline std::optional<double> hardware_load_average_1m() noexcept {
#if defined(__linux__)
    if (auto value = detail::read_first_double("/proc/loadavg"); value && *value >= 0.0) {
        return value;
    }
    return std::nullopt;
#elif defined(__APPLE__)
    double load = 0.0;
    if (::getloadavg(&load, 1) == 1) return load;
    return std::nullopt;
#else
    return std::nullopt;
#endif
}

[[nodiscard]] inline std::optional<double> hardware_uptime_seconds() noexcept {
#if defined(__linux__)
    if (auto value = detail::read_first_double("/proc/uptime"); value && *value >= 0.0) {
        return value;
    }
    return std::nullopt;
#elif defined(__APPLE__)
    int mib[2] = {CTL_KERN, KERN_BOOTTIME};
    timeval boot{};
    std::size_t size = sizeof(boot);
    if (::sysctl(mib, 2, &boot, &size, nullptr, 0) == 0) {
        const std::time_t now = ::time(nullptr);
        if (now >= boot.tv_sec) {
            return static_cast<double>(now - boot.tv_sec);
        }
    }
    return std::nullopt;
#elif defined(_WIN32)
    return static_cast<double>(::GetTickCount64()) / 1000.0;
#else
    return std::nullopt;
#endif
}

[[nodiscard]] inline std::filesystem::path hardware_root_path() noexcept {
#if defined(_WIN32)
    wchar_t buffer[64];
    const DWORD n = ::GetEnvironmentVariableW(L"SystemDrive", buffer, 64);
    if (n > 0 && n < 64) {
        std::wstring root(buffer, n);
        if (root.back() != L'\\') root.push_back(L'\\');
        return std::filesystem::path(root);
    }
    return std::filesystem::path(L"C:\\");
#else
    return std::filesystem::path("/");
#endif
}

} // namespace vork::platform
