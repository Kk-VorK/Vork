#pragma once

// Capa de abstraccion multiplataforma de klib.
// Header-only; concentra las primitivas de memoria, archivos, sockets,
// identidad de peer, hardware y utilidades dependientes del sistema operativo.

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

namespace klib::platform {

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
// Memoria y paginas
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
// Archivos, sincronizacion y escritura atomica
// ---------------------------------------------------------------------------

#if defined(_WIN32)
using FileHandle = void*;
inline constexpr FileHandle kInvalidFileHandle =
    reinterpret_cast<FileHandle>(static_cast<std::intptr_t>(-1));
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

inline void asignar_error(std::error_code* ec, std::error_code valor) noexcept {
    if (ec) *ec = valor;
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
    static std::atomic<std::uint64_t> contador{0};
    return contador;
}

} // namespace detail

[[nodiscard]] inline std::optional<FileHandle> open_file(
    const std::filesystem::path& ruta,
    FileOpenMode modo,
    unsigned posix_mode = 0600,
    std::error_code* ec = nullptr) noexcept {
#if defined(_WIN32)
    DWORD acceso = GENERIC_READ;
    DWORD disposicion = OPEN_EXISTING;
    switch (modo) {
        case FileOpenMode::ReadOnly:
            acceso = GENERIC_READ;
            disposicion = OPEN_EXISTING;
            break;
        case FileOpenMode::WriteTruncate:
            acceso = GENERIC_WRITE;
            disposicion = CREATE_ALWAYS;
            break;
        case FileOpenMode::WriteExclusive:
            acceso = GENERIC_WRITE;
            disposicion = CREATE_NEW;
            break;
        case FileOpenMode::Append:
            acceso = FILE_APPEND_DATA | SYNCHRONIZE | GENERIC_READ;
            disposicion = OPEN_ALWAYS;
            break;
    }
    SECURITY_ATTRIBUTES sa{};
    PSECURITY_DESCRIPTOR sd = nullptr;
    const bool con_sd = ::ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"D:P(A;;FA;;;OW)(A;;FA;;;SY)", SDDL_REVISION_1, &sd, nullptr) != 0;
    if (con_sd) {
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = sd;
        sa.bInheritHandle = FALSE;
    }
    const HANDLE h = ::CreateFileW(
        ruta.c_str(), acceso, FILE_SHARE_READ, con_sd ? &sa : nullptr,
        disposicion, FILE_ATTRIBUTE_NORMAL, nullptr);
    const DWORD error_creacion = (h == INVALID_HANDLE_VALUE) ? ::GetLastError() : 0;
    if (sd) ::LocalFree(sd);
    if (h == INVALID_HANDLE_VALUE) {
        detail::asignar_error(ec, std::error_code(
            static_cast<int>(error_creacion), std::system_category()));
        return std::nullopt;
    }
    (void)posix_mode;
    return static_cast<FileHandle>(h);
