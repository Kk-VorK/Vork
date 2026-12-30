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
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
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
#include <mswsock.h>
#include <bcrypt.h>
#include <sddl.h>
#ifndef SIO_AF_UNIX_GETPEERPID
#define SIO_AF_UNIX_GETPEERPID _WSAIOR(IOC_WS2, 45)
#endif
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
        path.c_str(), access,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        with_sd ? &sa : nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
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
inline constexpr std::uintptr_t kPipeFlag =
    std::uintptr_t{1} << (sizeof(std::uintptr_t) * 8 - 1);
inline constexpr std::uintptr_t kPipeListenerFlag =
    std::uintptr_t{1} << (sizeof(std::uintptr_t) * 8 - 2);
inline constexpr std::uintptr_t kPipeTagMask = kPipeFlag | kPipeListenerFlag;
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

[[nodiscard]] inline bool is_named_pipe_path(const std::filesystem::path& path) noexcept {
#if defined(_WIN32)
    std::wstring name = path.wstring();
    for (auto& c : name) {
        if (c == L'/') c = L'\\';
    }
    if (name.size() <= 9) return false;
    if (!(name[0] == L'\\' && name[1] == L'\\' && name[2] == L'.' && name[3] == L'\\')) {
        return false;
    }
    const auto equal_ci = [&](std::size_t index, wchar_t expected) noexcept {
        wchar_t c = name[index];
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c + 32);
        return c == expected;
    };
    return equal_ci(4, L'p') && equal_ci(5, L'i') && equal_ci(6, L'p') &&
           equal_ci(7, L'e') && name[8] == L'\\';
#else
    (void)path;
    return false;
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

inline std::wstring normalized_pipe_name(const std::filesystem::path& path) noexcept {
    if (!is_named_pipe_path(path)) return {};
    std::wstring name = path.wstring();
    for (auto& c : name) {
        if (c == L'/') c = L'\\';
    }
    name[0] = L'\\';
    name[1] = L'\\';
    name[2] = L'.';
    name[3] = L'\\';
    for (std::size_t i = 4; i < name.size(); ++i) {
        if (name[i] >= L'A' && name[i] <= L'Z') {
            name[i] = static_cast<wchar_t>(name[i] + 32);
        }
    }
    return name;
}

inline bool is_pipe_handle(SocketHandle s) noexcept {
    return (s & kPipeFlag) != 0;
}

inline bool is_pipe_listener_handle(SocketHandle s) noexcept {
    return (s & kPipeTagMask) == kPipeTagMask;
}

inline HANDLE to_native_pipe(SocketHandle s) noexcept {
    return reinterpret_cast<HANDLE>(s & ~kPipeTagMask);
}

inline SocketHandle from_native_pipe(HANDLE h) noexcept {
    if (!h || h == INVALID_HANDLE_VALUE) return kInvalidSocket;
    return reinterpret_cast<std::uintptr_t>(h) | kPipeFlag;
}

inline std::uintptr_t handle_key(HANDLE h) noexcept {
    return reinterpret_cast<std::uintptr_t>(h);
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
    return static_cast<SOCKET>(s & ~kPipeTagMask);
}

struct PipeTimeouts {
    std::chrono::milliseconds recv{15000};
    std::chrono::milliseconds send{15000};
};

struct PipeListenerState {
    HANDLE handle{INVALID_HANDLE_VALUE};
    HANDLE mutex{nullptr};
    HANDLE event{nullptr};
    OVERLAPPED ov{};
    bool pending{false};
    bool connected{false};
    std::wstring name;
    std::mutex mtx;
};

inline std::mutex& pipe_registry_mutex() noexcept {
    static std::mutex mtx;
    return mtx;
}

inline std::unordered_map<std::uintptr_t, PipeTimeouts>& pipe_timeouts_map() noexcept {
    static std::unordered_map<std::uintptr_t, PipeTimeouts> map;
    return map;
}

inline std::unordered_map<SocketHandle, std::shared_ptr<PipeListenerState>>&
pipe_listener_map() noexcept {
    static std::unordered_map<SocketHandle, std::shared_ptr<PipeListenerState>> map;
    return map;
}

