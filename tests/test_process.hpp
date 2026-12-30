#pragma once

// Cross-platform utilities to launch and clean up child processes in
// integration tests: process launch/output capture, port/socket waits and
// best-effort graceful termination.

#include "test_temp.hpp"
#include "vork/core/platform.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)

#include <cwchar>
#include <cwctype>

namespace vork::tests {

struct CommandOutput {
    int code{-1};
    std::string text;
};

namespace detail {

inline std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int needed = ::MultiByteToWideChar(
        CP_ACP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

inline void appendQuotedArgument(std::wstring& command_line, const std::wstring& arg) {
    if (arg.empty()) {
        command_line += L"\"\"";
        return;
    }
    const bool needs_quotes = arg.find_first_of(L" \t\n\v\"") != std::wstring::npos;
    if (!needs_quotes) {
        command_line += arg;
        return;
    }
    command_line.push_back(L'"');
    for (std::size_t i = 0; i < arg.size(); ++i) {
        std::size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            ++backslashes;
            ++i;
        }
        if (i == arg.size()) {
            command_line.append(backslashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            command_line.append(backslashes * 2 + 1, L'\\');
            command_line.push_back(L'"');
        } else {
            command_line.append(backslashes, L'\\');
            command_line.push_back(arg[i]);
        }
    }
    command_line.push_back(L'"');
}

inline std::wstring buildCommandLine(const std::vector<std::string>& args) {
    std::wstring command_line;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (i > 0) command_line.push_back(L' ');
        appendQuotedArgument(command_line, widen(args[i]));
    }
    return command_line;
}

inline std::wstring lowerWide(std::wstring value) {
    for (auto& c : value) c = static_cast<wchar_t>(std::towlower(c));
    return value;
}

inline std::wstring environmentName(const std::wstring& entry) {
    if (entry.empty() || entry.front() == L'=') return {};
    const auto pos = entry.find(L'=');
    if (pos == std::wstring::npos) return {};
    return entry.substr(0, pos);
}

inline std::wstring buildEnvironmentBlock(const std::vector<std::string>& environment,
                                          bool& has_overrides) {
    has_overrides = !environment.empty();
    if (environment.empty()) return {};

    std::vector<std::wstring> entries;
    if (LPWCH block = ::GetEnvironmentStringsW()) {
        for (LPWCH p = block; *p; p += std::wcslen(p) + 1) {
            entries.emplace_back(p);
        }
        ::FreeEnvironmentStringsW(block);
    }

    for (const auto& item : environment) {
        const auto eq = item.find('=');
        if (eq == std::string::npos) continue;
        const std::wstring name = widen(item.substr(0, eq));
        const std::wstring value = widen(item.substr(eq + 1));
        const std::wstring lowered = lowerWide(name);
        entries.erase(
            std::remove_if(entries.begin(), entries.end(), [&](const std::wstring& entry) {
                const std::wstring entry_name = environmentName(entry);
                return !entry_name.empty() && lowerWide(entry_name) == lowered;
            }),
            entries.end());
        if (!value.empty()) entries.push_back(name + L"=" + value);
    }

    std::sort(entries.begin(), entries.end(), [](const std::wstring& a, const std::wstring& b) {
        return lowerWide(a) < lowerWide(b);
    });

    std::wstring block;
    for (const auto& entry : entries) {
        block += entry;
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

inline HANDLE openNullDevice(DWORD access) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    return ::CreateFileW(L"NUL", access,
                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                         &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

inline std::string readPipeAll(HANDLE pipe) {
    std::string out;
    char buffer[4096];
    for (;;) {
        DWORD bytes = 0;
        if (!::ReadFile(pipe, buffer, sizeof(buffer), &bytes, nullptr) || bytes == 0) break;
        out.append(buffer, bytes);
    }
    return out;
}

inline std::string normalizeNewlines(std::string text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') continue;
        out.push_back(text[i]);
    }
    return out;
}

} // namespace detail

struct Process {
    using ProcessId = std::int64_t;
    ProcessId pid{-1};
    bool terminated{true};
    HANDLE process_handle{nullptr};

    Process() = default;
    ~Process() { stop(); }

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    Process(Process&& other) noexcept
        : pid(other.pid),
          terminated(other.terminated),
          process_handle(other.process_handle) {
        other.pid = -1;
        other.terminated = true;
        other.process_handle = nullptr;
    }

    Process& operator=(Process&& other) noexcept {
        if (this != &other) {
            stop();
            pid = other.pid;
            terminated = other.terminated;
            process_handle = other.process_handle;
            other.pid = -1;
            other.terminated = true;
            other.process_handle = nullptr;
        }
        return *this;
    }

    static void applyEnvironment(const std::vector<std::string>& environment) {
        for (const auto& entry : environment) {
            const auto eq = entry.find('=');
            if (eq == std::string::npos) continue;
            const std::wstring name = detail::widen(entry.substr(0, eq));
            const std::wstring value = detail::widen(entry.substr(eq + 1));
            ::SetEnvironmentVariableW(name.c_str(), value.empty() ? nullptr : value.c_str());
        }
    }

    [[nodiscard]] static Process launch(const std::vector<std::string>& args,
                                        const std::vector<std::string>& environment = {},
                                        const std::string& log_path = {}) {
        Process p;
        if (args.empty()) return p;

        HANDLE output = nullptr;
        if (!log_path.empty()) {
            SECURITY_ATTRIBUTES sa{};
            sa.nLength = sizeof(sa);
            sa.bInheritHandle = TRUE;
            const std::wstring log_wide = detail::widen(log_path);
            output = ::CreateFileW(log_wide.c_str(), FILE_APPEND_DATA | SYNCHRONIZE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   &sa, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (output != INVALID_HANDLE_VALUE && output != nullptr) {
                LARGE_INTEGER zero{};
                (void)::SetFilePointerEx(output, zero, nullptr, FILE_END);
            } else {
                output = nullptr;
            }
        }
        if (!output) output = detail::openNullDevice(GENERIC_WRITE);
        HANDLE input = detail::openNullDevice(GENERIC_READ);

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdInput = input;
        si.hStdOutput = output;
        si.hStdError = output;

        std::wstring command_line = detail::buildCommandLine(args);
        std::vector<wchar_t> command_buffer(command_line.begin(), command_line.end());
        command_buffer.push_back(L'\0');
        bool use_environment = false;
        std::wstring environment_block =
            detail::buildEnvironmentBlock(environment, use_environment);
        std::vector<wchar_t> environment_buffer(
            environment_block.begin(), environment_block.end());
        if (!environment_buffer.empty()) environment_buffer.push_back(L'\0');

        PROCESS_INFORMATION pi{};
        const DWORD flags = CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW;
        const BOOL ok = ::CreateProcessW(
            nullptr, command_buffer.data(), nullptr, nullptr, TRUE, flags,
            use_environment ? environment_buffer.data() : nullptr, nullptr, &si, &pi);
        if (input && input != INVALID_HANDLE_VALUE) ::CloseHandle(input);
        if (output && output != INVALID_HANDLE_VALUE) ::CloseHandle(output);
        if (!ok) return p;

        ::CloseHandle(pi.hThread);
        p.pid = static_cast<ProcessId>(pi.dwProcessId);
        p.process_handle = pi.hProcess;
        p.terminated = false;
        return p;
    }

    // Runs a command until completion, capturing combined stdout+stderr.
    [[nodiscard]] static CommandOutput run(const std::vector<std::string>& args,
                                           const std::vector<std::string>& environment = {}) {
        CommandOutput output;
        if (args.empty()) return output;

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE read_pipe = nullptr;
        HANDLE write_pipe = nullptr;
        if (!::CreatePipe(&read_pipe, &write_pipe, &sa, 0)) return output;
        (void)::SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

        HANDLE null_input = detail::openNullDevice(GENERIC_READ);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdInput = null_input;
        si.hStdOutput = write_pipe;
        si.hStdError = write_pipe;

        std::wstring command_line = detail::buildCommandLine(args);
        std::vector<wchar_t> command_buffer(command_line.begin(), command_line.end());
        command_buffer.push_back(L'\0');
        bool use_environment = false;
        std::wstring environment_block =
            detail::buildEnvironmentBlock(environment, use_environment);
        std::vector<wchar_t> environment_buffer(
            environment_block.begin(), environment_block.end());
        if (!environment_buffer.empty()) environment_buffer.push_back(L'\0');

        PROCESS_INFORMATION pi{};
        const DWORD flags = CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW;
        const BOOL ok = ::CreateProcessW(
            nullptr, command_buffer.data(), nullptr, nullptr, TRUE, flags,
            use_environment ? environment_buffer.data() : nullptr, nullptr, &si, &pi);
        if (null_input && null_input != INVALID_HANDLE_VALUE) ::CloseHandle(null_input);
        ::CloseHandle(write_pipe);
        if (!ok) {
            ::CloseHandle(read_pipe);
            return output;
        }
        ::CloseHandle(pi.hThread);

        output.text = detail::normalizeNewlines(detail::readPipeAll(read_pipe));
        ::CloseHandle(read_pipe);
        ::WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD exit_code = static_cast<DWORD>(-1);
        (void)::GetExitCodeProcess(pi.hProcess, &exit_code);
        ::CloseHandle(pi.hProcess);
        output.code = static_cast<int>(exit_code);
        return output;
    }

    // Waits for natural process exit and returns its exit code, or -1 on
    // timeout/signal. Does not terminate the process; the destructor still
    // cleans up.
    int wait(int timeout_ms = 3000) {
        if (pid <= 0 || !process_handle) {
            terminated = true;
            return -1;
        }
        const DWORD timeout = timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms);
        const DWORD wait_result = ::WaitForSingleObject(process_handle, timeout);
        if (wait_result != WAIT_OBJECT_0) return -1;
        DWORD exit_code = static_cast<DWORD>(-1);
        (void)::GetExitCodeProcess(process_handle, &exit_code);
        ::CloseHandle(process_handle);
        process_handle = nullptr;
        pid = -1;
        terminated = true;
        return static_cast<int>(exit_code);
    }

    bool stop(int wait_ms = 3000) {
        if (pid <= 0) {
            if (process_handle) {
                ::CloseHandle(process_handle);
                process_handle = nullptr;
            }
            terminated = true;
            return true;
        }
        if (!terminated && process_handle) {
            (void)::TerminateProcess(process_handle, 1);
            const DWORD timeout = wait_ms < 0 ? INFINITE : static_cast<DWORD>(wait_ms);
            (void)::WaitForSingleObject(process_handle, timeout);
        }
        if (process_handle) {
            ::CloseHandle(process_handle);
            process_handle = nullptr;
        }
        pid = -1;
        terminated = true;
        return true;
    }
};

} // namespace vork::tests

#else // POSIX

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

#include <cerrno>

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

namespace vork::tests {

struct CommandOutput {
    int code{-1};
    std::string text;
};

struct Process {
    pid_t pid{-1};
    bool terminated{true};

