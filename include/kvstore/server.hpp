#pragma once

#include "kvstore/config.hpp"
#include "kvstore/store.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace kvstore {

class TcpServer {
public:
    TcpServer(KVStore& store, const Config& cfg);
    ~TcpServer();

    TcpServer(const TcpServer&) = delete;
    TcpServer& operator=(const TcpServer&) = delete;

    bool start();
    void run();
    void request_stop();
    void stop();

    uint16_t bound_port() const { return bound_port_; }

private:
    void handle_client(intptr_t client_fd);
    void reap_finished();

    struct ClientWorker {
        std::thread thread;
        std::atomic<bool> done{false};
    };

    KVStore& store_;
    Config cfg_;
    intptr_t listen_fd_ = -1;
    uint16_t bound_port_ = 0;
    std::atomic<bool> running_{false};

    std::mutex workers_mu_;
    std::vector<ClientWorker*> workers_;
};

}  // namespace kvstore