inline PipeTimeouts pipe_timeouts_for(HANDLE h) noexcept {
    const std::uintptr_t key = handle_key(h);
    std::lock_guard lock(pipe_registry_mutex());
    auto& map = pipe_timeouts_map();
    const auto it = map.find(key);
    if (it != map.end()) return it->second;
    return PipeTimeouts{};
}

inline void pipe_set_timeouts(HANDLE h,
                              std::chrono::milliseconds recv_timeout,
                              std::chrono::milliseconds send_timeout) noexcept {
    const std::uintptr_t key = handle_key(h);
    PipeTimeouts value;
    value.recv = std::chrono::milliseconds(std::max<std::int64_t>(0, recv_timeout.count()));
    value.send = std::chrono::milliseconds(std::max<std::int64_t>(0, send_timeout.count()));
    std::lock_guard lock(pipe_registry_mutex());
    pipe_timeouts_map()[key] = value;
}

inline void pipe_forget_timeouts(HANDLE h) noexcept {
    const std::uintptr_t key = handle_key(h);
    std::lock_guard lock(pipe_registry_mutex());
    pipe_timeouts_map().erase(key);
}

inline SocketHandle allocate_pipe_listener_id() noexcept {
    static std::atomic<std::uintptr_t> next_id{1};
    const std::uintptr_t id = next_id.fetch_add(1, std::memory_order_relaxed);
    return kPipeTagMask | (id & ~kPipeTagMask);
}

inline HANDLE create_pipe_instance(const std::wstring& name, DWORD& error) noexcept {
    SECURITY_ATTRIBUTES sa{};
    PSECURITY_DESCRIPTOR sd = nullptr;
    const bool with_sd = ::ConvertStringSecurityDescriptorToSecurityDescriptorW(
                             L"D:P(A;;FA;;;OW)(A;;FA;;;SY)", SDDL_REVISION_1, &sd, nullptr) != 0;
    if (with_sd) {
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = sd;
        sa.bInheritHandle = FALSE;
    }
    const DWORD open_mode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
    const HANDLE handle = ::CreateNamedPipeW(
        name.c_str(), open_mode,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, with_sd ? &sa : nullptr);
    error = (handle == INVALID_HANDLE_VALUE) ? ::GetLastError() : 0;
    if (sd) ::LocalFree(sd);
    return handle;
}

inline HANDLE create_pipe_listener_mutex(const std::wstring& name, DWORD& error) noexcept {
    // A named mutex owns the endpoint while a server is alive. This avoids
    // FILE_FLAG_FIRST_PIPE_INSTANCE failing on client handles that linger after
    // a previous server instance was terminated.
    std::uint64_t hash = 1469598103934665603ULL;
    for (const wchar_t c : name) {
        hash ^= static_cast<std::uint64_t>(c);
        hash *= 1099511628211ULL;
    }
    const std::wstring mutex_name =
        L"Local\\vorkd-ipc-" + std::to_wstring(hash);
    ::SetLastError(0);
    const HANDLE m = ::CreateMutexW(nullptr, TRUE, mutex_name.c_str());
    if (!m) {
        error = ::GetLastError();
        return nullptr;
    }
    error = (::GetLastError() == ERROR_ALREADY_EXISTS) ? ERROR_ACCESS_DENIED : 0;
    if (error != 0) {
        ::CloseHandle(m);
        return nullptr;
    }
    return m;
}

inline bool pipe_listener_wait_locked(PipeListenerState& st,
                                      std::chrono::milliseconds timeout) noexcept {
    if (st.connected) return true;
    if (!st.handle || st.handle == INVALID_HANDLE_VALUE || !st.event) return false;
    if (!st.pending) {
        ::ResetEvent(st.event);
        std::memset(&st.ov, 0, sizeof(st.ov));
        st.ov.hEvent = st.event;
        const BOOL ok = ::ConnectNamedPipe(st.handle, &st.ov);
        if (ok) {
            st.connected = true;
            return true;
        }
        const DWORD err = ::GetLastError();
        if (err == ERROR_PIPE_CONNECTED || err == ERROR_NO_DATA) {
            st.connected = true;
            return true;
        }
        if (err != ERROR_IO_PENDING) return false;
        st.pending = true;
    }
    const DWORD wait_ms = timeout.count() <= 0
        ? 0u
        : static_cast<DWORD>(std::min<std::int64_t>(timeout.count(), 0x7FFFFFFFLL));
    const DWORD wait = ::WaitForSingleObject(st.event, wait_ms);
    if (wait == WAIT_OBJECT_0) {
        DWORD bytes = 0;
        const BOOL ok = ::GetOverlappedResult(st.handle, &st.ov, &bytes, FALSE);
        const DWORD err = ok ? 0u : ::GetLastError();
        st.pending = false;
        if (ok || err == ERROR_PIPE_CONNECTED || err == ERROR_NO_DATA) {
            st.connected = true;
            return true;
        }
        return false;
    }
    if (wait == WAIT_TIMEOUT) return false;
    (void)::CancelIoEx(st.handle, &st.ov);
    st.pending = false;
    return false;
}

