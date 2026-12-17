#include <gtest/gtest.h>
#include "kvstore/store.hpp"

#include <atomic>
#include <thread>
#include <vector>

using kvstore::Config;
using kvstore::KVStore;
using kvstore::LockMode;
using kvstore::SetStatus;

TEST(KVStoreTest, BasicCrudAndStats) {
    Config cfg;
    cfg.lock_mode = LockMode::Single;
    cfg.max_keys = 10;
    cfg.wal_enabled = false;

    KVStore store(cfg);
    EXPECT_EQ(store.set("foo", "bar"), SetStatus::Ok);
    EXPECT_TRUE(store.exists("foo"));

    auto val = store.get("foo");
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, "bar");

    EXPECT_FALSE(store.get("missing").has_value());
    EXPECT_TRUE(store.del("foo"));
    EXPECT_FALSE(store.exists("foo"));

    auto st = store.stats();
    EXPECT_EQ(st.keys, 0u);
    EXPECT_EQ(st.hits, 1u);
    EXPECT_EQ(st.misses, 1u);
}

TEST(KVStoreTest, LazyAndActiveExpiry) {
    std::atomic<int64_t> fake_now{1000000};
    Config cfg;
    cfg.lock_mode = LockMode::Single;
    cfg.wal_enabled = false;

    KVStore store(cfg, [&]() { return fake_now.load(); });
    EXPECT_EQ(store.set("k1", "v1", 5), SetStatus::Ok);
    EXPECT_EQ(store.set("k2", "v2", 10), SetStatus::Ok);
    EXPECT_EQ(store.set("k3", "v3", -1), SetStatus::Ok);

    EXPECT_EQ(store.ttl("k1"), 5);
    EXPECT_EQ(store.ttl("k3"), -1);
    EXPECT_EQ(store.ttl("nope"), -2);

    // Advance 6 seconds: k1 expired, k2 still live.
    fake_now += 6000;
    EXPECT_FALSE(store.get("k1").has_value());
    EXPECT_TRUE(store.get("k2").has_value());

    // Advance another 5 seconds: k2 expired, active expiry removes it.
    fake_now += 5000;
    EXPECT_EQ(store.run_active_expiry_once(20), 1u);
    EXPECT_FALSE(store.exists("k2"));
    EXPECT_TRUE(store.exists("k3"));
}

TEST(KVStoreTest, PrefixKeysAndEviction) {
    Config cfg;
    cfg.lock_mode = LockMode::Single;
    cfg.max_keys = 2;
    cfg.wal_enabled = false;

    KVStore store(cfg);
    store.set("user:1", "alice");
    store.set("user:2", "bob");
    store.set("item:1", "book");

    auto st = store.stats();
    EXPECT_EQ(st.keys, 2u);
    EXPECT_EQ(st.evictions, 1u);

    auto item_keys = store.keys("item:");
    ASSERT_EQ(item_keys.size(), 1u);
    EXPECT_EQ(item_keys[0], "item:1");
}

TEST(KVStoreTest, ShardedConcurrentAccess) {
    Config cfg;
    cfg.lock_mode = LockMode::Sharded;
    cfg.num_shards = 16;
    cfg.max_keys = 10000;
    cfg.wal_enabled = false;

    KVStore store(cfg);
    store.start_background();

    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&, t]() {
            for (int i = 0; i < 500; ++i) {
                std::string k = "t" + std::to_string(t) + "_k" + std::to_string(i % 100);
                store.set(k, "val_" + std::to_string(i), (i % 5 == 0) ? 1 : -1);
                store.get(k);
                if (i % 10 == 0) {
                    store.del(k);
                }
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    auto st = store.stats();
    EXPECT_GT(st.hits + st.misses, 0u);
    store.stop_background();
}
