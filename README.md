# KVStore

A multi-threaded, persistent key-value store written from scratch in C++17 (standard library only for the server; Google Test for unit tests). It provides a Redis-like line-based TCP protocol, O(1) LRU eviction, lazy and active TTL expiry, configurable single-mutex or sharded locking, and a CRC32-protected write-ahead log (WAL) with compaction.

---

## Architecture

```
                    +-------------------+
                    |    TCP Clients    |
                    +---------+---------+
                              |  TCP (line-based text protocol)
                              v
+-------------------------------------------------------------+
|                         TcpServer                           |
|  - poll() + accept() loop on listening socket               |
|  - one worker thread per client (bounded by max_clients)    |
|  - SIGINT / SIGTERM graceful shutdown                       |
+-----------------------------+-------------------------------+
                              |
                              v
+-------------------------------------------------------------+
|                       Protocol Parser                       |
|  - incremental line framing (\n / \r\n)                     |
|  - argument count, TTL, and key/value size validation       |
+-----------------------------+-------------------------------+
                              |
                              v
+-------------------------------------------------------------+
|                           KVStore                           |
|  - single-mutex mode (1 shard) or sharded mode (N shards)   |
|  - per shard: unordered_map + doubly linked LRU + ttl_keys  |
|  - background thread: active TTL expiry, everysec fsync,    |
|    and WAL compaction                                       |
+-----------------------------+-------------------------------+
                              |
                              v
+-------------------------------------------------------------+
|                       Write-Ahead Log                       |
|  - binary records with length + CRC32 checksum              |
|  - startup replay with torn-tail truncation                 |
|  - atomic temp-file compaction                              |
+-------------------------------------------------------------+
```

---

## Data Flow

### SET (`SET key value [EX seconds]`)
1. `TcpServer` reads bytes from the client socket into a per-connection buffer and extracts a complete `\n`-terminated line.
2. `process_command` parses tokens and validates argument count, key/value size limits, and optional `EX` integer.
3. `KVStore::set` hashes `key` to its target shard (`shard 0` in `single` mode, `hash(key) % num_shards` in `sharded` mode) and acquires `shard.mu`.
4. If WAL is enabled:
   - If inserting a new key would exceed shard capacity, the shard's LRU tail key is identified and a `DEL` record for that victim is appended to the WAL.
   - A `SET` record (with absolute `expire_at_ms`) is appended to the WAL under `wal_mutex`.
5. `LruCache::put` updates or inserts the node at the head of the doubly linked list (evicting the tail if full), and `ttl_keys` is updated.
6. `shard.mu` is released and `+OK\n` is sent to the client.

### GET (`GET key`)
1. `TcpServer` frames the line and calls `process_command`.
2. `KVStore::get` acquires `shard.mu` for the key's shard.
3. `LruCache::get` looks up `key` in `index_` (O(1)) and moves the node to the list head.
4. If the node is missing, `misses` is incremented and `$-1\n` is returned.
5. If `expire_at_ms != -1 && expire_at_ms <= now_ms` (lazy expiry), the node is removed from the cache and `ttl_keys`, `expired_keys` and `misses` are incremented, and `$-1\n` is returned.
6. Otherwise `hits` is incremented and `$<len>\n<value>\n` is returned.

---

## LRU Design

`LruCache` combines:
- `std::unordered_map<std::string, LruNode*> index_` for O(1) average key lookup.
- An intrusive-style doubly linked list of heap-allocated `LruNode` structs (`head_` = most recently used, `tail_` = least recently used).

Because `LruNode*` pointers remain stable when nodes are moved, `get`, `put`, `remove`, and tail eviction are all O(1) average time without iterator invalidation.

---

## WAL Format, Fsync Policies, Recovery & Compaction

### Binary Record Format
```
+----------+----------+--------+--------------+----------+----------+-------+---------+
| len (4B) | crc32(4B)| op (1B)| expire_ms(8B)| klen(4B) | vlen(4B) | key   | value   |
+----------+----------+--------+--------------+----------+----------+-------+---------+
```
- `len`: little-endian `uint32_t` byte length of `[crc32 .. value]`.
- `crc32`: IEEE 802.3 CRC32 over `[op .. value]`.
- `op`: `1 = SET`, `2 = DEL`.
- `expire_ms`: `int64_t` epoch milliseconds (`-1` if no TTL).
- `klen`, `vlen`: `uint32_t` byte lengths.

### Fsync Policies
- `always`: calls `fsync` on every write before returning `+OK`. Guarantees an acknowledged write is on disk, at the cost of disk-sync latency on every write.
- `everysec`: writes go to the OS page cache immediately; the background thread calls `fsync` once per second. Up to ~1 second of acknowledged writes can be lost on OS crash or power loss.
- `never`: writes go to the OS page cache only; the OS flushes asynchronously. Fastest writes, weakest durability on OS crash or power loss.