inline std::shared_ptr<PipeListenerState> pipe_listener_for(SocketHandle s) noexcept {
    std::lock_guard lock(pipe_registry_mutex());
    const auto it = pipe_listener_map().find(s);
    return it == pipe_listener_map().end() ? nullptr : it->second;
}

inline std::optional<std::size_t> pipe_read_some(HANDLE h,
                                                 std::uint8_t* dst,
                                                 std::size_t len,
                                                 std::chrono::milliseconds timeout) noexcept {
    if (!h || h == INVALID_HANDLE_VALUE || !dst || len == 0) return std::nullopt;
    HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event) return std::nullopt;
    OVERLAPPED ov{};
    ov.hEvent = event;
    DWORD bytes = 0;
    const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(len, 0x7FFFFFFFu));
    BOOL ok = ::ReadFile(h, dst, chunk, &bytes, &ov);
    if (!ok) {
        const DWORD err = ::GetLastError();
        if (err != ERROR_IO_PENDING) {
            ::CloseHandle(event);
            return std::nullopt;
        }
        const DWORD wait_ms = timeout.count() <= 0
            ? INFINITE
            : static_cast<DWORD>(std::min<std::int64_t>(timeout.count(), 0x7FFFFFFFLL));
        const DWORD wait = ::WaitForSingleObject(event, wait_ms);
        if (wait != WAIT_OBJECT_0) {
            (void)::CancelIoEx(h, &ov);
            DWORD ignored = 0;
            (void)::GetOverlappedResult(h, &ov, &ignored, TRUE);
            ::CloseHandle(event);
            return std::nullopt;
        }
        ok = ::GetOverlappedResult(h, &ov, &bytes, FALSE);
        if (!ok) {
            ::CloseHandle(event);
            return std::nullopt;
        }
    }
    ::CloseHandle(event);
    if (bytes == 0) return std::nullopt;
    return static_cast<std::size_t>(bytes);
}

inline bool pipe_write_all(HANDLE h,
                           const std::uint8_t* data,
                           std::size_t len,
                           std::chrono::milliseconds timeout) noexcept {
    if (!h || h == INVALID_HANDLE_VALUE) return false;
    std::size_t written = 0;
    while (written < len) {
        HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!event) return false;
        OVERLAPPED ov{};
        ov.hEvent = event;
        DWORD bytes = 0;
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(len - written, 0x7FFFFFFFu));
        BOOL ok = ::WriteFile(h, data + written, chunk, &bytes, &ov);
        if (!ok) {
            const DWORD err = ::GetLastError();
            if (err != ERROR_IO_PENDING) {
                ::CloseHandle(event);
                return false;
            }
            const DWORD wait_ms = timeout.count() <= 0
                ? INFINITE
                : static_cast<DWORD>(std::min<std::int64_t>(timeout.count(), 0x7FFFFFFFLL));
            const DWORD wait = ::WaitForSingleObject(event, wait_ms);
            if (wait != WAIT_OBJECT_0) {
                (void)::CancelIoEx(h, &ov);
                DWORD ignored = 0;
                (void)::GetOverlappedResult(h, &ov, &ignored, TRUE);
                ::CloseHandle(event);
                return false;
            }
            ok = ::GetOverlappedResult(h, &ov, &bytes, FALSE);
            if (!ok) {
                ::CloseHandle(event);
                return false;
            }
        }
        ::CloseHandle(event);
        if (bytes == 0) return false;
        written += static_cast<std::size_t>(bytes);
    }
    return true;
}

