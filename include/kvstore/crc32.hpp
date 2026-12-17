#pragma once

#include <cstddef>
#include <cstdint>

namespace kvstore {

uint32_t crc32(const void* data, std::size_t len);

}  // namespace kvstore
