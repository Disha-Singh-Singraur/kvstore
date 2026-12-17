#include <gtest/gtest.h>
#include "kvstore/protocol.hpp"

using kvstore::Config;
using kvstore::KVStore;
using kvstore::LockMode;
using kvstore::extract_line;
using kvstore::process_command;

TEST(ProtocolTest, CommandsAndErrors) {
    Config cfg;
    cfg.lock_mode = LockMode::Single;
    cfg.wal_enabled = false;
    cfg.max_key_bytes = 16;
    cfg.max_value_bytes = 32;

    KVStore store(cfg);

    EXPECT_EQ(process_command("PING", store, cfg), "+PONG\n");
    EXPECT_EQ(process_command("PING extra", store, cfg), "-ERR wrong number of arguments for 'PING'\n");
    EXPECT_EQ(process_command("SET k1 v1", store, cfg), "+OK\n");
    EXPECT_EQ(process_command("GET k1", store, cfg), "$2\nv1\n");
    EXPECT_EQ(process_command("GET missing", store, cfg), "$-1\n");
    EXPECT_EQ(process_command("EXISTS k1", store, cfg), ":1\n");
    EXPECT_EQ(process_command("TTL k1", store, cfg), ":-1\n");
    EXPECT_EQ(process_command("SET k2 v2 EX 10", store, cfg), "+OK\n");
    EXPECT_EQ(process_command("DEL k1", store, cfg), ":1\n");
    EXPECT_EQ(process_command("DEL k1", store, cfg), ":0\n");
    EXPECT_EQ(process_command("NOPE", store, cfg), "-ERR unknown command 'NOPE'\n");
    EXPECT_EQ(process_command("SET 12345678901234567 v", store, cfg),
              "-ERR key too large (max 16 bytes)\n");
}

TEST(ProtocolTest, ExtractLinePartialAndPipelined) {
    std::string buf = "PING\r\nSET a ";
    bool discarding = false;
    std::string line;
    bool too_long = false;

    ASSERT_TRUE(extract_line(buf, 64, discarding, line, too_long));
    EXPECT_FALSE(too_long);
    EXPECT_EQ(line, "PING");

    EXPECT_FALSE(extract_line(buf, 64, discarding, line, too_long));
    buf += "1\nGET a\n";

    ASSERT_TRUE(extract_line(buf, 64, discarding, line, too_long));
    EXPECT_EQ(line, "SET a 1");

    ASSERT_TRUE(extract_line(buf, 64, discarding, line, too_long));
    EXPECT_EQ(line, "GET a");
    EXPECT_TRUE(buf.empty());
}

TEST(ProtocolTest, ExtractOversizedLine) {
    std::string buf(200, 'x');
    buf += "\nPING\n";
    bool discarding = false;
    std::string line;
    bool too_long = false;

    ASSERT_TRUE(extract_line(buf, 64, discarding, line, too_long));
    EXPECT_TRUE(too_long);

    ASSERT_TRUE(extract_line(buf, 64, discarding, line, too_long));
    EXPECT_FALSE(too_long);
    EXPECT_EQ(line, "PING");
}
