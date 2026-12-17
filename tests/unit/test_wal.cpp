#include <gtest/gtest.h>
#include "kvstore/wal.hpp"

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using kvstore::FsyncPolicy;
using kvstore::Wal;
using kvstore::WalEntry;
using kvstore::WalOp;

TEST(WalTest, AppendAndReplay) {
    std::string path = "test_wal_basic.log";
    std::remove(path.c_str());

    {
        Wal wal;
        std::string err;
        ASSERT_TRUE(wal.open(path, FsyncPolicy::Never, err)) << err;
        ASSERT_TRUE(wal.append_set("k1", "v1", -1));
        ASSERT_TRUE(wal.append_set("k2", "v2", 9999999999999LL));
        ASSERT_TRUE(wal.append_del("k1"));
        wal.close();
    }

    {
        Wal wal;
        std::string err;
        ASSERT_TRUE(wal.open(path, FsyncPolicy::Never, err)) << err;
        std::vector<std::string> ops;
        ASSERT_TRUE(wal.replay([&](WalOp op, const std::string& k, const std::string& v, int64_t exp) {
            if (op == WalOp::Set) {
                ops.push_back("SET:" + k + "=" + v + "@" + std::to_string(exp));
            } else {
                ops.push_back("DEL:" + k);
            }
        }, err)) << err;

        ASSERT_EQ(ops.size(), 3u);
        EXPECT_EQ(ops[0], "SET:k1=v1@-1");
        EXPECT_EQ(ops[1], "SET:k2=v2@9999999999999");
        EXPECT_EQ(ops[2], "DEL:k1");
        wal.close();
    }

    std::remove(path.c_str());
}

TEST(WalTest, TruncatedTailRecovery) {
    std::string path = "test_wal_corrupt.log";
    std::remove(path.c_str());

    {
        Wal wal;
        std::string err;
        ASSERT_TRUE(wal.open(path, FsyncPolicy::Always, err));
        ASSERT_TRUE(wal.append_set("good", "value", -1));
        wal.close();
    }

    // Append garbage bytes simulating a torn write during crash.
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        const char garbage[10] = {15, 0, 0, 0, 1, 2, 3, 4, 5, 6};
        out.write(garbage, sizeof(garbage));
    }

    {
        Wal wal;
        std::string err;
        ASSERT_TRUE(wal.open(path, FsyncPolicy::Never, err));
        int count = 0;
        std::string last_k;
        ASSERT_TRUE(wal.replay([&](WalOp, const std::string& k, const std::string&, int64_t) {
            ++count;
            last_k = k;
        }, err));
        EXPECT_EQ(count, 1);
        EXPECT_EQ(last_k, "good");
        wal.close();
    }

    std::remove(path.c_str());
}

TEST(WalTest, CompactionReplacesWithLiveKeys) {
    std::string path = "test_wal_compact.log";
    std::remove(path.c_str());

    Wal wal;
    std::string err;
    ASSERT_TRUE(wal.open(path, FsyncPolicy::Never, err));
    ASSERT_TRUE(wal.append_set("dead", "1", -1));
    ASSERT_TRUE(wal.append_del("dead"));
    ASSERT_TRUE(wal.append_set("live", "2", -1));

    std::size_t before = wal.file_size();
    std::vector<WalEntry> live = {{"live", "2", -1}};
    ASSERT_TRUE(wal.compact(live));
    EXPECT_LT(wal.file_size(), before);
    wal.close();

    Wal wal2;
    ASSERT_TRUE(wal2.open(path, FsyncPolicy::Never, err));
    int count = 0;
    ASSERT_TRUE(wal2.replay([&](WalOp op, const std::string& k, const std::string& v, int64_t) {
        EXPECT_EQ(op, WalOp::Set);
        EXPECT_EQ(k, "live");
        EXPECT_EQ(v, "2");
        ++count;
    }, err));
    EXPECT_EQ(count, 1);
    wal2.close();

    std::remove(path.c_str());
}
