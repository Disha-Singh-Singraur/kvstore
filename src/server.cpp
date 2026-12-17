#include "kvstore/server.hpp"
#include "kvstore/logger.hpp"
#include "kvstore/protocol.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using socklen_t = int;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace kvstore {
namespace {

#ifdef _WIN32
struct WinsockInit {
    WinsockInit() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WinsockInit() { WSACleanup(); }
};

void ensure_winsock() {
    static WinsockInit init;
}

void close_socket_fd(intptr_t fd) {
    if (fd >= 0) {
        closesocket(static_cast<SOCKET>(fd));
    }
}

int poll_fd(intptr_t fd, short events, int timeout_ms) {
    WSAPOLLFD pfd{};
    pfd.fd = static_cast<SOCKET>(fd);
    pfd.events = events;
    return WSAPoll(&pfd, 1, timeout_ms);
}
#else
void ensure_winsock() {
    signal(SIGPIPE, SIG_IGN);
}

void close_socket_fd(intptr_t fd) {
    if (fd >= 0) {
        close(static_cast<int>(fd));
    }
}

int poll_fd(intptr_t fd, short events, int timeout_ms) {
    struct pollfd pfd{};
    pfd.fd = static_cast<int>(fd);
    pfd.events = events;
    return poll(&pfd, 1, timeout_ms);
}
#endif

bool send_all(intptr_t fd, const char* data, std::size_t len) {
    std::size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        int n = send(static_cast<SOCKET>(fd), data + sent, static_cast<int>(len - sent), 0);
        if (n <= 0) {
            return false;
        }
#else
        ssize_t n = send(static_cast<int>(fd), data + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
#endif
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

}  // namespace

TcpServer::TcpServer(KVStore& store, const Config& cfg) : store_(store), cfg_(cfg) {}

TcpServer::~TcpServer() {
    stop();
}

bool TcpServer::start() {
    ensure_winsock();

#ifdef _WIN32
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        Logger::instance().error("socket() failed");
        return false;
    }
    listen_fd_ = static_cast<intptr_t>(s);
#else
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        Logger::instance().error(std::string("socket() failed: ") + std::strerror(errno));
        return false;
    }
    listen_fd_ = static_cast<intptr_t>(s);
#endif

    int opt = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(cfg_.port);
    if (inet_pton(AF_INET, cfg_.host.c_str(), &addr.sin_addr) != 1) {
        Logger::instance().error("invalid bind host: " + cfg_.host);
        close_socket_fd(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        Logger::instance().error("bind() failed on port " + std::to_string(cfg_.port));
        close_socket_fd(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (listen(listen_fd_, 128) != 0) {
        Logger::instance().error("listen() failed");
        close_socket_fd(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    sockaddr_in actual{};
    socklen_t actual_len = sizeof(actual);
    if (getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&actual), &actual_len) == 0) {
        bound_port_ = ntohs(actual.sin_port);
    } else {
        bound_port_ = cfg_.port;
    }

    running_.store(true);
    Logger::instance().info("listening on " + cfg_.host + ":" + std::to_string(bound_port_));
    return true;
}

void TcpServer::run() {
    while (running_.load()) {
        int pr = poll_fd(listen_fd_, POLLIN, 200);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (pr == 0) {
            reap_finished();
            continue;
        }

        sockaddr_in client_addr{};
        socklen_t client_len = sizeof(client_addr);
#ifdef _WIN32
        SOCKET c = accept(static_cast<SOCKET>(listen_fd_), reinterpret_cast<sockaddr*>(&client_addr), &client_len);
        if (c == INVALID_SOCKET) {
            continue;
        }
        intptr_t client_fd = static_cast<intptr_t>(c);
#else
        int c = accept(static_cast<int>(listen_fd_), reinterpret_cast<sockaddr*>(&client_addr), &client_len);
        if (c < 0) {
            if (errno == EINTR) {
                continue;
            }
            continue;
        }
        intptr_t client_fd = static_cast<intptr_t>(c);
#endif

        reap_finished();
        std::lock_guard<std::mutex> lock(workers_mu_);
        if (workers_.size() >= cfg_.max_clients) {
            const char* busy = "-ERR server busy\n";
            send_all(client_fd, busy, std::strlen(busy));
            close_socket_fd(client_fd);
            continue;
        }

        auto* worker = new ClientWorker();
        worker->thread = std::thread([this, client_fd, worker]() {
            handle_client(client_fd);
            worker->done.store(true);
        });
        workers_.push_back(worker);
    }
}

void TcpServer::stop() {
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false)) {
        if (listen_fd_ >= 0) {
            close_socket_fd(listen_fd_);
            listen_fd_ = -1;
        }
        return;
    }

    if (listen_fd_ >= 0) {
        close_socket_fd(listen_fd_);
        listen_fd_ = -1;
    }

    std::vector<ClientWorker*> to_join;
    {
        std::lock_guard<std::mutex> lock(workers_mu_);
        to_join.swap(workers_);
    }
    for (auto* w : to_join) {
        if (w->thread.joinable()) {
            w->thread.join();
        }
        delete w;
    }
}

void TcpServer::reap_finished() {
    std::lock_guard<std::mutex> lock(workers_mu_);
    auto it = workers_.begin();
    while (it != workers_.end()) {
        if ((*it)->done.load()) {
            if ((*it)->thread.joinable()) {
                (*it)->thread.join();
            }
            delete *it;
            it = workers_.erase(it);
        } else {
            ++it;
        }
    }
}

void TcpServer::handle_client(intptr_t client_fd) {
    const std::size_t max_line_bytes = cfg_.max_key_bytes + cfg_.max_value_bytes + 128;
    std::string buffer;
    bool discarding_long_line = false;
    char chunk[4096];

    while (running_.load()) {
        int pr = poll_fd(client_fd, POLLIN, 200);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (pr == 0) {
            continue;
        }

#ifdef _WIN32
        int n = recv(static_cast<SOCKET>(client_fd), chunk, sizeof(chunk), 0);
        if (n <= 0) {
            break;
        }
#else
        ssize_t n = recv(static_cast<int>(client_fd), chunk, sizeof(chunk), 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
#endif

        buffer.append(chunk, static_cast<std::size_t>(n));

        std::string line;
        bool too_long = false;
        while (extract_line(buffer, max_line_bytes, discarding_long_line, line, too_long)) {
            if (too_long) {
                const char* err = "-ERR line too long\n";
                if (!send_all(client_fd, err, std::strlen(err))) {
                    close_socket_fd(client_fd);
                    return;
                }
                continue;
            }
            std::string resp = process_command(line, store_, cfg_);
            if (!resp.empty() && !send_all(client_fd, resp.data(), resp.size())) {
                close_socket_fd(client_fd);
                return;
            }
        }
    }

    close_socket_fd(client_fd);
}

}  // namespace kvstore
