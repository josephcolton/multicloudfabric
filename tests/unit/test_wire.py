# SPDX-License-Identifier: GPL-3.0-or-later
"""Sends frames through a real mcf-wire process, without any VMs."""
import random
import socket
import struct
import subprocess
import sys
import threading
import time


def pack(frame):
    return struct.pack(">I", len(frame)) + frame


def read_exact(s, n):
    data = bytearray()
    while len(data) < n:
        part = s.recv(n - len(data))
        assert part, "connection closed early"
        data += part
    return bytes(data)


def read_frame(s):
    return read_exact(s, struct.unpack(">I", read_exact(s, 4))[0])


def wait_line(p, text):
    line = p.stdout.readline().strip()
    assert line == text, f"expected {text!r}, got {line!r}"


wire = subprocess.Popen([sys.argv[1]], stdout=subprocess.PIPE, text=True)
try:
    ports = [int(x) for x in wire.stdout.readline().split()[1:]]

    def plug(end):
        s = socket.create_connection(("127.0.0.1", ports[end]), 10)
        s.settimeout(20)
        wait_line(wire, "AB"[end] + " connected")
        return s

    a, b = plug(0), plug(1)
    rng = random.Random(1)
    # Busy traffic both ways at once, with a receiver that starts late so the
    # wire has to hold the senders back. Every frame must arrive, in order.
    sent = [[rng.randbytes(rng.randint(14, 1518)) for _ in range(20000)] for _ in range(2)]
    errors = []

    def send(s, frames):
        try:
            s.sendall(b"".join(map(pack, frames)))
        except Exception as e:
            errors.append(e)

    def receive(s, frames, delay):
        try:
            time.sleep(delay)
            for i, f in enumerate(frames):
                assert read_frame(s) == f, f"frame {i} differs"
        except Exception as e:
            errors.append(e)

    threads = [threading.Thread(target=t, args=args) for t, args in (
        (send, (a, sent[0])), (send, (b, sent[1])),
        (receive, (b, sent[0], 1)), (receive, (a, sent[1], 0)))]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    assert not errors, errors

    # Unplug and plug in again: traffic resumes.
    b.close()
    wait_line(wire, "B disconnected")
    a.sendall(pack(b"x" * 60))  # dropped, nobody is there
    time.sleep(0.5)
    b = plug(1)
    a.sendall(pack(b"y" * 60))
    assert read_frame(b) == b"y" * 60

    # Nonsense data disconnects only the end that sent it.
    a.sendall(b"\xff" * 8)
    wait_line(wire, "A disconnected")
    a = plug(0)
    b.sendall(pack(b"z" * 60))
    assert read_frame(a) == b"z" * 60
    print("passed")
finally:
    wire.kill()
