#include <gtest/gtest.h>
#include "kvstore/lru.hpp"

using kvstore::LruCache;
using kvstore::LruNode;

TEST(LruCacheTest, BasicPutGetRemove) {
    LruCache cache(3);
    EXPECT_EQ(cache.size(), 0u);

    std::string evicted;
    EXPECT_FALSE(cache.put("a", "1", -1, &evicted));
    EXPECT_FALSE(cache.put("b", "2", -1, &evicted));
    EXPECT_EQ(cache.size(), 2u);

    LruNode* node = cache.get("a");
    ASSERT_NE(node, nullptr);
    EXPECT_EQ(node->value, "1");

    EXPECT_TRUE(cache.remove("a"));
    EXPECT_EQ(cache.get("a"), nullptr);
    EXPECT_EQ(cache.size(), 1u);
}

TEST(LruCacheTest, EvictsLeastRecentlyUsed) {
    LruCache cache(2);
    std::string evicted;

    cache.put("k1", "v1", -1, &evicted);
    cache.put("k2", "v2", -1, &evicted);

    // Touch k1 so k2 becomes least recently used.
    ASSERT_NE(cache.get("k1"), nullptr);

    EXPECT_TRUE(cache.put("k3", "v3", -1, &evicted));
    EXPECT_EQ(evicted, "k2");
    EXPECT_EQ(cache.get("k2"), nullptr);
    EXPECT_NE(cache.get("k1"), nullptr);
    EXPECT_NE(cache.get("k3"), nullptr);
}

TEST(LruCacheTest, UpdateExistingDoesNotEvict) {
    LruCache cache(2);
    std::string evicted;

    cache.put("k1", "v1", -1, &evicted);
    cache.put("k2", "v2", -1, &evicted);
    EXPECT_FALSE(cache.put("k1", "v1_updated", -1, &evicted));

    EXPECT_EQ(cache.get("k1")->value, "v1_updated");
    EXPECT_NE(cache.get("k2"), nullptr);
}

TEST(LruCacheTest, CapacityOne) {
    LruCache cache(1);
    std::string evicted;

    EXPECT_FALSE(cache.put("a", "1", -1, &evicted));
    EXPECT_TRUE(cache.put("b", "2", -1, &evicted));
    EXPECT_EQ(evicted, "a");
    EXPECT_EQ(cache.get("a"), nullptr);
    EXPECT_EQ(cache.get("b")->value, "2");
}
