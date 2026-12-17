#pragma once

#include "kvstore/config.hpp"
#include "kvstore/store.hpp"

#include <cstddef>
#include <string>

namespace kvstore {

// Processes a single command line (without trailing newline) and returns the
// formatted response, or an empty string if the line was blank.
std::string process_command(const std::string& line, KVStore& store, const Config& cfg);

// Extracts one complete line from `buf` if available.
// If a line exceeds `max_line_bytes`, discards it and sets `line_too_long = true`
// once the terminating '\n' is seen (or while draining).
bool extract_line(std::string& buf,
                  std::size_t max_line_bytes,
                  bool& discarding_long_line,
                  std::string& out_line,
                  bool& line_too_long);

}  // namespace kvstore
