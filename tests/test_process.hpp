#pragma once

#ifndef _WIN32

// POSIX utilities to launch and clean up child processes in integration tests:
// SIGTERM + waitpid escalating to SIGKILL, socket/port waits and output capture.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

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

inline bool waitForSocket(const std::filesystem::path& path, int timeout_ms = 4000) {
    const std::string s = path.string();
    if (s.size() >= sizeof(sockaddr_un::sun_path)) return false;

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd >= 0) {
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            std::strncpy(addr.sun_path, s.c_str(), sizeof(addr.sun_path) - 1);
            if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
                ::close(fd);
                return true;
            }
            ::close(fd);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

inline uint16_t freePort() {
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
}

inline bool waitForPort(uint16_t port, int timeout_ms = 4000) {
    if (port == 0) return false;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd >= 0) {
            timeval tv{3, 0};
            ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(port);
            if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
                ::close(fd);
                return true;
            }
            ::close(fd);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

} // namespace vork::tests

#endif // !_WIN32
