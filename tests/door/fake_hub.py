#!/usr/bin/env python3
"""TEST STUB - not the real hub.

Binds a Unix datagram socket at the given path and prints every message
it receives, prefixed with its arrival time (Unix seconds, ms precision).
Removes a stale socket file left by a previous (killed) hub first, the
same way the real hub will have to on restart.

Usage: python3 tests/door/fake_hub.py /path/to/hub.sock
"""
import os
import socket
import sys
import time


def main():
    if len(sys.argv) != 2:
        print("Usage: fake_hub.py SOCKET_PATH", file=sys.stderr)
        return 1
    path = sys.argv[1]

    try:
        os.unlink(path)
    except FileNotFoundError:
        pass

    sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    sock.bind(path)
    print(f"{time.time():.3f} fake-hub listening on {path}", flush=True)

    while True:
        data = sock.recv(512)
        line = data.decode("ascii", errors="replace").rstrip("\n")
        print(f"{time.time():.3f} {line}", flush=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(0)
