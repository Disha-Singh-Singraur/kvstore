import os
import random
import socket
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
    raise RuntimeError("Server did not start")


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


def main() -> int:
    if len(sys.argv) < 2:
        print("Usage: test_stress.py <path-to-kvstore-binary>")
        return 2

    binary = sys.argv[1]
    port = find_free_port()
    num_clients = 64
    ops_per_client = 200

    with tempfile.TemporaryDirectory() as tmpdir:
        wal_path = os.path.join(tmpdir, "stress.wal")
        proc = subprocess.Popen(
            [
                binary,
                "--host", "127.0.0.1",
                "--port", str(port),
                "--lock-mode", "sharded",
                "--num-shards", "16",
                "--fsync", "everysec",
                "--wal", wal_path,
                "--max-keys", "5000",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )

        errors = []
        err_lock = threading.Lock()

        try:
            wait_for_server(port)

            def client_fn(cid: int) -> None:
                rng = random.Random(cid)
                try:
                    s = socket.create_connection(("127.0.0.1", port), timeout=5.0)
                    buf = bytearray()
                    for i in range(ops_per_client):
                        k = f"k_{rng.randint(0, 1999)}"
                        r = rng.random()
                        if r < 0.5:
                            s.sendall(f"SET {k} v_{cid}_{i}\n".encode("utf-8"))
                            resp = recv_line(s, buf)
                            assert resp == "+OK", f"unexpected SET resp: {resp}"
                        elif r < 0.85:
                            s.sendall(f"GET {k}\n".encode("utf-8"))
                            hdr = recv_line(s, buf)
                            if hdr != "$-1":
                                assert hdr.startswith("$"), f"unexpected GET hdr: {hdr}"
                                recv_line(s, buf)
                        elif r < 0.95:
                            s.sendall(f"DEL {k}\n".encode("utf-8"))
                            resp = recv_line(s, buf)
                            assert resp in (":0", ":1"), f"unexpected DEL resp: {resp}"
                        else:
                            s.sendall(f"SET {k} ttlv EX 2\n".encode("utf-8"))
                            resp = recv_line(s, buf)
                            assert resp == "+OK", f"unexpected SET EX resp: {resp}"
                    s.close()
                except Exception as exc:
                    with err_lock:
                        errors.append(f"client {cid}: {exc}")

            threads = [threading.Thread(target=client_fn, args=(c,)) for c in range(num_clients)]
            for t in threads:
                t.start()
            for t in threads:
                t.join(timeout=30)

            assert not errors, f"Stress test errors: {errors[:5]}"

            # Verify server still responds cleanly to STATS.
            s = socket.create_connection(("127.0.0.1", port), timeout=2.0)
            buf = bytearray()
            s.sendall(b"STATS\n")
            assert recv_line(s, buf) == "*7"
            for _ in range(7):
                recv_line(s, buf)
            s.close()
            print(f"Stress test passed ({num_clients} clients x {ops_per_client} ops)")
        finally:
            proc.terminate()
            proc.wait(timeout=5)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
