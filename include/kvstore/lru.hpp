#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace kvstore {

struct LruNode {
    std::string key;
    std::string value;
    int64_t expire_at_ms = -1;
    LruNode* prev = nullptr;
    LruNode* next = nullptr;
};

class LruCache {
public:
    explicit LruCache(std::size_t capacity);
    ~LruCache();

    LruCache(const LruCache&) = delete;
    LruCache& operator=(const LruCache&) = delete;

    LruNode* get(const std::string& key);
    LruNode* peek(const std::string& key) const;

    // Inserts or updates key. If full and key is new, evicts least recently used
    // and writes its key to evicted_key (if non-null).
    bool put(const std::string& key,
             const std::string& value,
             int64_t expire_at_ms,
             std::string* evicted_key = nullptr);

    bool remove(const std::string& key);
    const std::string* evict_candidate(const std::string& incoming_key) const;

    std::size_t size() const { return index_.size(); }
    std::size_t capacity() const { return capacity_; }
    std::size_t memory_bytes() const { return memory_bytes_; }

    template <typename Fn>
    void for_each(Fn&& fn) const {
        for (const LruNode* cur = head_; cur != nullptr; cur = cur->next) {
            fn(*cur);
        }
    }

private:
    void attach_front(LruNode* node);
    void unlink(LruNode* node);
    static std::size_t node_bytes(const std::string& k, const std::string& v);

    std::size_t capacity_;
    std::size_t memory_bytes_ = 0;
    LruNode* head_ = nullptr;
    LruNode* tail_ = nullptr;
    std::unordered_map<std::string, LruNode*> index_;
};

}  // namespace kvstore