    Process() = default;
    ~Process() { stop(); }

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    Process(Process&& other) noexcept : pid(other.pid), terminated(other.terminated) {
        other.pid = -1;
        other.terminated = true;
    }

    Process& operator=(Process&& other) noexcept {
        if (this != &other) {
            stop();
            pid = other.pid;
            terminated = other.terminated;
            other.pid = -1;
            other.terminated = true;
        }
        return *this;
    }

    static void applyEnvironment(const std::vector<std::string>& environment) {
        for (const auto& entry : environment) {
            const auto eq = entry.find('=');
            if (eq != std::string::npos) {
                ::setenv(entry.substr(0, eq).c_str(), entry.substr(eq + 1).c_str(), 1);
            }
        }
    }

    static std::vector<char*> argvC(const std::vector<std::string>& args) {
        std::vector<char*> out;
        out.reserve(args.size() + 1);
        for (const auto& a : args) {
            out.push_back(const_cast<char*>(a.c_str()));
        }
        out.push_back(nullptr);
        return out;
    }

    [[nodiscard]] static Process launch(const std::vector<std::string>& args,
                                        const std::vector<std::string>& environment = {},
                                        const std::string& log_path = {}) {
        Process p;
        if (args.empty()) return p;

        pid_t pid = ::fork();
        if (pid < 0) return p;
        if (pid == 0) {
            int fd = ::open(log_path.empty() ? "/dev/null" : log_path.c_str(),
                            O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
            if (fd >= 0) {
                ::dup2(fd, STDOUT_FILENO);
                ::dup2(fd, STDERR_FILENO);
                if (fd > STDERR_FILENO) ::close(fd);
            }
            applyEnvironment(environment);
            auto cargv = argvC(args);
            ::execv(cargv[0], cargv.data());
            ::_exit(127);
        }

        p.pid = pid;
        p.terminated = false;
        return p;
    }

    // Runs a command until completion, capturing combined stdout+stderr.
    [[nodiscard]] static CommandOutput run(const std::vector<std::string>& args,
                                           const std::vector<std::string>& environment = {}) {
        CommandOutput output;
        if (args.empty()) return output;

        int pipefd[2];
        if (::pipe2(pipefd, O_CLOEXEC) != 0) return output;

        pid_t pid = ::fork();
        if (pid < 0) {
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            return output;
        }
        if (pid == 0) {
            ::close(pipefd[0]);
            ::dup2(pipefd[1], STDOUT_FILENO);
            ::dup2(pipefd[1], STDERR_FILENO);
            if (pipefd[1] > STDERR_FILENO) ::close(pipefd[1]);
            applyEnvironment(environment);
            auto cargv = argvC(args);
            ::execv(cargv[0], cargv.data());
            ::_exit(127);
        }

        ::close(pipefd[1]);
        char buf[4096];
        for (;;) {
            ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n > 0) {
                output.text.append(buf, static_cast<std::size_t>(n));
            } else if (n == 0 || errno != EINTR) {
                break;
            }
        }
        ::close(pipefd[0]);

        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        output.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        return output;
    }