### Recovery Steps
1. Open the WAL file and remove any leftover `<wal_path>.tmp` from an interrupted compaction.
2. Read records sequentially and verify each record's `len` and `crc32`.
3. If a truncated record or checksum mismatch is found at the tail (from a crash mid-write), truncate the file back to the last valid offset and stop replay.
4. Apply each valid `SET` (skipping keys whose `expire_ms` is already in the past) or `DEL` directly to the in-memory shards.

### Compaction Steps
When `wal_bytes >= compact_threshold_bytes`:
1. Acquire shard locks `0 .. N-1` in ascending order, then `wal_mutex`.
2. Write all live, non-expired entries to `<wal_path>.tmp` and `fsync` it.
3. Close the old WAL, atomically `rename("<wal_path>.tmp", "<wal_path>")` (and `fsync` the parent directory on POSIX), and reopen `<wal_path>` in append mode.
4. Release `wal_mutex` and shard locks.

---

## Locking Design

- **Single-mutex mode (`lock_mode=single`)**: 1 shard with 1 `std::mutex` protects the entire store.
- **Sharded mode (`lock_mode=sharded`)**: keys are partitioned across `num_shards` independent shards (`std::hash<std::string>{}(key) % num_shards`), each with its own `std::mutex`, `LruCache`, and `ttl_keys`.
- **Global lock order**: `shard[0] -> shard[1] -> ... -> shard[N-1] -> wal_mutex`. All multi-shard operations (`KEYS`, `STATS`, compaction) and WAL writes follow this order to prevent deadlocks.
- Global metrics (`hits`, `misses`, `evictions`, `expired_keys`) use `std::atomic<uint64_t>`.

---

## Command Reference

| Command | Arguments | Response |
|---|---|---|
| `PING` | none | `+PONG` |
| `SET` | `key value` | `+OK` |
| `SET` | `key value EX seconds` | `+OK` |
| `GET` | `key` | `$<len>\n<value>` or `$-1` |
| `DEL` | `key` | `:1` (deleted) or `:0` |
| `EXISTS` | `key` | `:1` (exists) or `:0` |
| `TTL` | `key` | `:<seconds>`, `:-1` (no TTL), or `:-2` (missing) |
| `KEYS` | `[prefix]` | `*<count>\n<key1>\n...` |
| `STATS` | none | `*7` followed by `keys`, `memory_bytes`, `hits`, `misses`, `evictions`, `expired_keys`, `uptime_sec` |

Errors are returned as `-ERR <message>\n`.

---

## Configuration Options

Options can be set in a `key=value` file (`--config config/kvstore.conf`) or via CLI flags:

| Config Key | CLI Flag | Default | Description |
|---|---|---|---|
| `host` | `--host` | `0.0.0.0` | Bind IPv4 address |
| `port` | `-p, --port` | `6379` | TCP listen port |
| `max_keys` | `--max-keys` | `100000` | Max keys before LRU eviction |
| `lock_mode` | `--lock-mode` | `sharded` | `single` or `sharded` |
| `num_shards` | `--num-shards` | `16` | Number of shards in sharded mode |
| `fsync_policy` | `--fsync` | `everysec` | `always`, `everysec`, or `never` |
| `wal_path` | `--wal` | `kvstore.wal` | WAL file path |
| `wal_enabled` | `--no-wal` | `true` | Enable/disable WAL persistence |
| `compact_threshold_bytes` | `--compact-threshold` | `16777216` | Compaction trigger size in bytes |
| `expiry_interval_ms` | `--expiry-interval` | `100` | Active expiry sweep interval (ms) |
| `max_key_bytes` | — | `1024` | Max key length |
| `max_value_bytes` | — | `1048576` | Max value length |
| `max_clients` | `--max-clients` | `256` | Max concurrent TCP connections |
| `log_level` | `--log-level` | `info` | `debug`, `info`, `warn`, or `error` |

---

## Build, Run & Test Instructions

### Build & Unit Tests (CMake + Google Test)
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### Run Server
```bash
./build/kvstore --config config/kvstore.conf
```

### Integration, Crash-Recovery & Stress Tests
```bash
bash scripts/run_all_tests.sh
```

### AddressSanitizer, UBSan & ThreadSanitizer (Linux)
```bash
bash scripts/run_sanitizers.sh
```

---

## Docker Instructions

Build the image (compiles Release binary and runs unit tests during build):
```bash
docker build -t kvstore .
```

Run the server:
```bash
docker run --rm -p 6379:6379 kvstore
```

