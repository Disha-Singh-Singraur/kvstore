#include "kvstore/config.hpp"

#include <cstdlib>
#include <fstream>
#include <sstream>

namespace kvstore {
namespace {

std::string trim(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    std::size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

bool parse_size(const std::string& val, std::size_t& out) {
    if (val.empty() || val[0] == '-') {
        return false;
    }
    char* end = nullptr;
    unsigned long long parsed = std::strtoull(val.c_str(), &end, 10);
    if (end == val.c_str() || *end != '\0') {
        return false;
    }
    out = static_cast<std::size_t>(parsed);
    return true;
}

bool parse_int(const std::string& val, int& out) {
    if (val.empty()) {
        return false;
    }
    char* end = nullptr;
    long parsed = std::strtol(val.c_str(), &end, 10);
    if (end == val.c_str() || *end != '\0') {
        return false;
    }
    out = static_cast<int>(parsed);
    return true;
}

bool apply_kv(const std::string& key, const std::string& val, Config& cfg, std::string& err) {
    if (key == "host") {
        cfg.host = val;
        return true;
    }
    if (key == "port") {
        std::size_t p = 0;
        if (!parse_size(val, p) || p == 0 || p > 65535) {
            err = "invalid port: " + val;
            return false;
        }
        cfg.port = static_cast<uint16_t>(p);
        return true;
    }
    if (key == "max_keys") {
        if (!parse_size(val, cfg.max_keys) || cfg.max_keys == 0) {
            err = "invalid max_keys: " + val;
            return false;
        }
        return true;
    }
    if (key == "lock_mode") {
        if (val == "single") {
            cfg.lock_mode = LockMode::Single;
            return true;
        }
        if (val == "sharded") {
            cfg.lock_mode = LockMode::Sharded;
            return true;
        }
        err = "invalid lock_mode: " + val;
        return false;
    }
    if (key == "num_shards") {
        if (!parse_size(val, cfg.num_shards) || cfg.num_shards == 0) {
            err = "invalid num_shards: " + val;
            return false;
        }
        return true;
    }
    if (key == "fsync_policy") {
        if (val == "always") {
            cfg.fsync_policy = FsyncPolicy::Always;
            return true;
        }
        if (val == "everysec") {
            cfg.fsync_policy = FsyncPolicy::EverySec;
            return true;
        }
        if (val == "never") {
            cfg.fsync_policy = FsyncPolicy::Never;
            return true;
        }
        err = "invalid fsync_policy: " + val;
        return false;
    }
    if (key == "wal_path") {
        cfg.wal_path = val;
        return true;
    }
    if (key == "wal_enabled") {
        if (val == "true" || val == "1") {
            cfg.wal_enabled = true;
            return true;
        }
        if (val == "false" || val == "0") {
            cfg.wal_enabled = false;
            return true;
        }
        err = "invalid wal_enabled: " + val;
        return false;
    }
    if (key == "compact_threshold_bytes") {
        if (!parse_size(val, cfg.compact_threshold_bytes) || cfg.compact_threshold_bytes == 0) {
            err = "invalid compact_threshold_bytes: " + val;
            return false;
        }
        return true;
    }
    if (key == "expiry_interval_ms") {
        if (!parse_int(val, cfg.expiry_interval_ms) || cfg.expiry_interval_ms <= 0) {
            err = "invalid expiry_interval_ms: " + val;
            return false;
        }
        return true;
    }
    if (key == "max_key_bytes") {
        if (!parse_size(val, cfg.max_key_bytes) || cfg.max_key_bytes == 0) {
            err = "invalid max_key_bytes: " + val;
            return false;
        }
        return true;
    }
    if (key == "max_value_bytes") {
        if (!parse_size(val, cfg.max_value_bytes) || cfg.max_value_bytes == 0) {
            err = "invalid max_value_bytes: " + val;
            return false;
        }
        return true;
    }
    if (key == "max_clients") {
        if (!parse_size(val, cfg.max_clients) || cfg.max_clients == 0) {
            err = "invalid max_clients: " + val;
            return false;
        }
        return true;
    }
    if (key == "log_level") {
        if (val == "debug") {
            cfg.log_level = LogLevel::Debug;
            return true;
        }
        if (val == "info") {
            cfg.log_level = LogLevel::Info;
            return true;
        }
        if (val == "warn") {
            cfg.log_level = LogLevel::Warn;
            return true;
        }
        if (val == "error") {
            cfg.log_level = LogLevel::Error;
            return true;
        }
        err = "invalid log_level: " + val;
        return false;
    }
    err = "unknown config key: " + key;
    return false;
}

}  // namespace

bool load_config_file(const std::string& path, Config& cfg, std::string& err) {
    std::ifstream in(path);
    if (!in.is_open()) {
        err = "failed to open config file: " + path;
        return false;
    }

    std::string line;
    int lineno = 0;
    while (std::getline(in, line)) {
        ++lineno;
        std::string cleaned = trim(line);
        if (cleaned.empty() || cleaned[0] == '#') {
            continue;
        }
        std::size_t eq = cleaned.find('=');
        if (eq == std::string::npos) {
            err = "syntax error at line " + std::to_string(lineno);
            return false;
        }
        std::string k = trim(cleaned.substr(0, eq));
        std::string v = trim(cleaned.substr(eq + 1));
        if (!apply_kv(k, v, cfg, err)) {
            err = "line " + std::to_string(lineno) + ": " + err;
            return false;
        }
    }
    return true;
}

bool parse_cli_args(int argc, char* argv[], Config& cfg, std::string& err, bool& show_help) {
    show_help = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            show_help = true;
            return true;
        }
        auto next_val = [&](std::string& out) -> bool {
            if (i + 1 >= argc) {
                err = "missing value for " + arg;
                return false;
            }
            out = argv[++i];
            return true;
        };

