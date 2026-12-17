#include "kvstore/store.hpp"

#include <chrono>

namespace kvstore {
namespace {

int64_t default_clock_ms() {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

}  // namespace

KVStore::KVStore(const Config& cfg, ClockFn clock_fn)
    : cfg_(cfg), clock_fn_(clock_fn ? std::move(clock_fn) : default_clock_ms) {
    start_time_ms_ = now_ms();
    std::size_t shard_count = (cfg_.lock_mode == LockMode::Single) ? 1 : cfg_.num_shards;
    if (shard_count == 0) {
        shard_count = 1;
    }

    std::size_t base_cap = cfg_.max_keys / shard_count;
    std::size_t rem = cfg_.max_keys % shard_count;
    shards_.reserve(shard_count);
    for (std::size_t i = 0; i < shard_count; ++i) {
        std::size_t cap = base_cap + (i < rem ? 1 : 0);
        if (cap == 0 && cfg_.max_keys > 0) {
            cap = 1;
        }
        shards_.push_back(std::make_unique<Shard>(cap));
    }
}

KVStore::~KVStore() {
    stop_background();
    if (wal_) {
        wal_->close();
    }
}

bool KVStore::init(std::string& err) {
    if (!cfg_.wal_enabled) {
        return true;
    }

    wal_ = std::make_unique<Wal>();
    if (!wal_->open(cfg_.wal_path, cfg_.fsync_policy, err)) {
        return false;
    }

    int64_t now = now_ms();
    bool ok = wal_->replay([this, now](WalOp op, const std::string& key, const std::string& value, int64_t expire_ms) {
        Shard& shard = shard_for(key);
        std::lock_guard<std::mutex> lock(shard.mu);
        if (op == WalOp::Del) {
            shard.cache.remove(key);
            shard.ttl_keys.erase(key);
            return;
        }
        if (expire_ms != -1 && expire_ms <= now) {
            shard.cache.remove(key);
            shard.ttl_keys.erase(key);
            return;
        }
        std::string evicted_key;
        if (shard.cache.put(key, value, expire_ms, &evicted_key)) {
            shard.ttl_keys.erase(evicted_key);
        }
        if (expire_ms != -1) {
            shard.ttl_keys[key] = expire_ms;
        } else {
            shard.ttl_keys.erase(key);
        }
    }, err);

    return ok;
}

int64_t KVStore::now_ms() const {
    return clock_fn_();
}

KVStore::Shard& KVStore::shard_for(const std::string& key) const {
    if (shards_.size() == 1) {
        return *shards_[0];
    }
    std::size_t idx = std::hash<std::string>{}(key) % shards_.size();
    return *shards_[idx];
}

bool KVStore::is_expired(const LruNode* node, int64_t now) const {
    return node->expire_at_ms != -1 && node->expire_at_ms <= now;
}

void KVStore::erase_expired_locked(Shard& shard, const std::string& key) {
    shard.cache.remove(key);
    shard.ttl_keys.erase(key);
    expired_keys_.fetch_add(1, std::memory_order_relaxed);
}

void KVStore::start_background() {
    bool expected = false;
    if (!bg_running_.compare_exchange_strong(expected, true)) {
        return;
    }
    bg_thread_ = std::thread(&KVStore::background_loop, this);
}

void KVStore::stop_background() {
    if (!bg_running_.exchange(false)) {
        return;
    }
    bg_cv_.notify_all();
    if (bg_thread_.joinable()) {
        bg_thread_.join();
    }
}

void KVStore::background_loop() {
    auto last_sync = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lock(bg_mu_);
    while (bg_running_.load()) {
        bg_cv_.wait_for(lock, std::chrono::milliseconds(cfg_.expiry_interval_ms), [this]() {
            return !bg_running_.load();
        });
        if (!bg_running_.load()) {
            break;
        }
        lock.unlock();
        run_active_expiry_once(20);
        if (wal_) {
            auto now = std::chrono::steady_clock::now();
            if (cfg_.fsync_policy == FsyncPolicy::EverySec &&
                std::chrono::duration_cast<std::chrono::milliseconds>(now - last_sync).count() >= 1000) {
                wal_->sync();
                last_sync = now;
            }
            if (wal_->file_size() >= cfg_.compact_threshold_bytes) {
                compact_wal();
            }
        }
        lock.lock();
    }
}

bool KVStore::compact_wal() {
    if (!wal_) {
        return true;
    }

    // Lock shards 0..N-1 in ascending order first, then wal_mutex inside wal_->compact().
    std::vector<std::unique_lock<std::mutex>> locks;
    locks.reserve(shards_.size());
    for (auto& shard_ptr : shards_) {
        locks.emplace_back(shard_ptr->mu);
    }

    int64_t now = now_ms();
    std::vector<WalEntry> live_entries;
    for (auto& shard_ptr : shards_) {
        std::vector<std::string> expired;
        shard_ptr->cache.for_each([&](const LruNode& node) {
            if (is_expired(&node, now)) {
                expired.push_back(node.key);
            } else {
                live_entries.push_back(WalEntry{node.key, node.value, node.expire_at_ms});
            }
        });
        for (const auto& k : expired) {
            erase_expired_locked(*shard_ptr, k);
        }
    }

    return wal_->compact(live_entries);
}

SetStatus KVStore::set(const std::string& key, const std::string& value, int64_t ttl_seconds) {
    if (key.empty() || key.size() > cfg_.max_key_bytes) {
        return SetStatus::KeyTooLarge;
    }
    if (value.size() > cfg_.max_value_bytes) {
        return SetStatus::ValueTooLarge;
    }
    if (ttl_seconds == 0 || ttl_seconds < -1) {
        return SetStatus::InvalidTtl;
    }

    int64_t expire_at = -1;
    if (ttl_seconds > 0) {
        expire_at = now_ms() + ttl_seconds * 1000;
    }

    Shard& shard = shard_for(key);
    std::lock_guard<std::mutex> lock(shard.mu);

    if (wal_) {
        if (const std::string* victim = shard.cache.evict_candidate(key)) {
            if (!wal_->append_del(*victim)) {
                return SetStatus::IoError;
            }
        }
        if (!wal_->append_set(key, value, expire_at)) {
            return SetStatus::IoError;
        }
    }

    std::string evicted_key;
    bool evicted = shard.cache.put(key, value, expire_at, &evicted_key);
    if (evicted) {
        shard.ttl_keys.erase(evicted_key);
        evictions_.fetch_add(1, std::memory_order_relaxed);
    }

    if (expire_at != -1) {
        shard.ttl_keys[key] = expire_at;
    } else {
        shard.ttl_keys.erase(key);
    }

    return SetStatus::Ok;
}

std::optional<std::string> KVStore::get(const std::string& key) {
    Shard& shard = shard_for(key);
    std::lock_guard<std::mutex> lock(shard.mu);

    LruNode* node = shard.cache.get(key);
    if (node == nullptr) {
        misses_.fetch_add(1, std::memory_order_relaxed);
        return std::nullopt;
    }
    if (is_expired(node, now_ms())) {
        erase_expired_locked(shard, key);
        misses_.fetch_add(1, std::memory_order_relaxed);
        return std::nullopt;
    }

    hits_.fetch_add(1, std::memory_order_relaxed);
    return node->value;
}

bool KVStore::del(const std::string& key) {
    Shard& shard = shard_for(key);
    std::lock_guard<std::mutex> lock(shard.mu);

    if (shard.cache.peek(key) == nullptr) {
        return false;
    }
    if (wal_ && !wal_->append_del(key)) {
        return false;
    }
    bool removed = shard.cache.remove(key);
    shard.ttl_keys.erase(key);
    return removed;
}

bool KVStore::exists(const std::string& key) {
    Shard& shard = shard_for(key);
    std::lock_guard<std::mutex> lock(shard.mu);

    LruNode* node = shard.cache.peek(key);
    if (node == nullptr) {
        return false;
    }
    if (is_expired(node, now_ms())) {
        erase_expired_locked(shard, key);
        return false;
    }
    return true;
}

int64_t KVStore::ttl(const std::string& key) {
    Shard& shard = shard_for(key);
    std::lock_guard<std::mutex> lock(shard.mu);

    LruNode* node = shard.cache.peek(key);
    if (node == nullptr) {
        return -2;
    }
    int64_t now = now_ms();
    if (is_expired(node, now)) {
        erase_expired_locked(shard, key);
        return -2;
    }
    if (node->expire_at_ms == -1) {
        return -1;
    }
    int64_t rem_ms = node->expire_at_ms - now;
    return (rem_ms + 999) / 1000;
}

std::vector<std::string> KVStore::keys(const std::string& prefix) {
    int64_t now = now_ms();
    std::vector<std::string> result;

    for (auto& shard_ptr : shards_) {
        std::lock_guard<std::mutex> lock(shard_ptr->mu);
        std::vector<std::string> expired;
        shard_ptr->cache.for_each([&](const LruNode& node) {
            if (is_expired(&node, now)) {
                expired.push_back(node.key);
            } else if (prefix.empty() || node.key.compare(0, prefix.size(), prefix) == 0) {
                result.push_back(node.key);
            }
        });
        for (const auto& k : expired) {
            erase_expired_locked(*shard_ptr, k);
        }
    }
    return result;
}

StoreStats KVStore::stats() const {
    StoreStats st;
    for (const auto& shard_ptr : shards_) {
        std::lock_guard<std::mutex> lock(shard_ptr->mu);
        st.keys += shard_ptr->cache.size();
        st.memory_bytes += shard_ptr->cache.memory_bytes();
    }
    st.hits = hits_.load(std::memory_order_relaxed);
    st.misses = misses_.load(std::memory_order_relaxed);
    st.evictions = evictions_.load(std::memory_order_relaxed);
    st.expired_keys = expired_keys_.load(std::memory_order_relaxed);
    st.uptime_sec = (now_ms() - start_time_ms_) / 1000;
    return st;
}

std::size_t KVStore::run_active_expiry_once(std::size_t max_samples_per_shard) {
    int64_t now = now_ms();
    std::size_t total_removed = 0;

    for (auto& shard_ptr : shards_) {
        std::lock_guard<std::mutex> lock(shard_ptr->mu);
        std::vector<std::string> expired;
        std::size_t checked = 0;
        for (const auto& kv : shard_ptr->ttl_keys) {
            if (checked >= max_samples_per_shard) {
                break;
            }
            ++checked;
            if (kv.second <= now) {
                expired.push_back(kv.first);
            }
        }
        for (const auto& k : expired) {
            erase_expired_locked(*shard_ptr, k);
            ++total_removed;
        }
    }
    return total_removed;
}

}  // namespace kvstore
