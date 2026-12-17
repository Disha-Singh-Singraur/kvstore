#!/usr/bin/env bash
set -euo pipefail

cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
python3 tests/integration/test_tcp.py build/kvstore
python3 tests/integration/test_crash.py build/kvstore
python3 tests/integration/test_stress.py build/kvstore
echo "All tests passed."
