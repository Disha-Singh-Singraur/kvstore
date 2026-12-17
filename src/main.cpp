#include "kvstore/config.hpp"
#include "kvstore/logger.hpp"
#include "kvstore/server.hpp"
#include "kvstore/store.hpp"

#include <atomic>
#include <csignal>
#include <iostream>
#include <thread>

namespace {
std::atomic<bool> g_shutdown{false};
kvstore::TcpServer* g_server = nullptr;

void handle_signal(int /*sig*/) {
    g_shutdown.store(true);
    if (g_server != nullptr) {
        // stop() is called from main after run() exits; setting g_shutdown wakes up via watcher.
    }
}
}  // namespace

int main(int argc, char* argv[]) {
    kvstore::Config cfg;
    std::string err;
    bool show_help = false;

    if (!kvstore::parse_cli_args(argc, argv, cfg, err, show_help)) {
        std::cerr << "Error: " << err << "\n";
        std::cerr << kvstore::format_usage(argv[0]);
        return 1;
    }
    if (show_help) {
        std::cout << kvstore::format_usage(argv[0]);
        return 0;
    }

    kvstore::Logger::instance().set_level(cfg.log_level);

    kvstore::KVStore store(cfg);
    if (!store.init(err)) {
        kvstore::Logger::instance().error("store init failed: " + err);
        return 1;
    }
    kvstore::TcpServer server(store, cfg);
    g_server = &server;

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    if (!server.start()) {
        return 1;
    }
    store.start_background();

    std::thread sig_watcher([&]() {
        while (!g_shutdown.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        kvstore::Logger::instance().info("shutdown signal received, stopping server");
        server.stop();
    });

    server.run();
    g_shutdown.store(true);
    if (sig_watcher.joinable()) {
        sig_watcher.join();
    }

    server.stop();
    store.stop_background();
    kvstore::Logger::instance().info("kvstore exited cleanly");
    return 0;
}
