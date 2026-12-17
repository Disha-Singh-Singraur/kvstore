#!/usr/bin/env bash
set -euo pipefail

echo "=== Building and running AddressSanitizer + UBSan ==="
cmake -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
cmake --build build-asan -j"$(nproc)"
ctest --test-dir build-asan --output-on-failure
python3 tests/integration/test_tcp.py build-asan/kvstore
python3 tests/integration/test_crash.py build-asan/kvstore
python3 tests/integration/test_stress.py build-asan/kvstore

echo "=== Building and running ThreadSanitizer ==="
cmake -B build-tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_CXX_FLAGS="-fsanitize=thread -fno-omit-frame-pointer"
cmake --build build-tsan -j"$(nproc)"
ctest --test-dir build-tsan --output-on-failure
python3 tests/integration/test_stress.py build-tsan/kvstore

echo "All sanitizer checks passed."