        std::string val;
        if (arg == "--config" || arg == "-c") {
            if (!next_val(val)) return false;
            if (!load_config_file(val, cfg, err)) return false;
        } else if (arg == "--host") {
            if (!next_val(val) || !apply_kv("host", val, cfg, err)) return false;
        } else if (arg == "--port" || arg == "-p") {
            if (!next_val(val) || !apply_kv("port", val, cfg, err)) return false;
        } else if (arg == "--max-keys") {
            if (!next_val(val) || !apply_kv("max_keys", val, cfg, err)) return false;
        } else if (arg == "--lock-mode") {
            if (!next_val(val) || !apply_kv("lock_mode", val, cfg, err)) return false;
        } else if (arg == "--num-shards") {
            if (!next_val(val) || !apply_kv("num_shards", val, cfg, err)) return false;
        } else if (arg == "--fsync") {
            if (!next_val(val) || !apply_kv("fsync_policy", val, cfg, err)) return false;
        } else if (arg == "--wal") {
            if (!next_val(val) || !apply_kv("wal_path", val, cfg, err)) return false;
        } else if (arg == "--no-wal") {
            cfg.wal_enabled = false;
        } else if (arg == "--compact-threshold") {
            if (!next_val(val) || !apply_kv("compact_threshold_bytes", val, cfg, err)) return false;
        } else if (arg == "--expiry-interval") {
            if (!next_val(val) || !apply_kv("expiry_interval_ms", val, cfg, err)) return false;
        } else if (arg == "--max-clients") {
            if (!next_val(val) || !apply_kv("max_clients", val, cfg, err)) return false;
        } else if (arg == "--log-level") {
            if (!next_val(val) || !apply_kv("log_level", val, cfg, err)) return false;
        } else {
            err = "unknown argument: " + arg;
            return false;
        }
    }
    return true;
}

std::string format_usage(const char* prog_name) {
    std::ostringstream oss;
    oss << "Usage: " << prog_name << " [options]\n"
        << "  -c, --config <path>          Load key=value config file\n"
        << "  -p, --port <port>            TCP listen port (default: 6379)\n"
        << "      --host <addr>            Bind address (default: 0.0.0.0)\n"
        << "      --max-keys <n>           Maximum keys before LRU eviction (default: 100000)\n"
        << "      --lock-mode <mode>       single | sharded (default: sharded)\n"
        << "      --num-shards <n>         Shard count when sharded (default: 16)\n"
        << "      --fsync <policy>         always | everysec | never (default: everysec)\n"
        << "      --wal <path>             WAL file path (default: kvstore.wal)\n"
        << "      --no-wal                 Disable WAL persistence\n"
        << "      --compact-threshold <b>  WAL compaction threshold in bytes\n"
        << "      --expiry-interval <ms>   Active expiry interval in ms (default: 100)\n"
        << "      --max-clients <n>        Max concurrent clients (default: 256)\n"
        << "      --log-level <lvl>        debug | info | warn | error (default: info)\n"
        << "  -h, --help                   Show this help\n";
    return oss.str();
}

}  // namespace kvstore