    // Waits for natural process exit and returns its exit code, or -1 on
    // timeout/signal. Does not send any signal; the destructor still cleans up.
    int wait(int timeout_ms = 3000) {
        if (pid <= 0) {
            terminated = true;
            return -1;
        }
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        for (;;) {
            int status = 0;
            pid_t r = ::waitpid(pid, &status, WNOHANG);
            if (r == pid) {
                terminated = true;
                pid = -1;
                return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            }
            if (r < 0) {
                if (errno == EINTR) continue;
                terminated = true;
                pid = -1;
                return -1;
            }
            if (std::chrono::steady_clock::now() >= deadline) return -1;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    bool stop(int wait_ms = 3000) {
        if (pid <= 0) {
            terminated = true;
            return true;
        }
        if (!terminated) {
            ::kill(pid, SIGTERM);
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(wait_ms);
            while (std::chrono::steady_clock::now() < deadline) {
                int status = 0;
                pid_t r = ::waitpid(pid, &status, WNOHANG);
                if (r == pid) {
                    terminated = true;
                    break;
                }
                if (r < 0) {
                    if (errno == EINTR) continue;
                    terminated = true; // ECHILD: already reaped
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (!terminated) {
                ::kill(pid, SIGKILL);
                int status = 0;
                while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
                terminated = true;
            }
        }
        pid = -1;
        return true;
    }
};

} // namespace vork::tests

#endif // _WIN32

namespace vork::tests {

inline std::filesystem::path ipcEndpoint(const TempDir& tmp, const char* unix_name = "vortex.sock") {
#if defined(_WIN32)
    (void)tmp;
    (void)unix_name;
    static std::atomic<std::uint64_t> counter{0};
    const std::uint64_t id = counter.fetch_add(1, std::memory_order_relaxed);
    const auto pid = vork::platform::current_process_identity().pid.value_or(0);
    std::wstring name = L"\\\\.\\pipe\\vork-";
    name += std::to_wstring(pid);
    name += L"-";
    name += std::to_wstring(id);
    return std::filesystem::path(name);
#else
    return tmp(unix_name);
#endif
}

// Creates a symlink (falling back to a copy when symlink creation is not
// permitted, e.g. on unprivileged Windows). On Windows adds .exe so the alias
// can be launched directly by CreateProcessW.
inline std::filesystem::path makeCommandAlias(const std::filesystem::path& target,
                                              const std::filesystem::path& destination) {
    std::filesystem::path alias = destination;
#if defined(_WIN32)
    if (alias.extension().empty()) alias += L".exe";
#endif
    std::error_code ec;
    std::filesystem::remove(alias, ec);
    ec.clear();
    std::filesystem::create_symlink(target, alias, ec);
    if (ec) {
        ec.clear();
        std::filesystem::copy_file(target, alias,
                                   std::filesystem::copy_options::overwrite_existing, ec);
    }
    return alias;
}

inline bool waitForSocket(const std::filesystem::path& path, int timeout_ms = 4000) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        std::error_code ec;
        auto handle = vork::platform::connect_unix(path, &ec);
        if (handle) {
            vork::platform::close_socket(*handle);
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

inline uint16_t freePort() {
    vork::platform::ensure_socket_runtime();
#if defined(_WIN32)
    SOCKET fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET) return 0;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::closesocket(fd);
        return 0;
    }
    int len = sizeof(addr);
    uint16_t port = 0;
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
        port = ntohs(addr.sin_port);
    }
    ::closesocket(fd);
    return port;
#else
    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return 0;
    }
    socklen_t len = sizeof(addr);
    uint16_t port = 0;
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
        port = ntohs(addr.sin_port);
    }
    ::close(fd);
    return port;
#endif
}

inline bool waitForPort(uint16_t port, int timeout_ms = 4000) {
    if (port == 0) return false;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        std::error_code ec;
        auto handle = vork::platform::connect_tcp("127.0.0.1", port, &ec);
        if (handle) {
            vork::platform::close_socket(*handle);
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

} // namespace vork::tests
