#include "kvstore/lru.hpp"

namespace kvstore {

LruCache::LruCache(std::size_t capacity) : capacity_(capacity) {}

LruCache::~LruCache() {
    LruNode* cur = head_;
    while (cur != nullptr) {
        LruNode* nxt = cur->next;
        delete cur;
        cur = nxt;
    }
}

std::size_t LruCache::node_bytes(const std::string& k, const std::string& v) {
    return sizeof(LruNode) + k.size() + v.size();
}

void LruCache::attach_front(LruNode* node) {
    node->prev = nullptr;
    node->next = head_;
    if (head_ != nullptr) {
        head_->prev = node;
    }
    head_ = node;
    if (tail_ == nullptr) {
        tail_ = node;
    }
}

void LruCache::unlink(LruNode* node) {
    if (node->prev != nullptr) {
        node->prev->next = node->next;
    } else {
        head_ = node->next;
    }
    if (node->next != nullptr) {
        node->next->prev = node->prev;
    } else {
        tail_ = node->prev;
    }
    node->prev = nullptr;
    node->next = nullptr;
}

LruNode* LruCache::get(const std::string& key) {
    auto it = index_.find(key);
    if (it == index_.end()) {
        return nullptr;
    }
    LruNode* node = it->second;
    if (node != head_) {
        unlink(node);
        attach_front(node);
    }
    return node;
}

LruNode* LruCache::peek(const std::string& key) const {
    auto it = index_.find(key);
    if (it == index_.end()) {
        return nullptr;
    }
    return it->second;
}

bool LruCache::put(const std::string& key,
                   const std::string& value,
                   int64_t expire_at_ms,
                   std::string* evicted_key) {
    if (capacity_ == 0) {
        return false;
    }

    auto it = index_.find(key);
    if (it != index_.end()) {
        LruNode* node = it->second;
        memory_bytes_ -= node_bytes(node->key, node->value);
        node->value = value;
        node->expire_at_ms = expire_at_ms;
        memory_bytes_ += node_bytes(node->key, node->value);
        if (node != head_) {
            unlink(node);
            attach_front(node);
        }
        return false;
    }

    bool evicted = false;
    if (index_.size() >= capacity_ && tail_ != nullptr) {
        LruNode* victim = tail_;
        if (evicted_key != nullptr) {
            *evicted_key = victim->key;
        }
        unlink(victim);
        index_.erase(victim->key);
        memory_bytes_ -= node_bytes(victim->key, victim->value);
        delete victim;
        evicted = true;
    }

    auto* node = new LruNode{key, value, expire_at_ms, nullptr, nullptr};
    attach_front(node);
    index_.emplace(node->key, node);
    memory_bytes_ += node_bytes(node->key, node->value);
    return evicted;
}

bool LruCache::remove(const std::string& key) {
    auto it = index_.find(key);
    if (it == index_.end()) {
        return false;
    }
    LruNode* node = it->second;
    unlink(node);
    index_.erase(it);
    memory_bytes_ -= node_bytes(node->key, node->value);
    delete node;
    return true;
}

const std::string* LruCache::evict_candidate(const std::string& incoming_key) const {
    if (capacity_ == 0 || index_.size() < capacity_ || tail_ == nullptr) {
        return nullptr;
    }
    if (index_.find(incoming_key) != index_.end()) {
        return nullptr;
    }
    return &tail_->key;
}

}  // namespace kvstore