inline bool pipe_wait_readable(HANDLE h, std::chrono::milliseconds timeout) noexcept {
    if (!h || h == INVALID_HANDLE_VALUE) return false;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        DWORD available = 0;
        if (::PeekNamedPipe(h, nullptr, 0, nullptr, &available, nullptr)) {
            if (available > 0) return true;
        } else {
            const DWORD err = ::GetLastError();
            if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED ||
                err == ERROR_NO_DATA) {
                return true;
            }
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) return false;
        ::Sleep(5);
    }
}

inline SOCKET to_winsock(SocketHandle s, bool& is_pipe) noexcept {
    is_pipe = is_pipe_handle(s);
    if (is_pipe) return INVALID_SOCKET;
    return static_cast<SOCKET>(s & ~kPipeTagMask);
}

inline std::string process_sid_string(HANDLE process) noexcept {
    HANDLE token = nullptr;
    if (!::OpenProcessToken(process, TOKEN_QUERY, &token)) return {};
    DWORD size = 0;
    (void)::GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::string result;
    if (size > 0) {
        std::vector<std::uint8_t> buf(size);
        if (::GetTokenInformation(token, TokenUser, buf.data(), size, &size)) {
            auto* user = reinterpret_cast<TOKEN_USER*>(buf.data());
            LPWSTR sid_text = nullptr;
            if (::ConvertSidToStringSidW(user->User.Sid, &sid_text)) {
                const std::wstring ws(sid_text);
                result = utf16_to_utf8(ws.c_str(), ws.size());
                ::LocalFree(sid_text);
            }
        }
    }
    ::CloseHandle(token);
    return result;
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
    if (detail::is_pipe_handle(s)) {
        if (detail::is_pipe_listener_handle(s)) {
            std::shared_ptr<detail::PipeListenerState> state;
            {
                std::lock_guard lock(detail::pipe_registry_mutex());
                auto& map = detail::pipe_listener_map();
                auto it = map.find(s);
                if (it != map.end()) {
                    state = std::move(it->second);
                    map.erase(it);
                }
            }
            if (state) {
                std::lock_guard lock(state->mtx);
                if (state->handle && state->handle != INVALID_HANDLE_VALUE) {
                    (void)::CancelIoEx(state->handle, nullptr);
                    ::CloseHandle(state->handle);
                    state->handle = INVALID_HANDLE_VALUE;
                }
                if (state->mutex) {
                    ::CloseHandle(state->mutex);
                    state->mutex = nullptr;
                }
                if (state->event) {
                    ::CloseHandle(state->event);
                    state->event = nullptr;
                }
            }
        } else {
            const HANDLE raw = detail::to_native_pipe(s);
            detail::pipe_forget_timeouts(raw);
            if (raw && raw != INVALID_HANDLE_VALUE) ::CloseHandle(raw);
        }
        return;
    }
    (void)::closesocket(detail::to_native_socket(s));
#else
    ::close(s);
#endif
}

