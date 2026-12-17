import argparse
import os
import platform
import random
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time


def find_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def wait_for_server(port: int) -> None:
    for _ in range(100):
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=1.0):
                return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("Server failed to start")


def recv_line(sock: socket.socket, buf: bytearray) -> str:
    while b"\n" not in buf:
        chunk = sock.recv(4096)
        if not chunk:
            raise EOFError("connection closed")
        buf.extend(chunk)
    idx = buf.index(b"\n")
    line = bytes(buf[:idx]).decode("utf-8").rstrip("\r")
    del buf[: idx + 1]
    return line


def preload_keys(port: int, num_keys: int) -> None:
    s = socket.create_connection(("127.0.0.1", port), timeout=10.0)
    buf = bytearray()
    batch = []
    for i in range(num_keys):
        batch.append(f"SET key_{i} val_{i}\n".encode("utf-8"))
        if len(batch) == 200 or i == num_keys - 1:
            s.sendall(b"".join(batch))
            for _ in range(len(batch)):
                recv_line(s, buf)
            batch.clear()
    s.close()


def run_workload(
    binary: str,
    clients: int,
    read_pct: int,
    lock_mode: str,
    fsync_policy: str,
    ops_per_client: int,
    keyspace: int = 2000,
) -> dict:
    port = find_free_port()
    with tempfile.TemporaryDirectory() as tmpdir:
        wal_path = os.path.join(tmpdir, "bench.wal")
        proc = subprocess.Popen(
            [
                binary,
                "--host", "127.0.0.1",
                "--port", str(port),
                "--lock-mode", lock_mode,
                "--num-shards", "16",
                "--fsync", fsync_policy,
                "--wal", wal_path,
                "--max-keys", "100000",
                "--compact-threshold", "134217728",
                "--log-level", "error",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            wait_for_server(port)
            preload_keys(port, keyspace)

            latencies_us = [[] for _ in range(clients)]
            barrier = threading.Barrier(clients)

            def worker(cid: int) -> None:
                rng = random.Random(1000 + cid)
                s = socket.create_connection(("127.0.0.1", port), timeout=10.0)
                buf = bytearray()
                local_lat = latencies_us[cid]
                barrier.wait()
                for i in range(ops_per_client):
                    k = f"key_{rng.randint(0, keyspace - 1)}"
                    is_read = rng.randint(1, 100) <= read_pct
                    t0 = time.perf_counter_ns()
                    if is_read:
                        s.sendall(f"GET {k}\n".encode("utf-8"))
                        hdr = recv_line(s, buf)
                        if hdr != "$-1":
                            recv_line(s, buf)
                    else:
                        s.sendall(f"SET {k} v_{cid}_{i}\n".encode("utf-8"))
                        recv_line(s, buf)
                    t1 = time.perf_counter_ns()
                    local_lat.append((t1 - t0) / 1000.0)
                s.close()

            threads = [threading.Thread(target=worker, args=(c,)) for c in range(clients)]
            t_start = time.perf_counter()
            for t in threads:
                t.start()
            for t in threads:
                t.join()
            t_end = time.perf_counter()

            all_lat = []
            for lst in latencies_us:
                all_lat.extend(lst)
            all_lat.sort()
            total_ops = len(all_lat)
            elapsed = t_end - t_start
            p50 = statistics.median(all_lat) / 1000.0
            p95 = all_lat[int(0.95 * (total_ops - 1))] / 1000.0
            return {
                "clients": clients,
                "read_pct": read_pct,
                "lock_mode": lock_mode,
                "fsync": fsync_policy,
                "ops_sec": total_ops / elapsed,
                "p50_ms": p50,
                "p95_ms": p95,
            }
        finally:
            proc.terminate()
            proc.wait(timeout=10)


def measure_recovery(binary: str, num_records: int) -> dict:
    port1 = find_free_port()
    with tempfile.TemporaryDirectory() as tmpdir:
        wal_path = os.path.join(tmpdir, "recover.wal")
        proc1 = subprocess.Popen(
            [
                binary,
                "--host", "127.0.0.1",
                "--port", str(port1),
                "--fsync", "never",
                "--wal", wal_path,
                "--max-keys", str(max(num_records + 1000, 100000)),
                "--compact-threshold", "536870912",
                "--log-level", "error",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            wait_for_server(port1)
            preload_keys(port1, num_records)
        finally:
            proc1.terminate()
            proc1.wait(timeout=10)

        wal_mb = os.path.getsize(wal_path) / (1024 * 1024)
        port2 = find_free_port()
        t0 = time.perf_counter()
        proc2 = subprocess.Popen(
            [
                binary,
                "--host", "127.0.0.1",
                "--port", str(port2),
                "--fsync", "everysec",
                "--wal", wal_path,
                "--max-keys", str(max(num_records + 1000, 100000)),
                "--compact-threshold", "536870912",
                "--log-level", "error",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            wait_for_server(port2)
            t1 = time.perf_counter()
        finally:
            proc2.terminate()
            proc2.wait(timeout=10)

        return {
            "records": num_records,
            "wal_mb": wal_mb,
            "recovery_ms": (t1 - t0) * 1000.0,
        }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", help="Path to kvstore binary")
    parser.add_argument("--ops", type=int, default=500, help="Ops per client")
    args = parser.parse_args()

    print(f"Machine: {platform.system()} {platform.release()} ({platform.machine()}), Python {platform.python_version()}")
    print()

    print("### 1. Concurrency & Locking Comparison (fsync=everysec)")
    print("| Clients | Read/Write | Lock Mode | Throughput (ops/s) | p50 (ms) | p95 (ms) |")
    print("|---|---|---|---|---|---|")
    for ratio in (90, 50):
        for lock_mode in ("single", "sharded"):
            for clients in (1, 4, 16, 64):
                res = run_workload(args.binary, clients, ratio, lock_mode, "everysec", args.ops)
                print(
                    f"| {res['clients']} | {ratio}/{100 - ratio} | {res['lock_mode']} "
                    f"| {res['ops_sec']:.1f} | {res['p50_ms']:.3f} | {res['p95_ms']:.3f} |"
                )

    print()
    print("### 2. Fsync Policy Comparison (16 clients, 50/50 read/write, sharded)")
    print("| Fsync Policy | Throughput (ops/s) | p50 (ms) | p95 (ms) |")
    print("|---|---|---|---|")
    for policy in ("always", "everysec", "never"):
        ops = 100 if policy == "always" else args.ops
        res = run_workload(args.binary, 16, 50, "sharded", policy, ops)
        print(f"| {res['fsync']} | {res['ops_sec']:.1f} | {res['p50_ms']:.3f} | {res['p95_ms']:.3f} |")

    print()
    print("### 3. WAL Recovery Time")
    print("| Records | WAL Size (MB) | Recovery Time (ms) |")
    print("|---|---|---|")
    for count in (10000, 50000, 100000):
        rec = measure_recovery(args.binary, count)
        print(f"| {rec['records']} | {rec['wal_mb']:.2f} | {rec['recovery_ms']:.1f} |")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
