#include "kvstore/protocol.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>
#include <vector>

namespace kvstore {
namespace {

std::string to_upper(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return s;
}

std::vector<std::string> split_spaces(const std::string& line) {
    std::vector<std::string> tokens;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && line[i] == ' ') {
            ++i;
        }
        if (i >= line.size()) {
            break;
        }
        std::size_t start = i;
        while (i < line.size() && line[i] != ' ') {
            ++i;
        }
        tokens.push_back(line.substr(start, i - start));
    }
    return tokens;
}

bool parse_positive_i64(const std::string& s, int64_t& out) {
    if (s.empty() || s[0] == '-') {
        return false;
    }
    char* end = nullptr;
    long long v = std::strtoll(s.c_str(), &end, 10);
    if (end == s.c_str() || *end != '\0' || v <= 0) {
        return false;
    }
    out = static_cast<int64_t>(v);
    return true;
}

}  // namespace

std::string process_command(const std::string& line, KVStore& store, const Config& cfg) {
    std::vector<std::string> args = split_spaces(line);
    if (args.empty()) {
        return "";
    }

    std::string cmd = to_upper(args[0]);

    if (cmd == "PING") {
        if (args.size() != 1) {
            return "-ERR wrong number of arguments for 'PING'\n";
        }
        return "+PONG\n";
    }

    if (cmd == "SET") {
        if (args.size() != 3 && args.size() != 5) {
            return "-ERR wrong number of arguments for 'SET'\n";
        }
        int64_t ttl_sec = -1;
        if (args.size() == 5) {
            if (to_upper(args[3]) != "EX") {
                return "-ERR syntax error\n";
            }
            if (!parse_positive_i64(args[4], ttl_sec)) {
                return "-ERR invalid expire time in 'SET'\n";
            }
        }
        SetStatus st = store.set(args[1], args[2], ttl_sec);
        switch (st) {
            case SetStatus::Ok:
                return "+OK\n";
            case SetStatus::KeyTooLarge:
                return "-ERR key too large (max " + std::to_string(cfg.max_key_bytes) + " bytes)\n";
            case SetStatus::ValueTooLarge:
                return "-ERR value too large (max " + std::to_string(cfg.max_value_bytes) + " bytes)\n";
            case SetStatus::InvalidTtl:
                return "-ERR invalid expire time in 'SET'\n";
            case SetStatus::IoError:
                return "-ERR persistence write failed\n";
        }
        return "-ERR internal error\n";
    }

    if (cmd == "GET") {
        if (args.size() != 2) {
            return "-ERR wrong number of arguments for 'GET'\n";
        }
        if (args[1].size() > cfg.max_key_bytes) {
            return "-ERR key too large\n";
        }
        auto val = store.get(args[1]);
        if (!val.has_value()) {
            return "$-1\n";
        }
        return "$" + std::to_string(val->size()) + "\n" + *val + "\n";
    }

    if (cmd == "DEL") {
        if (args.size() != 2) {
            return "-ERR wrong number of arguments for 'DEL'\n";
        }
        return store.del(args[1]) ? ":1\n" : ":0\n";
    }

    if (cmd == "EXISTS") {
        if (args.size() != 2) {
            return "-ERR wrong number of arguments for 'EXISTS'\n";
        }
        return store.exists(args[1]) ? ":1\n" : ":0\n";
    }

    if (cmd == "TTL") {
        if (args.size() != 2) {
            return "-ERR wrong number of arguments for 'TTL'\n";
        }
        return ":" + std::to_string(store.ttl(args[1])) + "\n";
    }

    if (cmd == "KEYS") {
        if (args.size() != 1 && args.size() != 2) {
            return "-ERR wrong number of arguments for 'KEYS'\n";
        }
        std::string prefix = (args.size() == 2) ? args[1] : "";
        auto matched = store.keys(prefix);
        std::sort(matched.begin(), matched.end());
        std::ostringstream oss;
        oss << "*" << matched.size() << "\n";
        for (const auto& k : matched) {
            oss << k << "\n";
        }
        return oss.str();
    }

    if (cmd == "STATS") {
        if (args.size() != 1) {
            return "-ERR wrong number of arguments for 'STATS'\n";
        }
        StoreStats st = store.stats();
        std::ostringstream oss;
        oss << "*7\n"
            << "keys:" << st.keys << "\n"
            << "memory_bytes:" << st.memory_bytes << "\n"
            << "hits:" << st.hits << "\n"
            << "misses:" << st.misses << "\n"
            << "evictions:" << st.evictions << "\n"
            << "expired_keys:" << st.expired_keys << "\n"
            << "uptime_sec:" << st.uptime_sec << "\n";
        return oss.str();
    }

    return "-ERR unknown command '" + args[0] + "'\n";
}

bool extract_line(std::string& buf,
                  std::size_t max_line_bytes,
                  bool& discarding_long_line,
                  std::string& out_line,
                  bool& line_too_long) {
    line_too_long = false;
    out_line.clear();

    std::size_t nl = buf.find('\n');
    if (nl == std::string::npos) {
        if (buf.size() > max_line_bytes) {
            discarding_long_line = true;
            buf.clear();
        }
        return false;
    }

    if (discarding_long_line) {
        buf.erase(0, nl + 1);
        discarding_long_line = false;
        line_too_long = true;
        return true;
    }

    if (nl > max_line_bytes) {
        buf.erase(0, nl + 1);
        line_too_long = true;
        return true;
    }

    out_line = buf.substr(0, nl);
    buf.erase(0, nl + 1);
    if (!out_line.empty() && out_line.back() == '\r') {
        out_line.pop_back();
    }
    return true;
}

}  // namespace kvstore