Run with a persistent volume for the WAL:
```bash
docker run --rm -p 6379:6379 -v kvstore-data:/data kvstore --wal /data/kvstore.wal
```

---

## Benchmark Method & Results

Benchmarks were run with `bench/benchmark.py` using persistent TCP connections over loopback (`127.0.0.1`), preloading 2000 keys and running 300 operations per client thread.

- **Machine**: Windows 11 (AMD64), Python 3.12.6, GCC 16.2.0 (`-O2`)
- **Command**: `python bench/benchmark.py build/kvstore.exe --ops 300`

### 1. Concurrency & Locking Comparison (`fsync=everysec`)
| Clients | Read/Write | Lock Mode | Throughput (ops/s) | p50 (ms) | p95 (ms) |
|---|---|---|---|---|---|
| 1 | 90/10 | single | 2476.8 | 0.241 | 0.352 |
| 4 | 90/10 | single | 2397.0 | 0.295 | 0.594 |
| 16 | 90/10 | single | 5273.5 | 1.134 | 5.184 |
| 64 | 90/10 | single | 4712.4 | 5.230 | 19.552 |
| 1 | 90/10 | sharded | 822.4 | 0.251 | 0.431 |
| 4 | 90/10 | sharded | 1675.1 | 0.282 | 0.549 |
| 16 | 90/10 | sharded | 2096.8 | 1.067 | 5.730 |
| 64 | 90/10 | sharded | 4017.6 | 5.145 | 21.915 |
| 1 | 50/50 | single | 2448.2 | 0.230 | 0.419 |
| 4 | 50/50 | single | 6286.3 | 0.292 | 0.757 |
| 16 | 50/50 | single | 7712.1 | 0.355 | 2.355 |
| 64 | 50/50 | single | 3394.6 | 4.604 | 19.515 |
| 1 | 50/50 | sharded | 1865.8 | 0.239 | 0.401 |
| 4 | 50/50 | sharded | 3413.7 | 0.243 | 0.523 |
| 16 | 50/50 | sharded | 3920.3 | 1.077 | 4.823 |
| 64 | 50/50 | sharded | 4049.3 | 5.336 | 20.136 |

Observation: on this Windows loopback setup with a Python client (subject to the Python GIL and TCP round-trip overhead) and a shared `wal_mutex` for writes, sharded locking did not outperform single-mutex locking at 1–16 clients, and only showed a modest throughput advantage at 64 clients on the 50/50 workload (4049.3 vs 3394.6 ops/s).

### 2. Fsync Policy Comparison (16 clients, 50/50 read/write, sharded)
| Fsync Policy | Throughput (ops/s) | p50 (ms) | p95 (ms) |
|---|---|---|---|
| always | 406.4 | 29.770 | 117.171 |
| everysec | 9646.8 | 0.546 | 3.933 |
| never | 5935.4 | 0.803 | 4.011 |

### 3. WAL Recovery Time
| Records | WAL Size (MB) | Recovery Time (ms) |
|---|---|---|
| 10000 | 0.39 | 1134.9 |
| 50000 | 2.03 | 2175.9 |
| 100000 | 4.08 | 5365.0 |

*(Recovery time measured end-to-end from process launch until the TCP port accepts connections.)*

---

## Time & Space Complexity

Let $K$ be the number of stored keys and $S$ be the number of shards:
- `GET`: O(1) average time, O(1) extra space.
- `SET` (with optional LRU eviction): O(1) average time, O(1) extra space.
- `DEL`: O(1) average time, O(1) extra space.
- `EXISTS`: O(1) average time, O(1) extra space.
- `TTL`: O(1) average time, O(1) extra space.
- `KEYS prefix`: O(K) time, O(K) worst-case space for matching keys.
- `STATS`: O(S) time to sum per-shard sizes and memory, O(1) extra space.
- Overall memory: O(K) for the hash map, doubly linked list nodes, and TTL map.

---

## Known Limitations & Future Improvements

### Known Limitations
- **Values cannot contain spaces**: The line-based text protocol splits tokens on ASCII spaces, so keys and values must be whitespace-free.
- **Compaction pauses clients while it runs**: `compact_wal` holds all shard locks `0 .. N-1` and `wal_mutex` while writing the compacted file.
- **Sharded mode uses approximate LRU**: `max_keys` is divided evenly across shards, so a hot shard may evict keys even if other shards are underutilized.
- **Thread-per-client model**: Simple and avoids head-of-line blocking for persistent connections, but scales less efficiently than `epoll`/`kqueue` at thousands of idle connections.

### Future Improvements
- Non-blocking compaction via log rotation or copy-on-write snapshot.
- Length-prefixed (RESP-style) framing so values can contain spaces and arbitrary binary data.
- `epoll`-based event loop with a bounded worker pool for higher connection counts.
