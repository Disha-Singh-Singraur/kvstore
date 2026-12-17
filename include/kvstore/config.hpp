#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace kvstore {

enum class LockMode {
    Single,
    Sharded
};

enum class FsyncPolicy {
    Always,
    EverySec,
    Never
};

enum class LogLevel {
    Debug,
    Info,
    Warn,
    Error
};

struct Config {
    std::string host = "0.0.0.0";
    uint16_t port = 6379;
    std::size_t max_keys = 100000;
    LockMode lock_mode = LockMode::Sharded;
    std::size_t num_shards = 16;
    FsyncPolicy fsync_policy = FsyncPolicy::EverySec;
    std::string wal_path = "kvstore.wal";
    std::size_t compact_threshold_bytes = 16 * 1024 * 1024;
    int expiry_interval_ms = 100;
    std::size_t max_key_bytes = 1024;
    std::size_t max_value_bytes = 1024 * 1024;
    std::size_t max_clients = 256;
    LogLevel log_level = LogLevel::Info;
    bool wal_enabled = true;
};

bool load_config_file(const std::string& path, Config& cfg, std::string& err);
bool parse_cli_args(int argc, char* argv[], Config& cfg, std::string& err, bool& show_help);
std::string format_usage(const char* prog_name);

}  // namespace kvstore
