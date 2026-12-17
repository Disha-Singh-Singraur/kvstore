#pragma once

#include "kvstore/config.hpp"
#include "kvstore/lru.hpp"
#include "kvstore/wal.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace kvstore {

struct StoreStats {
    std::size_t keys = 0;
    std::size_t memory_bytes = 0;
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t evictions = 0;
    uint64_t expired_keys = 0;
    int64_t uptime_sec = 0;
};

enum class SetStatus {
    Ok,
    KeyTooLarge,
    ValueTooLarge,
    InvalidTtl,
    IoError
};

class KVStore {
public:
    using ClockFn = std::function<int64_t()>;

    explicit KVStore(const Config& cfg, ClockFn clock_fn = nullptr);
    ~KVStore();

    KVStore(const KVStore&) = delete;
    KVStore& operator=(const KVStore&) = delete;

    bool init(std::string& err);
    void start_background();
    void stop_background();
    bool compact_wal();

    SetStatus set(const std::string& key, const std::string& value, int64_t ttl_seconds = -1);
    std::optional<std::string> get(const std::string& key);
    bool del(const std::string& key);
    bool exists(const std::string& key);
    int64_t ttl(const std::string& key);
    std::vector<std::string> keys(const std::string& prefix);
    StoreStats stats() const;

    std::size_t run_active_expiry_once(std::size_t max_samples_per_shard = 20);

private:
    struct Shard {
        explicit Shard(std::size_t cap) : cache(cap) {}
        mutable std::mutex mu;
        LruCache cache;
        std::unordered_map<std::string, int64_t> ttl_keys;
    };

    int64_t now_ms() const;
    Shard& shard_for(const std::string& key) const;
    bool is_expired(const LruNode* node, int64_t now) const;
    void erase_expired_locked(Shard& shard, const std::string& key);
    void background_loop();

    Config cfg_;
    ClockFn clock_fn_;
    int64_t start_time_ms_ = 0;
    std::vector<std::unique_ptr<Shard>> shards_;
    std::unique_ptr<Wal> wal_;

    std::atomic<uint64_t> hits_{0};
    std::atomic<uint64_t> misses_{0};
    std::atomic<uint64_t> evictions_{0};
    std::atomic<uint64_t> expired_keys_{0};

    std::atomic<bool> bg_running_{false};
    std::mutex bg_mu_;
    std::condition_variable bg_cv_;
    std::thread bg_thread_;
};

}  // namespace kvstore
