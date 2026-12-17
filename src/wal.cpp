#include "kvstore/wal.hpp"
#include "kvstore/crc32.hpp"
#include "kvstore/logger.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <libgen.h>
#include <unistd.h>
#endif

namespace kvstore {
namespace {

constexpr std::size_t kMinPayloadBytes = 4 + 1 + 8 + 4 + 4;  // crc32 + op + expire + klen + vlen
constexpr std::size_t kMaxRecordBytes = 64 * 1024 * 1024;

void write_u32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void write_i64(uint8_t* dst, int64_t v) {
    auto u = static_cast<uint64_t>(v);
    for (int i = 0; i < 8; ++i) {
        dst[i] = static_cast<uint8_t>((u >> (8 * i)) & 0xFFu);
    }
}

uint32_t read_u32(const uint8_t* src) {
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) |
           (static_cast<uint32_t>(src[3]) << 24);
}

int64_t read_i64(const uint8_t* src) {
    uint64_t u = 0;
    for (int i = 0; i < 8; ++i) {
        u |= static_cast<uint64_t>(src[i]) << (8 * i);
    }
    return static_cast<int64_t>(u);
}

int open_rw_create(const std::string& path) {
#ifdef _WIN32
    return _open(path.c_str(), _O_RDWR | _O_CREAT | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    return ::open(path.c_str(), O_RDWR | O_CREAT, 0644);
#endif
}

int open_trunc_write(const std::string& path) {
#ifdef _WIN32
    return _open(path.c_str(), _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    return ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
#endif
}

int open_append(const std::string& path) {
#ifdef _WIN32
    return _open(path.c_str(), _O_WRONLY | _O_CREAT | _O_APPEND | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    return ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
#endif
}

void close_fd(int fd) {
    if (fd < 0) return;
#ifdef _WIN32
    _close(fd);
#else
    ::close(fd);
#endif
}

bool write_all_fd(int fd, const uint8_t* data, std::size_t len) {
    std::size_t written = 0;
    while (written < len) {
#ifdef _WIN32
        int n = _write(fd, data + written, static_cast<unsigned int>(len - written));
        if (n <= 0) return false;
#else
        ssize_t n = ::write(fd, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
#endif
        written += static_cast<std::size_t>(n);
    }
    return true;
}

int read_exact_fd(int fd, uint8_t* dst, std::size_t len) {
    // Returns 1 on full read, 0 on clean EOF at offset 0, -1 on partial read or error.
    std::size_t total = 0;
    while (total < len) {
#ifdef _WIN32
        int n = _read(fd, dst + total, static_cast<unsigned int>(len - total));
        if (n < 0) return -1;
        if (n == 0) return total == 0 ? 0 : -1;
#else
        ssize_t n = ::read(fd, dst + total, len - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return total == 0 ? 0 : -1;
#endif
        total += static_cast<std::size_t>(n);
    }
    return 1;
}

bool fsync_fd(int fd) {
#ifdef _WIN32
    return _commit(fd) == 0;
#else
    return ::fsync(fd) == 0;
#endif
}

bool truncate_fd(int fd, int64_t size) {
#ifdef _WIN32
    return _chsize_s(fd, size) == 0;
#else
    return ::ftruncate(fd, static_cast<off_t>(size)) == 0;
#endif
}

int64_t seek_set_fd(int fd, int64_t offset) {
#ifdef _WIN32
    return _lseeki64(fd, offset, SEEK_SET);
#else
    return static_cast<int64_t>(::lseek(fd, static_cast<off_t>(offset), SEEK_SET));
#endif
}

int64_t seek_end_fd(int fd) {
#ifdef _WIN32
    return _lseeki64(fd, 0, SEEK_END);
#else
    return static_cast<int64_t>(::lseek(fd, 0, SEEK_END));
#endif
}

bool atomic_replace(const std::string& tmp_path, const std::string& dst_path) {
#ifdef _WIN32
    return MoveFileExA(tmp_path.c_str(), dst_path.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    if (std::rename(tmp_path.c_str(), dst_path.c_str()) != 0) {
        return false;
    }
    std::string dir_copy = dst_path;
    std::string parent = ".";
    std::size_t slash = dir_copy.find_last_of('/');
    if (slash != std::string::npos) {
        parent = (slash == 0) ? "/" : dir_copy.substr(0, slash);
    }
    int dfd = ::open(parent.c_str(), O_RDONLY);
    if (dfd >= 0) {
        ::fsync(dfd);
        ::close(dfd);
    }
    return true;
#endif
}

}  // namespace

Wal::~Wal() {
    close();
}

bool Wal::open(const std::string& path, FsyncPolicy policy, std::string& err) {
    std::lock_guard<std::mutex> lock(mu_);
    if (fd_ >= 0) {
        close_fd(fd_);
        fd_ = -1;
    }

    path_ = path;
    policy_ = policy;

    std::string tmp_path = path_ + ".tmp";
    std::remove(tmp_path.c_str());

    fd_ = open_rw_create(path_);
    if (fd_ < 0) {
        err = "failed to open WAL file: " + path_;
        return false;
    }

    int64_t sz = seek_end_fd(fd_);
    if (sz < 0) {
        err = "failed to seek WAL file";
        close_fd(fd_);
        fd_ = -1;
        return false;
    }
    file_size_.store(static_cast<std::size_t>(sz), std::memory_order_relaxed);
    return true;
}

void Wal::close() {
    std::lock_guard<std::mutex> lock(mu_);
    if (fd_ >= 0) {
        if (policy_ != FsyncPolicy::Never) {
            fsync_fd(fd_);
        }
        close_fd(fd_);
        fd_ = -1;
    }
}

std::vector<uint8_t> Wal::encode_record(WalOp op,
                                        const std::string& key,
                                        const std::string& value,
                                        int64_t expire_ms) {
    uint32_t klen = static_cast<uint32_t>(key.size());
    uint32_t vlen = static_cast<uint32_t>(value.size());
    uint32_t payload_len = static_cast<uint32_t>(kMinPayloadBytes + klen + vlen);

    std::vector<uint8_t> buf(4 + payload_len);
    write_u32(buf.data(), payload_len);

    uint8_t* body = buf.data() + 8;
    body[0] = static_cast<uint8_t>(op);
    write_i64(body + 1, expire_ms);
    write_u32(body + 9, klen);
    write_u32(body + 13, vlen);
    if (klen > 0) {
        std::memcpy(body + 17, key.data(), klen);
    }
    if (vlen > 0) {
        std::memcpy(body + 17 + klen, value.data(), vlen);
    }

    uint32_t sum = crc32(body, payload_len - 4);
    write_u32(buf.data() + 4, sum);
    return buf;
}

bool Wal::replay(const ReplayCallback& cb, std::string& err) {
    std::lock_guard<std::mutex> lock(mu_);
    if (fd_ < 0) {
        err = "WAL not open";
        return false;
    }

    if (seek_set_fd(fd_, 0) < 0) {
        err = "failed to seek WAL to start";
        return false;
    }

    int64_t last_valid_offset = 0;
    std::size_t records_replayed = 0;

    while (true) {
        uint8_t len_buf[4];
        int r = read_exact_fd(fd_, len_buf, 4);
        if (r == 0) {
            break;
        }
        if (r < 0) {
            Logger::instance().warn("truncated WAL length at offset " + std::to_string(last_valid_offset) + ", truncating tail");
            truncate_fd(fd_, last_valid_offset);
            break;
        }

        uint32_t payload_len = read_u32(len_buf);
        if (payload_len < kMinPayloadBytes || payload_len > kMaxRecordBytes) {
            Logger::instance().warn("invalid WAL record length at offset " + std::to_string(last_valid_offset) + ", truncating tail");
            truncate_fd(fd_, last_valid_offset);
            break;
        }

        std::vector<uint8_t> payload(payload_len);
        int pr = read_exact_fd(fd_, payload.data(), payload_len);
        if (pr <= 0) {
            Logger::instance().warn("incomplete WAL record at offset " + std::to_string(last_valid_offset) + ", truncating tail");
            truncate_fd(fd_, last_valid_offset);
            break;
        }

        uint32_t expected_crc = read_u32(payload.data());
        const uint8_t* body = payload.data() + 4;
        uint32_t actual_crc = crc32(body, payload_len - 4);
        if (expected_crc != actual_crc) {
            Logger::instance().warn("WAL checksum mismatch at offset " + std::to_string(last_valid_offset) + ", truncating tail");
            truncate_fd(fd_, last_valid_offset);
            break;
        }

        uint8_t op_raw = body[0];
        int64_t expire_ms = read_i64(body + 1);
        uint32_t klen = read_u32(body + 9);
        uint32_t vlen = read_u32(body + 13);
        if (kMinPayloadBytes + klen + vlen != payload_len ||
            (op_raw != static_cast<uint8_t>(WalOp::Set) && op_raw != static_cast<uint8_t>(WalOp::Del))) {
            Logger::instance().warn("malformed WAL record at offset " + std::to_string(last_valid_offset) + ", truncating tail");
            truncate_fd(fd_, last_valid_offset);
            break;
        }

        std::string key(reinterpret_cast<const char*>(body + 17), klen);
        std::string value(reinterpret_cast<const char*>(body + 17 + klen), vlen);
        cb(static_cast<WalOp>(op_raw), key, value, expire_ms);

        last_valid_offset += 4 + static_cast<int64_t>(payload_len);
        ++records_replayed;
    }

    seek_end_fd(fd_);
    file_size_.store(static_cast<std::size_t>(last_valid_offset), std::memory_order_relaxed);
    Logger::instance().info("WAL replay complete: " + std::to_string(records_replayed) + " records");
    return true;
}

bool Wal::append_record(WalOp op, const std::string& key, const std::string& value, int64_t expire_ms) {
    std::vector<uint8_t> rec = encode_record(op, key, value, expire_ms);

    std::lock_guard<std::mutex> lock(mu_);
    if (fd_ < 0) {
        return false;
    }
    if (!write_all_fd(fd_, rec.data(), rec.size())) {
        return false;
    }
    if (policy_ == FsyncPolicy::Always && !fsync_fd(fd_)) {
        return false;
    }
    file_size_.fetch_add(rec.size(), std::memory_order_relaxed);
    return true;
}

bool Wal::append_set(const std::string& key, const std::string& value, int64_t expire_ms) {
    return append_record(WalOp::Set, key, value, expire_ms);
}

bool Wal::append_del(const std::string& key) {
    return append_record(WalOp::Del, key, "", -1);
}

bool Wal::sync() {
    std::lock_guard<std::mutex> lock(mu_);
    if (fd_ < 0) {
        return true;
    }
    return fsync_fd(fd_);
}

bool Wal::compact(const std::vector<WalEntry>& live_entries) {
    std::lock_guard<std::mutex> lock(mu_);
    if (fd_ < 0) {
        return false;
    }

    std::string tmp_path = path_ + ".tmp";
    int tmp_fd = open_trunc_write(tmp_path);
    if (tmp_fd < 0) {
        Logger::instance().error("failed to open compaction temp file: " + tmp_path);
        return false;
    }

    std::size_t new_size = 0;
    for (const auto& entry : live_entries) {
        std::vector<uint8_t> rec = encode_record(WalOp::Set, entry.key, entry.value, entry.expire_ms);
        if (!write_all_fd(tmp_fd, rec.data(), rec.size())) {
            close_fd(tmp_fd);
            std::remove(tmp_path.c_str());
            return false;
        }
        new_size += rec.size();
    }

    if (!fsync_fd(tmp_fd)) {
        close_fd(tmp_fd);
        std::remove(tmp_path.c_str());
        return false;
    }
    close_fd(tmp_fd);

    close_fd(fd_);
    fd_ = -1;

    if (!atomic_replace(tmp_path, path_)) {
        Logger::instance().error("failed to replace WAL during compaction");
        fd_ = open_append(path_);
        return false;
    }

    fd_ = open_append(path_);
    if (fd_ < 0) {
        Logger::instance().error("failed to reopen compacted WAL");
        return false;
    }

    file_size_.store(new_size, std::memory_order_relaxed);
    Logger::instance().info("WAL compacted to " + std::to_string(new_size) + " bytes (" +
                            std::to_string(live_entries.size()) + " live keys)");
    return true;
}

}  // namespace kvstore
