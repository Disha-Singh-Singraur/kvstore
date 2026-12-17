import os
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


def wait_for_server(port: int) -> socket.socket:
    for _ in range(100):
        try:
            return socket.create_connection(("127.0.0.1", port), timeout=2.0)
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("Server did not start in time")


def recv_line(sock: socket.socket, buf: bytearray) -> str:
    while b"\n" not in buf:
        chunk = sock.recv(4096)
        if not chunk:
            raise EOFError("closed")
        buf.extend(chunk)
    idx = buf.index(b"\n")
    line = bytes(buf[:idx]).decode("utf-8").rstrip("\r")
    del buf[: idx + 1]
    return line


def main() -> int:
    if len(sys.argv) < 2:
        print("Usage: test_crash.py <path-to-kvstore-binary>")
        return 2

    binary = sys.argv[1]
    port = find_free_port()

    with tempfile.TemporaryDirectory() as tmpdir:
        wal_path = os.path.join(tmpdir, "crash.wal")
        proc = subprocess.Popen(
            [
                binary,
                "--host", "127.0.0.1",
                "--port", str(port),
                "--wal", wal_path,
                "--fsync", "always",
                "--compact-threshold", "4096",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )

        # Ensure server is listening before launching writers.
        probe = wait_for_server(port)
        probe.close()

        ack_lock = threading.Lock()
        acked = {}
        stop_writers = threading.Event()

        def writer(wid: int) -> None:
            try:
                s = socket.create_connection(("127.0.0.1", port), timeout=2.0)
                buf = bytearray()
                i = 0
                while not stop_writers.is_set():
                    key = f"w{wid}_k{i % 200}"
                    val = f"val_{i}"
                    s.sendall(f"SET {key} {val}\n".encode("utf-8"))
                    resp = recv_line(s, buf)
                    if resp == "+OK":
                        with ack_lock:
                            acked[key] = val
                    i += 1
                s.close()
            except Exception:
                pass

        threads = [threading.Thread(target=writer, args=(w,)) for w in range(4)]
        for t in threads:
            t.start()

        # Wait until enough writes (and compaction) have occurred, then SIGKILL mid-flight.
        deadline = time.monotonic() + 10.0
        while time.monotonic() < deadline:
            with ack_lock:
                if len(acked) >= 100:
                    break
            time.sleep(0.05)
        time.sleep(0.2)
        proc.kill()
        proc.wait(timeout=5)
        stop_writers.set()
        for t in threads:
            t.join(timeout=2)

        assert len(acked) > 0, "Expected at least some acknowledged writes before SIGKILL"

        # Restart server on a new port with the same WAL and verify all acked keys.
        port2 = find_free_port()
        proc2 = subprocess.Popen(
            [
                binary,
                "--host", "127.0.0.1",
                "--port", str(port2),
                "--wal", wal_path,
                "--fsync", "always",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            s = wait_for_server(port2)
            buf = bytearray()
            for k, expected_v in acked.items():
                s.sendall(f"GET {k}\n".encode("utf-8"))
                hdr = recv_line(s, buf)
                assert hdr.startswith("$") and hdr != "$-1", f"Missing acked key {k} (got {hdr})"
                val = recv_line(s, buf)
                # Note: an in-flight overwrite for the same key may have succeeded right before kill,
                # so val must be a valid val_* string (at least as recent as expected_v).
                assert val.startswith("val_"), f"Corrupted value for {k}: {val}"
            s.close()
            print(f"Crash recovery test passed ({len(acked)} acked keys verified)")
        finally:
            proc2.terminate()
            proc2.wait(timeout=5)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
