#!/usr/bin/env python3
"""Multiplayer test: a real server and several clients on this computer.

    python tools/pc_port/mp_test.py BUILD_DIR

Needs hgmp_server and phg_mp_testclient (the game's own client code) in
BUILD_DIR. No game data involved.
"""
import hashlib
import hmac
import os
import pathlib
import queue
import socket
import struct
import subprocess
import sys
import threading

BUILD = pathlib.Path(sys.argv[1]).resolve()
RUNNER = os.environ.get("MP_TEST_RUNNER", "").split()   # e.g. wine
WAIT = 30   # more than MP_TIMEOUT_MS


def program(name):
    for ext in ("", ".exe"):
        if (BUILD / (name + ext)).is_file():
            return RUNNER + [str(BUILD / (name + ext))]
    sys.exit(f"{name} not found in {BUILD}: build it first")


class Process:
    def __init__(self, args, env=None):
        self.p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  text=True, env={**os.environ, **(env or {})})
        self.lines = queue.Queue()
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.p.stdout:
            self.lines.put(line.strip())

    def expect(self, text):
        try:
            line = self.lines.get(timeout=WAIT)
        except queue.Empty:
            line = "(nothing)"
        assert text in line, f"expected '{text}', got '{line}'"
        print(f"ok   {line}")

    def quit(self):
        self.p.stdin.close()
        self.p.wait(WAIT)


def main():
    with socket.socket() as s:   # a free port
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    address = f"127.0.0.1:{port}"

    def client(name, password="secret", version="A", at=address):
        return Process(program("phg_mp_testclient") + [at, password, name], {"PHG_TEST_MP_VERSION": version})

    for password in ("secret", "x" * 63):
        got = subprocess.run(program("phg_mp_testclient") + ["--proof", password], capture_output=True, text=True).stdout
        assert got.strip() == hmac.new(password.encode(), bytes(32), hashlib.sha256).hexdigest(), got
    print("ok   password proof is HMAC-SHA256")

    client("Early").expect("DISCONNECTED 0 No answer from the server.")
    client("Lost", at="[::1").expect("DISCONNECTED 0 The server address is not valid.")

    server = Process(program("hgmp_server") + ["--port", str(port), "--password", "secret"])
    procs = [server]
    try:
        server.expect("Server ready")

        def welcome(c, text):
            procs.append(c)
            c.expect(text)
            server.expect("Player joined: ")
            return c

        red = welcome(client("Red"), "CONNECTED 0 Red")
        blue = welcome(client("Blue"), "CONNECTED 1 Blue")
        red.expect("JOINED 1 Blue")

        client("Eve", password="Secret").expect("DISCONNECTED 0 Wrong password.")
        server.expect("wrong password")
        client("Old", version="B").expect("DISCONNECTED 0 Different game versions. Yours: B. Other players: A")
        server.expect("game version B")

        third = welcome(client("Red"), "CONNECTED 2 Red 2")   # same name
        red.expect("JOINED 2 Red 2")
        fourth = welcome(client("Gold", at=f"localhost:{port}"), "CONNECTED 3 Gold")
        client("Five").expect("DISCONNECTED 0 The server is full.")
        server.expect("the server is full")

        blue.expect("JOINED 2 Red 2")
        blue.expect("JOINED 3 Gold")
        blue.quit()
        server.expect("Player left: Blue")
        red.expect("JOINED 3 Gold")
        red.expect("LEFT 1 Blue")
        third.p.kill()                                         # crash of a game
        server.expect("Player left: Red 2")
        red.expect("LEFT 2 Red 2")

        # Whatever a stranger sends, the server goes on.
        for junk in (b"GET / HTTP/1.1\r\n\r\n", b"\0\0", struct.pack("<HB", 1024, 2) + b"\xff" * 1023,
                     struct.pack("<HB", 5, 2) + b"HGMP", struct.pack("<HB6s", 7, 2, b"HGMP\x63\0")):
            with socket.create_connection(("127.0.0.1", port), WAIT) as s:
                s.settimeout(WAIT)
                s.sendall(junk)
                try:
                    while s.recv(4096):
                        pass
                except ConnectionError:
                    pass
        server.expect("too old or too new")
        # A slow login: bytes one at a time, still valid.
        with socket.create_connection(("127.0.0.1", port), WAIT) as s:
            f = s.makefile("rb")
            size, kind = struct.unpack("<HB", f.read(3))
            hello = f.read(size - 1)
            assert kind == 1 and hello[:4] == b"HGMP"
            body = hello[:6] + hmac.new(b"secret", hello[6:], hashlib.sha256).digest() + b"\x01A\x04Slow"
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            for b in struct.pack("<HB", len(body) + 1, 2) + body:
                s.sendall(bytes([b]))
            assert struct.unpack("<HB", f.read(3))[1] == 3
            server.expect("Player joined: Slow")
            red.expect("JOINED 1 Slow")
            # It then stays silent (computer asleep, network gone): dropped
            # after MP_TIMEOUT_MS, while the real players stay.
            server.expect("Player left: Slow (connection lost)")
            red.expect("LEFT 1 Slow")
            f.close()

        fourth.quit()
        server.expect("Player left: Gold")
        red.expect("LEFT 3 Gold")
        red.quit()
        server.expect("Player left: Red")
        # Everybody left: another version may now use the server.
        newer = welcome(client("Red", version="B"), "CONNECTED 0 Red")
        server.p.kill()
        newer.expect("DISCONNECTED 0 Connection lost.")
    finally:
        for p in procs:
            p.p.kill()
    print("mp_test: all passed")


if __name__ == "__main__":
    main()
