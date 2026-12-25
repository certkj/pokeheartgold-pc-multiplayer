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
import time

BUILD = pathlib.Path(sys.argv[1]).resolve()
RUNNER = os.environ.get("MP_TEST_RUNNER", "").split()   # e.g. wine
WAIT = 30   # more than MP_TIMEOUT_MS
PROTOCOL = 3         # MP_PROTOCOL
POSITION_SIZE = 21   # mp_put_position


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
        # Positions: relayed to the others, and the last one to who comes later.
        raw = []
        def raw_join(name):
            s = socket.create_connection(("127.0.0.1", port), WAIT)
            f = s.makefile("rb")
            def read(kind):
                while True:
                    size, got = struct.unpack("<HB", f.read(3))
                    data = f.read(size - 1)
                    if got == kind:
                        return data
            body = b"HGMP" + struct.pack("<H", PROTOCOL)
            body += hmac.new(b"secret", read(1)[6:], hashlib.sha256).digest()
            body += b"\x01A" + bytes([len(name)]) + name
            s.sendall(struct.pack("<HB", len(body) + 1, 2) + body)
            raw.append(s)
            my_id = read(3)[0]
            server.expect("Player joined: " + name.decode())
            red.expect("JOINED")
            return s, read, my_id

        first, first_read, first_id = raw_join(b"One")
        position = bytes(range(1, POSITION_SIZE + 1))
        first.sendall(struct.pack("<HB", POSITION_SIZE + 1, 8) + position)
        time.sleep(0.5)
        second, second_read, second_id = raw_join(b"Two")
        assert second_read(8) == bytes([first_id]) + position
        second.sendall(struct.pack("<HB", POSITION_SIZE + 1, 8) + position[::-1])
        assert first_read(8)[0] == second_id
        # LINK: only to the players chosen, with who sent it.
        def link(s, targets, data):
            s.sendall(struct.pack("<HBB", len(data) + 2, 9, targets) + data)
        link(first, 0xFF & ~(1 << second_id), b"not for you")
        link(first, 1 << second_id, b"x" * 512)
        assert second_read(9) == bytes([first_id]) + b"x" * 512
        for i in range(200):
            link(second, 1 << first_id, bytes([i]))
        assert [first_read(9)[1] for i in range(200)] == list(range(200))
        link(second, 1 << second_id, b"to myself")
        print("ok   link messages")
        first.sendall(struct.pack("<HB", 5, 8) + b"abcd")   # too short
        server.expect("Player left: One (invalid data)")
        red.expect("LEFT")
        second.shutdown(socket.SHUT_RDWR)
        server.expect("Player left: Two")
        red.expect("LEFT")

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
