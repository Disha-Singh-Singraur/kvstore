#include "kvstore/config.hpp"
#include "kvstore/logger.hpp"

#include <iostream>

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
    kvstore::Logger::instance().info("kvstore skeleton initialized on port " + std::to_string(cfg.port));
    return 0;
}
