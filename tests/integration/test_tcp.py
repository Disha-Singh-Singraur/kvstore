import os
import socket
import subprocess
import sys
import tempfile
import time


def find_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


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


def send_cmd(sock: socket.socket, buf: bytearray, cmd: str) -> str:
    sock.sendall((cmd + "\n").encode("utf-8"))
    return recv_line(sock, buf)


def main() -> int:
    if len(sys.argv) < 2:
        print("Usage: test_tcp.py <path-to-kvstore-binary>")
        return 2

    binary = sys.argv[1]
    port = find_free_port()

    with tempfile.TemporaryDirectory() as tmpdir:
        wal_path = os.path.join(tmpdir, "test.wal")
        proc = subprocess.Popen(
            [binary, "--host", "127.0.0.1", "--port", str(port), "--wal", wal_path, "--max-keys", "3"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            # Wait for server to listen
            sock = None
            for _ in range(50):
                try:
                    sock = socket.create_connection(("127.0.0.1", port), timeout=1.0)
                    break
                except OSError:
                    time.sleep(0.05)
            assert sock is not None, "Server failed to start"

            buf = bytearray()
            assert send_cmd(sock, buf, "PING") == "+PONG"
            assert send_cmd(sock, buf, "SET a 1") == "+OK"
            assert send_cmd(sock, buf, "GET a") == "$1"
            assert recv_line(sock, buf) == "1"
            assert send_cmd(sock, buf, "EXISTS a") == ":1"
            assert send_cmd(sock, buf, "TTL a") == ":-1"

            # Pipelined commands in one packet
            sock.sendall(b"SET b 2 EX 5\nGET b\nDEL a\n")
            assert recv_line(sock, buf) == "+OK"
            assert recv_line(sock, buf) == "$1"
            assert recv_line(sock, buf) == "2"
            assert recv_line(sock, buf) == ":1"

            # Partial byte-by-byte send
            for ch in b"GET nonexistent\n":
                sock.sendall(bytes([ch]))
                time.sleep(0.002)
            assert recv_line(sock, buf) == "$-1"

            # Bad input
            assert send_cmd(sock, buf, "UNKNOWN x").startswith("-ERR")
            assert send_cmd(sock, buf, "SET onlyone").startswith("-ERR")

            # Sudden client disconnect should not crash server
            sock.close()

            # Reconnect and check STATS
            sock2 = socket.create_connection(("127.0.0.1", port), timeout=2.0)
            buf2 = bytearray()
            assert send_cmd(sock2, buf2, "STATS") == "*7"
            for _ in range(7):
                recv_line(sock2, buf2)
            sock2.close()
            print("TCP integration test passed")
        finally:
            proc.terminate()
            proc.wait(timeout=5)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