inline void shutdown_socket(SocketHandle s) noexcept {
    if (s == kInvalidSocket) return;
#if defined(_WIN32)
    if (detail::is_pipe_handle(s)) {
        if (detail::is_pipe_listener_handle(s)) {
            if (auto state = detail::pipe_listener_for(s)) {
                std::lock_guard lock(state->mtx);
                if (state->handle && state->handle != INVALID_HANDLE_VALUE) {
                    (void)::CancelIoEx(state->handle, nullptr);
                }
            }
        } else {
            const HANDLE raw = detail::to_native_pipe(s);
            if (raw && raw != INVALID_HANDLE_VALUE) {
                (void)::CancelIoEx(raw, nullptr);
                (void)::DisconnectNamedPipe(raw);
            }
        }
        return;
    }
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
    if (detail::is_pipe_handle(s)) {
        if (detail::is_pipe_listener_handle(s)) return true;
        detail::pipe_set_timeouts(detail::to_native_pipe(s), recv_timeout, send_timeout);
        return true;
    }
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
    if (detail::is_pipe_handle(s)) return true;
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
    if (detail::is_pipe_handle(s)) {
        if (detail::is_pipe_listener_handle(s)) {
            auto state = detail::pipe_listener_for(s);
            if (!state) return false;
            std::lock_guard lock(state->mtx);
            if (!state->handle || state->handle == INVALID_HANDLE_VALUE) return false;
            return detail::pipe_listener_wait_locked(*state, timeout);
        }
        return detail::pipe_wait_readable(detail::to_native_pipe(s), timeout);
    }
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
#if defined(_WIN32)
    if (is_named_pipe_path(path)) {
        const std::wstring name = detail::normalized_pipe_name(path);
        if (name.empty()) {
            detail::assign_error(ec, std::make_error_code(std::errc::invalid_argument));
            return std::nullopt;
        }
        // The server briefly has no free listening instance between accepting a
        // connection and creating the next pipe instance, so both ERROR_PIPE_BUSY
        // and ERROR_FILE_NOT_FOUND are retried within a short deadline.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        for (;;) {
            HANDLE h = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                     OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (h != INVALID_HANDLE_VALUE && h != nullptr) {
                return detail::from_native_pipe(h);
            }
            const DWORD err = ::GetLastError();
            if ((err == ERROR_PIPE_BUSY || err == ERROR_FILE_NOT_FOUND) &&
                std::chrono::steady_clock::now() < deadline) {
                if (err == ERROR_PIPE_BUSY) {
                    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - std::chrono::steady_clock::now());
                    const DWORD wait_ms = static_cast<DWORD>(
                        std::min<std::int64_t>(std::max<std::int64_t>(1, remaining.count()), 100));
                    if (::WaitNamedPipeW(name.c_str(), wait_ms) != 0) continue;
                    const DWORD wait_err = ::GetLastError();
                    if (wait_err == ERROR_SEM_TIMEOUT || wait_err == ERROR_FILE_NOT_FOUND) {
                        continue;
                    }
                    detail::assign_error(ec, std::error_code(
                        static_cast<int>(wait_err), std::system_category()));
                    return std::nullopt;
                }
                ::Sleep(2);
                continue;
            }
            detail::assign_error(ec, std::error_code(
                static_cast<int>(err), std::system_category()));
            return std::nullopt;
        }
    }
#endif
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
#if defined(_WIN32)
    if (is_named_pipe_path(path)) {
        const std::wstring name = detail::normalized_pipe_name(path);
        if (name.empty()) {
            detail::assign_error(ec, std::make_error_code(std::errc::invalid_argument));
            return std::nullopt;
        }
        auto state = std::make_shared<detail::PipeListenerState>();
        state->name = name;
        DWORD err = 0;
        state->mutex = detail::create_pipe_listener_mutex(name, err);
        if (!state->mutex) {
            detail::assign_error(ec, std::error_code(
                static_cast<int>(err), std::system_category()));
            return std::nullopt;
        }
        HANDLE first = detail::create_pipe_instance(name, err);
        if (first == INVALID_HANDLE_VALUE) {
            ::CloseHandle(state->mutex);
            state->mutex = nullptr;
            detail::assign_error(ec, std::error_code(
                static_cast<int>(err), std::system_category()));
            return std::nullopt;
        }
        state->handle = first;
        state->event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!state->event) {
            const DWORD e = ::GetLastError();
            ::CloseHandle(first);
            ::CloseHandle(state->mutex);
            state->mutex = nullptr;
            detail::assign_error(ec, std::error_code(
                static_cast<int>(e), std::system_category()));
            return std::nullopt;
        }
        const SocketHandle listener = detail::allocate_pipe_listener_id();
        {
            std::lock_guard lock(detail::pipe_registry_mutex());
            detail::pipe_listener_map()[listener] = std::move(state);
        }
        (void)posix_mode;
        (void)backlog;
        return listener;
    }
