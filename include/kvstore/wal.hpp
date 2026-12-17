#pragma once

#include "kvstore/config.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace kvstore {

enum class WalOp : uint8_t {
    Set = 1,
    Del = 2
};

struct WalEntry {
    std::string key;
    std::string value;
    int64_t expire_ms = -1;
};

class Wal {
public:
    using ReplayCallback = std::function<void(WalOp op,
                                              const std::string& key,
                                              const std::string& value,
                                              int64_t expire_ms)>;

    Wal() = default;
    ~Wal();

    Wal(const Wal&) = delete;
    Wal& operator=(const Wal&) = delete;

    bool open(const std::string& path, FsyncPolicy policy, std::string& err);
    void close();

    bool replay(const ReplayCallback& cb, std::string& err);

    bool append_set(const std::string& key, const std::string& value, int64_t expire_ms);
    bool append_del(const std::string& key);
    bool sync();

    bool compact(const std::vector<WalEntry>& live_entries);

    std::size_t file_size() const { return file_size_.load(std::memory_order_relaxed); }

private:
    bool append_record(WalOp op, const std::string& key, const std::string& value, int64_t expire_ms);
    static std::vector<uint8_t> encode_record(WalOp op,
                                              const std::string& key,
                                              const std::string& value,
                                              int64_t expire_ms);

    mutable std::mutex mu_;
    std::string path_;
    FsyncPolicy policy_ = FsyncPolicy::EverySec;
    int fd_ = -1;
    std::atomic<std::size_t> file_size_{0};
};

}  // namespace kvstore
