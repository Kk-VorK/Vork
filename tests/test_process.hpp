#pragma once

#ifndef _WIN32

// Utilidades POSIX para lanzar y limpiar procesos hijos en pruebas de integración:
// SIGTERM + waitpid con escalado a SIGKILL, espera de sockets/puertos y captura de salida.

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

namespace klib::tests {

struct SalidaComando {
    int codigo{-1};
    std::string texto;
};

struct Proceso {
    pid_t pid{-1};
    bool terminado{true};

    Proceso() = default;
    ~Proceso() { detener(); }

    Proceso(const Proceso&) = delete;
    Proceso& operator=(const Proceso&) = delete;

    Proceso(Proceso&& otra) noexcept : pid(otra.pid), terminado(otra.terminado) {
        otra.pid = -1;
        otra.terminado = true;
    }

    Proceso& operator=(Proceso&& otra) noexcept {
        if (this != &otra) {
            detener();
            pid = otra.pid;
            terminado = otra.terminado;
            otra.pid = -1;
            otra.terminado = true;
        }
        return *this;
    }

    static void aplicarEntorno(const std::vector<std::string>& entorno) {
        for (const auto& entrada : entorno) {
            const auto eq = entrada.find('=');
            if (eq != std::string::npos) {
                ::setenv(entrada.substr(0, eq).c_str(), entrada.substr(eq + 1).c_str(), 1);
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

    [[nodiscard]] static Proceso lanzar(const std::vector<std::string>& args,
                                        const std::vector<std::string>& entorno = {},
                                        const std::string& log_ruta = {}) {
        Proceso p;
        if (args.empty()) return p;

        pid_t pid = ::fork();
        if (pid < 0) return p;
        if (pid == 0) {
            int fd = ::open(log_ruta.empty() ? "/dev/null" : log_ruta.c_str(),
                            O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
            if (fd >= 0) {
                ::dup2(fd, STDOUT_FILENO);
                ::dup2(fd, STDERR_FILENO);
                if (fd > STDERR_FILENO) ::close(fd);
            }
            aplicarEntorno(entorno);
            auto cargv = argvC(args);
            ::execv(cargv[0], cargv.data());
            ::_exit(127);
        }

        p.pid = pid;
        p.terminado = false;
        return p;
    }

    // Ejecuta un comando hasta su finalización, capturando stdout+stderr combinados.
    [[nodiscard]] static SalidaComando ejecutar(const std::vector<std::string>& args,
                                                const std::vector<std::string>& entorno = {}) {
        SalidaComando salida;
        if (args.empty()) return salida;

        int pipefd[2];
        if (::pipe2(pipefd, O_CLOEXEC) != 0) return salida;

        pid_t pid = ::fork();
        if (pid < 0) {
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            return salida;
        }
        if (pid == 0) {
            ::close(pipefd[0]);
            ::dup2(pipefd[1], STDOUT_FILENO);
            ::dup2(pipefd[1], STDERR_FILENO);
            if (pipefd[1] > STDERR_FILENO) ::close(pipefd[1]);
            aplicarEntorno(entorno);
            auto cargv = argvC(args);
            ::execv(cargv[0], cargv.data());
            ::_exit(127);
        }

        ::close(pipefd[1]);
        char buf[4096];
        for (;;) {
            ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n > 0) {
                salida.texto.append(buf, static_cast<std::size_t>(n));
            } else if (n == 0 || errno != EINTR) {
                break;
            }
        }
        ::close(pipefd[0]);

        int estado = 0;
        while (::waitpid(pid, &estado, 0) < 0 && errno == EINTR) {}
        salida.codigo = WIFEXITED(estado) ? WEXITSTATUS(estado) : -1;
        return salida;
    }

    bool detener(int espera_ms = 3000) {
        if (pid <= 0) {
            terminado = true;
            return true;
        }
        if (!terminado) {
            ::kill(pid, SIGTERM);
            const auto limite = std::chrono::steady_clock::now() +
                                std::chrono::milliseconds(espera_ms);
            while (std::chrono::steady_clock::now() < limite) {
                int estado = 0;
                pid_t r = ::waitpid(pid, &estado, WNOHANG);
                if (r == pid) {
                    terminado = true;
                    break;
                }
                if (r < 0) {
                    if (errno == EINTR) continue;
                    terminado = true; // ECHILD: ya recogido
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (!terminado) {
                ::kill(pid, SIGKILL);
                int estado = 0;
                while (::waitpid(pid, &estado, 0) < 0 && errno == EINTR) {}
                terminado = true;
            }
        }
        pid = -1;
        return true;
    }
};

inline bool esperarSocket(const std::filesystem::path& ruta, int timeout_ms = 4000) {
    const std::string s = ruta.string();
    if (s.size() >= sizeof(sockaddr_un::sun_path)) return false;

    const auto limite = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < limite) {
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

inline uint16_t puertoLibre() {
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
    uint16_t puerto = 0;
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
        puerto = ntohs(addr.sin_port);
    }
    ::close(fd);
    return puerto;
}

inline bool esperarPuerto(uint16_t puerto, int timeout_ms = 4000) {
    if (puerto == 0) return false;
    const auto limite = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < limite) {
        int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd >= 0) {
            timeval tv{3, 0};
            ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(puerto);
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

} // namespace klib::tests

#endif // !_WIN32