#endif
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
    if (detail::is_pipe_handle(server)) {
        if (!detail::is_pipe_listener_handle(server)) {
            detail::assign_error(ec, std::make_error_code(std::errc::invalid_argument));
            return std::nullopt;
        }
        auto state = detail::pipe_listener_for(server);
        if (!state) {
            detail::assign_error(ec, std::make_error_code(std::errc::invalid_argument));
            return std::nullopt;
        }
        std::lock_guard lock(state->mtx);
        if (!state->handle || state->handle == INVALID_HANDLE_VALUE ||
            !detail::pipe_listener_wait_locked(*state, std::chrono::milliseconds(0))) {
            detail::assign_error(ec, std::make_error_code(std::errc::operation_would_block));
            return std::nullopt;
        }
        HANDLE connected = state->handle;
        state->handle = INVALID_HANDLE_VALUE;
        state->connected = false;
        state->pending = false;
        std::memset(&state->ov, 0, sizeof(state->ov));
        DWORD create_error = 0;
        HANDLE next = detail::create_pipe_instance(state->name, create_error);
        if (next != INVALID_HANDLE_VALUE && next != nullptr) {
            state->handle = next;
        }
        return detail::from_native_pipe(connected);
    }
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
    const SOCKET fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET) {
        detail::assign_error(ec, detail::error_wsa());
        return std::nullopt;
    }
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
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
    if (detail::is_pipe_handle(s)) {
        if (data.empty()) return true;
        const HANDLE raw = detail::to_native_pipe(s);
        const detail::PipeTimeouts timeouts = detail::pipe_timeouts_for(raw);
        return detail::pipe_write_all(raw, data.data(), data.size(), timeouts.send);
    }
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
    if (detail::is_pipe_handle(s)) {
        const HANDLE raw = detail::to_native_pipe(s);
        const detail::PipeTimeouts timeouts = detail::pipe_timeouts_for(raw);
        while (received < destination.size()) {
            auto n = detail::pipe_read_some(
                raw, destination.data() + received, destination.size() - received,
                timeouts.recv);
            if (!n || *n == 0) return false;
            received += *n;
        }
        return true;
    }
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
    if (detail::is_pipe_handle(s)) {
        const HANDLE raw = detail::to_native_pipe(s);
        const detail::PipeTimeouts timeouts = detail::pipe_timeouts_for(raw);
        return detail::pipe_read_some(raw, destination.data(), destination.size(),
                                      timeouts.recv);
    }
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

#if defined(_WIN32)
namespace detail {
inline PeerIdentity identity_for_pid(DWORD pid) noexcept {
    PeerIdentity id{};
    id.pid = static_cast<std::uint64_t>(pid);
    HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process) {
        const std::string sid = process_sid_string(process);
        ::CloseHandle(process);
        if (!sid.empty()) id.subject = "sid:" + sid;
    }
    if (id.subject.empty()) id.subject = "pid:" + std::to_string(pid);
    return id;
}
} // namespace detail
#endif

[[nodiscard]] inline PeerIdentity current_process_identity() noexcept {
#if defined(_WIN32)
    return detail::identity_for_pid(::GetCurrentProcessId());
#else
    PeerIdentity id{};
    id.uid = static_cast<std::uint64_t>(::getuid());
    id.gid = static_cast<std::uint64_t>(::getgid());
    id.pid = static_cast<std::uint64_t>(::getpid());
    id.subject = "uid:" + std::to_string(*id.uid);
    return id;
#endif
}

[[nodiscard]] inline std::optional<PeerIdentity> peer_identity(SocketHandle s) noexcept {
    if (s == kInvalidSocket) return std::nullopt;
#if defined(_WIN32)
    if (detail::is_pipe_handle(s)) {
        const HANDLE raw = detail::to_native_pipe(s);
        DWORD pid = 0;
        if (!::GetNamedPipeClientProcessId(raw, &pid)) {
            if (!::GetNamedPipeServerProcessId(raw, &pid)) return std::nullopt;
        }
        return detail::identity_for_pid(pid);
    }
    ensure_socket_runtime();
    ULONG pid = 0;
    DWORD bytes_returned = 0;
    if (::WSAIoctl(detail::to_native_socket(s), SIO_AF_UNIX_GETPEERPID,
                   nullptr, 0, &pid, sizeof(pid), &bytes_returned,
                   nullptr, nullptr) == SOCKET_ERROR) {
        return std::nullopt;
    }
    return detail::identity_for_pid(static_cast<DWORD>(pid));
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
        p.socket = std::filesystem::path(L"\\\\.\\pipe\\vorkd-vortex");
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