#else
    int flags = O_RDONLY;
    switch (modo) {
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
        fd = ::open(ruta.c_str(), flags, static_cast<mode_t>(posix_mode & 0777u));
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        detail::asignar_error(ec, detail::error_errno(errno));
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

[[nodiscard]] inline bool file_size(FileHandle fd, std::uint64_t& tamano) noexcept {
    tamano = 0;
    if (fd == kInvalidFileHandle) return false;
#if defined(_WIN32)
    LARGE_INTEGER li{};
    if (!::GetFileSizeEx(static_cast<HANDLE>(fd), &li) || li.QuadPart < 0) return false;
    tamano = static_cast<std::uint64_t>(li.QuadPart);
    return true;
#else
    struct stat st{};
    if (::fstat(fd, &st) != 0 || st.st_size < 0) return false;
    tamano = static_cast<std::uint64_t>(st.st_size);
    return true;
#endif
}

[[nodiscard]] inline bool write_all(
    FileHandle fd,
    std::span<const std::uint8_t> datos) noexcept {
    if (fd == kInvalidFileHandle) return false;
    std::size_t escritos = 0;
#if defined(_WIN32)
    HANDLE h = static_cast<HANDLE>(fd);
    while (escritos < datos.size()) {
        const std::size_t restante = datos.size() - escritos;
        const DWORD lote = static_cast<DWORD>(
            std::min<std::size_t>(restante, static_cast<std::size_t>(0xFFFFFFFFu)));
        DWORD n = 0;
        if (!::WriteFile(h, datos.data() + escritos, lote, &n, nullptr) || n == 0) return false;
        escritos += static_cast<std::size_t>(n);
    }
    return true;
#else
    while (escritos < datos.size()) {
        const ssize_t n = ::write(fd, datos.data() + escritos, datos.size() - escritos);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        escritos += static_cast<std::size_t>(n);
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
    const std::filesystem::path& ruta,
    std::vector<std::uint8_t>& salida,
    std::error_code* ec = nullptr) noexcept {
    salida.clear();
    std::error_code open_ec;
    auto fh = open_file(ruta, FileOpenMode::ReadOnly, 0, &open_ec);
    if (!fh) {
        detail::asignar_error(ec, open_ec);
        return false;
    }
    std::uint64_t tam = 0;
    if (!file_size(*fh, tam) || tam > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        close_file(*fh);
        detail::asignar_error(ec, std::make_error_code(std::errc::invalid_argument));
        return false;
    }
    salida.resize(static_cast<std::size_t>(tam));
    std::size_t leidos = 0;
    bool ok = true;
#if defined(_WIN32)
    HANDLE h = static_cast<HANDLE>(*fh);
    while (leidos < salida.size()) {
        const std::size_t restante = salida.size() - leidos;
        const DWORD lote = static_cast<DWORD>(
            std::min<std::size_t>(restante, static_cast<std::size_t>(0xFFFFFFFFu)));
        DWORD n = 0;
        if (!::ReadFile(h, salida.data() + leidos, lote, &n, nullptr)) {
            ok = false;
            break;
        }
        if (n == 0) break;
        leidos += static_cast<std::size_t>(n);
    }
#else
    while (leidos < salida.size()) {
        const ssize_t n = ::read(*fh, salida.data() + leidos, salida.size() - leidos);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (n == 0) break;
        leidos += static_cast<std::size_t>(n);
    }
#endif
    if (ok && leidos != salida.size()) ok = false;
    if (!ok) salida.clear();
    if (!ok) detail::asignar_error(ec, std::make_error_code(std::errc::io_error));
    close_file(*fh);
    return ok;
}

namespace detail {
#if !defined(_WIN32)
inline bool sync_parent_directory(const std::filesystem::path& destino, std::error_code* ec) noexcept {
    std::filesystem::path padre = destino.parent_path();
    if (padre.empty()) padre = std::filesystem::path(".");
    int flags = O_RDONLY;
#ifdef O_DIRECTORY
    flags |= O_DIRECTORY;
#endif
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int dfd = -1;
    do {
        dfd = ::open(padre.c_str(), flags);
    } while (dfd < 0 && errno == EINTR);
    if (dfd < 0) {
        asignar_error(ec, error_errno(errno));
        return false;
    }
    int rc = -1;
    do {
        rc = ::fsync(dfd);
    } while (rc < 0 && errno == EINTR);
    const int saved = (rc == 0) ? 0 : errno;
    ::close(dfd);
    if (rc != 0 && saved != EINVAL && saved != ENOTSUP && saved != EROFS) {
        asignar_error(ec, error_errno(saved));
        return false;
    }
    return true;
}
#endif
} // namespace detail

[[nodiscard]] inline bool atomic_write_file(
    const std::filesystem::path& destino,
    std::span<const std::uint8_t> datos,
    unsigned posix_mode = 0600,
    std::error_code* ec = nullptr) noexcept {
    if (destino.empty()) {
        detail::asignar_error(ec, std::make_error_code(std::errc::invalid_argument));
        return false;
    }
    const std::uint64_t pid = detail::current_pid();
    for (int intento = 0; intento < 16; ++intento) {
        const std::uint64_t seq = detail::temp_counter().fetch_add(1, std::memory_order_relaxed);
        std::filesystem::path tmp = destino;
        tmp += std::filesystem::path(".tmp." + std::to_string(pid) + "." + std::to_string(seq));

        std::error_code open_ec;
        auto fh = open_file(tmp, FileOpenMode::WriteExclusive, posix_mode, &open_ec);
        if (!fh) {
            if (open_ec == std::errc::file_exists) continue;
            detail::asignar_error(ec, open_ec);
            return false;
        }

        bool ok = write_all(*fh, datos);
        if (ok) ok = sync_fd(*fh);
        close_file(*fh);
        if (!ok) {
            std::filesystem::remove(tmp, open_ec);
            detail::asignar_error(ec, std::make_error_code(std::errc::io_error));
            return false;
        }

#if defined(_WIN32)
        if (!::MoveFileExW(tmp.c_str(), destino.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const std::error_code err = std::error_code(
                static_cast<int>(::GetLastError()), std::system_category());
            ::DeleteFileW(tmp.c_str());
            detail::asignar_error(ec, err);
            return false;
        }
        return true;
#else
        if (::rename(tmp.c_str(), destino.c_str()) != 0) {
            const int saved = errno;
            ::unlink(tmp.c_str());
            detail::asignar_error(ec, detail::error_errno(saved));
            return false;
        }
        return detail::sync_parent_directory(destino, ec);
#endif
    }
    detail::asignar_error(ec, std::make_error_code(std::errc::file_exists));
    return false;
}

// ---------------------------------------------------------------------------
// Sockets, timeouts e identidad del peer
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
    const int necesario = ::WideCharToMultiByte(
        CP_UTF8, 0, data, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    if (necesario <= 0) return {};
    std::string out(static_cast<std::size_t>(necesario), '\0');
    (void)::WideCharToMultiByte(
        CP_UTF8, 0, data, static_cast<int>(len), out.data(), necesario, nullptr, nullptr);
    return out;
}

inline std::string socket_path_string(const std::filesystem::path& ruta) noexcept {
    const std::wstring& nativa = ruta.native();
    return utf16_to_utf8(nativa.c_str(), nativa.size());
}
#else
inline std::string socket_path_string(const std::filesystem::path& ruta) noexcept {
    return ruta.string();
}
#endif

inline bool fill_sockaddr_un(const std::filesystem::path& ruta, sockaddr_un& addr) noexcept {
    const std::string s = socket_path_string(ruta);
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

inline bool send_flags_soportados() noexcept { return true; }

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
    const SOCKET nativo = detail::to_native_socket(s);
    return ::setsockopt(nativo, SOL_SOCKET, SO_RCVTIMEO,
                        reinterpret_cast<const char*>(&r), sizeof(r)) == 0 &&
           ::setsockopt(nativo, SOL_SOCKET, SO_SNDTIMEO,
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

[[nodiscard]] inline bool set_tcp_nodelay(SocketHandle s, bool activar) noexcept {
    if (s == kInvalidSocket) return false;
#if defined(_WIN32)
    const BOOL v = activar ? TRUE : FALSE;
    return ::setsockopt(detail::to_native_socket(s), IPPROTO_TCP, TCP_NODELAY,
                        reinterpret_cast<const char*>(&v), sizeof(v)) == 0;
#else
    const int v = activar ? 1 : 0;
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
    const std::filesystem::path& ruta,
    std::error_code* ec = nullptr) noexcept {
    ensure_socket_runtime();
    sockaddr_un addr{};
    if (!detail::fill_sockaddr_un(ruta, addr)) {
        detail::asignar_error(ec, std::make_error_code(std::errc::invalid_argument));
        return std::nullopt;
    }
#if defined(_WIN32)
    const SOCKET fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
        detail::asignar_error(ec, detail::error_wsa());
        return std::nullopt;
    }
    if (!detail::configure_socket_common(static_cast<SocketHandle>(fd)) ||
        ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        const std::error_code err = detail::error_wsa();
        (void)::closesocket(fd);
        detail::asignar_error(ec, err);
        return std::nullopt;
    }
    return static_cast<SocketHandle>(fd);
#else
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        detail::asignar_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
    if (!detail::configure_socket_common(fd)) {
        const int saved = errno;
        ::close(fd);
        detail::asignar_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    int rc = -1;
    do {
        rc = ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    } while (rc < 0 && errno == EINTR);
    if (rc != 0) {
        const int saved = errno;
        ::close(fd);
        detail::asignar_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    return fd;
#endif
}

[[nodiscard]] inline std::optional<SocketHandle> listen_unix(
    const std::filesystem::path& ruta,
    unsigned posix_mode = 0660,
    int backlog = 64,
    std::error_code* ec = nullptr) noexcept {
    ensure_socket_runtime();
    sockaddr_un addr{};
    if (!detail::fill_sockaddr_un(ruta, addr)) {
        detail::asignar_error(ec, std::make_error_code(std::errc::invalid_argument));
        return std::nullopt;
    }
#if defined(_WIN32)
    (void)::DeleteFileW(ruta.c_str());
    const SOCKET fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
        detail::asignar_error(ec, detail::error_wsa());
        return std::nullopt;
    }
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, backlog) != 0) {
        const std::error_code err = detail::error_wsa();
        (void)::closesocket(fd);
        (void)::DeleteFileW(ruta.c_str());
        detail::asignar_error(ec, err);
        return std::nullopt;
    }
    (void)posix_mode;
    return static_cast<SocketHandle>(fd);
#else
    if (::unlink(ruta.c_str()) != 0 && errno != ENOENT) {
        detail::asignar_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        detail::asignar_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
    if (!detail::configure_socket_common(fd) || !detail::set_socket_nonblocking(fd) ||
        ::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::chmod(ruta.c_str(), static_cast<mode_t>(posix_mode & 0777u)) != 0 ||
        ::listen(fd, backlog) != 0) {
        const int saved = errno;
        ::close(fd);
        (void)::unlink(ruta.c_str());
        detail::asignar_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    return fd;
#endif
}

[[nodiscard]] inline std::optional<SocketHandle> accept_socket(
    SocketHandle servidor,
    std::error_code* ec = nullptr) noexcept {
    if (servidor == kInvalidSocket) {
        detail::asignar_error(ec, std::make_error_code(std::errc::invalid_argument));
        return std::nullopt;
    }
    ensure_socket_runtime();
#if defined(_WIN32)
    const SOCKET fd = ::accept(detail::to_native_socket(servidor), nullptr, nullptr);
    if (fd == INVALID_SOCKET) {
        detail::asignar_error(ec, detail::error_wsa());
        return std::nullopt;
    }
    return static_cast<SocketHandle>(fd);
#else
    int fd = -1;
    do {
        fd = ::accept(servidor, nullptr, nullptr);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        detail::asignar_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
    if (!detail::configure_socket_common(fd)) {
        const int saved = errno;
        ::close(fd);
        detail::asignar_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    return fd;
#endif
}

[[nodiscard]] inline std::optional<SocketHandle> listen_tcp(
    std::string_view host,
    std::uint16_t puerto,
    int backlog = 128,
    std::error_code* ec = nullptr) noexcept {
    ensure_socket_runtime();
    const std::string host_str(host);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(puerto);
    if (::inet_pton(AF_INET, host_str.c_str(), &addr.sin_addr) != 1) {
        detail::asignar_error(ec, std::make_error_code(std::errc::invalid_argument));
        return std::nullopt;
    }
#if defined(_WIN32)
    const SOCKET fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
        detail::asignar_error(ec, detail::error_wsa());
        return std::nullopt;
    }
    const BOOL opt = TRUE;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR,
                       reinterpret_cast<const char*>(&opt), sizeof(opt));
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, backlog) != 0) {
        const std::error_code err = detail::error_wsa();
        (void)::closesocket(fd);
        detail::asignar_error(ec, err);
        return std::nullopt;
    }
    return static_cast<SocketHandle>(fd);
#else
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        detail::asignar_error(ec, detail::error_errno(errno));
        return std::nullopt;
    }
    if (!detail::configure_socket_common(fd)) {
        const int saved = errno;
        ::close(fd);
        detail::asignar_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    const int opt = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, backlog) != 0) {
        const int saved = errno;
        ::close(fd);
        detail::asignar_error(ec, detail::error_errno(saved));
        return std::nullopt;
    }
    return fd;
#endif
}

[[nodiscard]] inline bool send_all(
    SocketHandle s,
    std::span<const std::uint8_t> datos) noexcept {
    if (s == kInvalidSocket) return false;
    std::size_t enviados = 0;
#if defined(_WIN32)
    const SOCKET fd = detail::to_native_socket(s);
    while (enviados < datos.size()) {
        const std::size_t restante = datos.size() - enviados;
        const int lote = static_cast<int>(
            std::min<std::size_t>(restante, 0x7FFFFFFFu));
        const int n = ::send(fd, reinterpret_cast<const char*>(datos.data() + enviados), lote, 0);
        if (n <= 0) return false;
        enviados += static_cast<std::size_t>(n);
    }
    return true;
#else
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    while (enviados < datos.size()) {
        ssize_t n = -1;
        n = ::send(s, datos.data() + enviados, datos.size() - enviados, flags);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        enviados += static_cast<std::size_t>(n);
    }
    return true;
#endif
}

[[nodiscard]] inline bool recv_all(
    SocketHandle s,
    std::span<std::uint8_t> destino) noexcept {
    if (s == kInvalidSocket) return false;
    std::size_t recibidos = 0;
#if defined(_WIN32)
    const SOCKET fd = detail::to_native_socket(s);
    while (recibidos < destino.size()) {
        const std::size_t restante = destino.size() - recibidos;
        const int lote = static_cast<int>(
            std::min<std::size_t>(restante, 0x7FFFFFFFu));
        const int n = ::recv(fd, reinterpret_cast<char*>(destino.data() + recibidos), lote, 0);
        if (n <= 0) return false;
        recibidos += static_cast<std::size_t>(n);
    }
    return true;
#else
    while (recibidos < destino.size()) {
        const ssize_t n = ::recv(s, destino.data() + recibidos, destino.size() - recibidos, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        recibidos += static_cast<std::size_t>(n);
    }
    return true;
#endif
}

// Lee al menos un byte disponible sin exigir completar el buffer (para tramas
// incrementales como HTTP o RESP). Devuelve std::nullopt en EOF, timeout o error.
[[nodiscard]] inline std::optional<std::size_t> recv_some(
    SocketHandle s,
    std::span<std::uint8_t> destino) noexcept {
    if (s == kInvalidSocket || destino.empty()) return std::nullopt;
#if defined(_WIN32)
    const int lote = static_cast<int>(
        std::min<std::size_t>(destino.size(), 0x7FFFFFFFu));
    const int n = ::recv(detail::to_native_socket(s),
                         reinterpret_cast<char*>(destino.data()), lote, 0);
#else
    ssize_t n = -1;
    do {
        n = ::recv(s, destino.data(), destino.size(), 0);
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
    DWORD devueltos = 0;
    if (::WSAIoctl(detail::to_native_socket(s), SIO_AF_UNIX_GETPEERPID,
                   nullptr, 0, &pid, sizeof(pid), &devueltos,
                   nullptr, nullptr) == SOCKET_ERROR) {
        return std::nullopt;
    }
    PeerIdentity id{};
    id.pid = static_cast<std::uint64_t>(pid);
    HANDLE proceso = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proceso) {
        HANDLE token = nullptr;
        if (::OpenProcessToken(proceso, TOKEN_QUERY, &token)) {
            DWORD tam = 0;
            (void)::GetTokenInformation(token, TokenUser, nullptr, 0, &tam);
            if (tam > 0) {
                std::vector<std::uint8_t> buf(tam);
                if (::GetTokenInformation(token, TokenUser, buf.data(), tam, &tam)) {
                    auto* usuario = reinterpret_cast<TOKEN_USER*>(buf.data());
                    LPWSTR sid_texto = nullptr;
                    if (::ConvertSidToStringSidW(usuario->User.Sid, &sid_texto)) {
                        const std::wstring ws(sid_texto);
                        id.subject = "sid:" + detail::utf16_to_utf8(ws.c_str(), ws.size());
                        ::LocalFree(sid_texto);
                    }
                }
            }
            ::CloseHandle(token);
        }
        ::CloseHandle(proceso);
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
// Rutas por defecto y utilidades de entorno
// ---------------------------------------------------------------------------

struct DefaultPaths {
    std::filesystem::path socket;
    std::filesystem::path data_dir;
    std::filesystem::path token_file;
};

namespace detail {
inline std::optional<std::filesystem::path> env_path(
    [[maybe_unused]] const char* nombre_posix,
    [[maybe_unused]] const wchar_t* nombre_win) noexcept {
#if defined(_WIN32)
    wchar_t buffer[32768];
    const DWORD n = ::GetEnvironmentVariableW(nombre_win, buffer, 32768);
    if (n > 0 && n < 32768) return std::filesystem::path(std::wstring(buffer, n));
    return std::nullopt;
#else
    const char* v = std::getenv(nombre_posix);
    if (v && *v) return std::filesystem::path(v);
    return std::nullopt;
#endif
}
} // namespace detail

[[nodiscard]] inline const DefaultPaths& default_paths() noexcept {
    static const DefaultPaths paths = []() noexcept {
        DefaultPaths p{};
#if defined(_WIN32)
        std::filesystem::path base = detail::env_path(nullptr, L"ProgramData").value_or(
            std::filesystem::path(L"C:\\ProgramData"));
        base /= L"klibd";
        p.socket = base / L"vortex.sock";
        p.data_dir = base / L"data";
        p.token_file = base / L"http.token";
#elif defined(__APPLE__)
        p.socket = "/var/run/klibd/vortex.sock";
        p.data_dir = "/usr/local/var/lib/klibd";
        p.token_file = "/usr/local/etc/klibd/http.token";
#else
        p.socket = "/run/klibd/vortex.sock";
        p.data_dir = "/var/lib/klibd";
        p.token_file = "/etc/klibd/http.token";
#endif
        if (auto v = detail::env_path("KLIB_SOCKET", L"KLIB_SOCKET")) p.socket = *v;
        if (auto v = detail::env_path("KLIB_DATA_DIR", L"KLIB_DATA_DIR")) p.data_dir = *v;
        if (auto v = detail::env_path("KLIB_TOKEN_FILE", L"KLIB_TOKEN_FILE")) p.token_file = *v;
        return p;
    }();
    return paths;
}

// ---------------------------------------------------------------------------
// Utilidades: hora local, aleatoriedad y senales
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
    std::size_t hecho = 0;
    while (hecho < out.size()) {
        const ULONG lote = static_cast<ULONG>(
            std::min<std::size_t>(out.size() - hecho, 0xFFFFFFFFu));
        if (::BCryptGenRandom(nullptr, out.data() + hecho, lote,
                              BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            return false;
        }
        hecho += static_cast<std::size_t>(lote);
    }
    return true;
#elif defined(__APPLE__)
    ::arc4random_buf(out.data(), out.size());
    return true;
#else
    std::size_t hecho = 0;
#if defined(__linux__)
    while (hecho < out.size()) {
        const ssize_t n = ::getrandom(out.data() + hecho, out.size() - hecho, 0);
        if (n > 0) {
            hecho += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    if (hecho == out.size()) return true;
#endif
    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open("/dev/urandom", flags);
    if (fd < 0) return false;
    while (hecho < out.size()) {
        const ssize_t n = ::read(fd, out.data() + hecho, out.size() - hecho);
        if (n > 0) {
            hecho += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    ::close(fd);
    return hecho == out.size();
#endif
}

namespace detail {
inline void (*g_shutdown_handler)() noexcept = nullptr;

inline void shutdown_signal_trampoline(int) noexcept {
    if (g_shutdown_handler) g_shutdown_handler();
}

#if defined(_WIN32)
inline BOOL WINAPI console_ctrl_handler(DWORD tipo) noexcept {
    if (tipo == CTRL_C_EVENT || tipo == CTRL_BREAK_EVENT || tipo == CTRL_CLOSE_EVENT) {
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
inline std::optional<double> read_first_double(const std::filesystem::path& ruta) noexcept {
    std::ifstream f(ruta);
    if (!f.is_open()) return std::nullopt;
    double v = 0.0;
    if (!(f >> v)) return std::nullopt;
    return v;
}

inline bool parse_kb_line(const std::string& line, std::uint64_t& kb) noexcept {
    std::istringstream ls(line);
    std::string key;
    std::uint64_t valor = 0;
    if (!(ls >> key >> valor)) return false;
    kb = valor;
    return true;
}
} // namespace detail

[[nodiscard]] inline std::optional<double> hardware_cpu_temperature_c() noexcept {
#if defined(__linux__)
    if (auto directo = detail::read_first_double("/sys/class/thermal/thermal_zone0/temp");
        directo && *directo != 0.0) {
        return *directo / 1000.0;
    }
    std::error_code ec;
    try {
        const std::filesystem::path dir("/sys/class/thermal");
        for (const auto& entrada : std::filesystem::directory_iterator(dir, ec)) {
            if (ec) break;
            const std::string nombre = entrada.path().filename().string();
            if (nombre.rfind("thermal_zone", 0) != 0) continue;
            if (auto valor = detail::read_first_double(entrada.path() / "temp");
                valor && *valor != 0.0) {
                return *valor / 1000.0;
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
    std::size_t tam = sizeof(hz);
    if (::sysctlbyname("hw.cpufrequency", &hz, &tam, nullptr, 0) != 0 || hz == 0) {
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
    std::uint64_t kb_disponible = 0;
    std::uint64_t kb_libre = 0;
    std::uint64_t kb_buffers = 0;
    std::uint64_t kb_cached = 0;
    std::string line;
    while (std::getline(f, line)) {
        std::uint64_t kb = 0;
        if (!detail::parse_kb_line(line, kb)) continue;
        if (line.rfind("MemTotal:", 0) == 0) kb_total = kb;
        else if (line.rfind("MemAvailable:", 0) == 0) kb_disponible = kb;
        else if (line.rfind("MemFree:", 0) == 0) kb_libre = kb;
        else if (line.rfind("Buffers:", 0) == 0) kb_buffers = kb;
        else if (line.rfind("Cached:", 0) == 0) kb_cached = kb;
    }
    if (kb_total == 0) return std::nullopt;
    if (kb_disponible == 0) kb_disponible = kb_libre + kb_buffers + kb_cached;
    out.total = kb_total * 1024ULL;
    out.available = kb_disponible * 1024ULL;
    if (out.available > out.total) out.available = out.total;
    return out;
#elif defined(__APPLE__)
    std::uint64_t total = 0;
    std::size_t tam = sizeof(total);
    if (::sysctlbyname("hw.memsize", &total, &tam, nullptr, 0) != 0 || total == 0) {
        return std::nullopt;
    }
    out.total = total;
    const mach_port_t host = ::mach_host_self();
    vm_size_t pagina = 0;
    if (::host_page_size(host, &pagina) == KERN_SUCCESS && pagina > 0) {
        vm_statistics64_data_t vm{};
        mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
        if (::host_statistics64(host, HOST_VM_INFO64,
                                reinterpret_cast<host_info64_t>(&vm), &count) == KERN_SUCCESS) {
            const std::uint64_t paginas =
                static_cast<std::uint64_t>(vm.free_count) +
                static_cast<std::uint64_t>(vm.inactive_count) +
                static_cast<std::uint64_t>(vm.speculative_count);
            out.available = paginas * static_cast<std::uint64_t>(pagina);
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
    if (auto valor = detail::read_first_double("/proc/loadavg"); valor && *valor >= 0.0) {
        return valor;
    }
    return std::nullopt;
#elif defined(__APPLE__)
    double carga = 0.0;
    if (::getloadavg(&carga, 1) == 1) return carga;
    return std::nullopt;
#else
    return std::nullopt;
#endif
}

[[nodiscard]] inline std::optional<double> hardware_uptime_seconds() noexcept {
#if defined(__linux__)
    if (auto valor = detail::read_first_double("/proc/uptime"); valor && *valor >= 0.0) {
        return valor;
    }
    return std::nullopt;
#elif defined(__APPLE__)
    int mib[2] = {CTL_KERN, KERN_BOOTTIME};
    timeval arranque{};
    std::size_t tam = sizeof(arranque);
    if (::sysctl(mib, 2, &arranque, &tam, nullptr, 0) == 0) {
        const std::time_t ahora = ::time(nullptr);
        if (ahora >= arranque.tv_sec) {
            return static_cast<double>(ahora - arranque.tv_sec);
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
        std::wstring raiz(buffer, n);
        if (raiz.back() != L'\\') raiz.push_back(L'\\');
        return std::filesystem::path(raiz);
    }
    return std::filesystem::path(L"C:\\");
#else
    return std::filesystem::path("/");
#endif
}

} // namespace klib::platform
