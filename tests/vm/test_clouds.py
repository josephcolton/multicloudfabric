#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests docs/examples/multi-cloud-relay.topology with three real Ubuntu VMs.

    python tests/vm/test_clouds.py

Measures the path between regions with no impairment, then with the metrics
file, then after changing it while running. Also builds a GRE overlay through
the relay and a WireGuard tunnel, and records traffic. Needs about 4 GB of free
memory and takes about two minutes.

Last, gives two paths the longest round trip in the metrics file, 407 ms, and
compares the default queue with a longer one while a download fills each.
"""
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WINDOWS = os.name == "nt"
BASE = Path("D:/vm/mcfabric") if WINDOWS else Path.home() / "mcfabric-vms"
NAME = "ubuntu-26.04-server-cloudimg-amd64.img"
CLI = ROOT / "build" / ("mingw/mcfabric-cli.exe" if WINDOWS else "linux/mcfabric-cli")
HOME = BASE / "runs" / "clouds"
NET = "multi-cloud-relay"
AWS, AZURE, GCP = "aws.ap-south-2", "azure.qatarcentral", "gcp.me-central1"
VMS = ("source", "relay", "dest")
started = time.monotonic()

PRELUDE = r"""#!/bin/bash
# Reopen the serial port each time: the login prompt hangs up whoever has it.
say() { echo "MCF $*" > /dev/ttyS0; }
# A busy computer stops a VM for a moment now and then, which must not count: so
# this takes medians, and waits for several long round trips in a row.
times() { sed -n 's/.*time=\([0-9.]*\) ms.*/\1/p' | sort -n; }
# Prints the shortest and the median round trip in ms, and the loss.
rtt() { ping -c${2:-30} -i0.1 -W2 $1 > /tmp/rtt; times < /tmp/rtt | awk '{t[NR]=$1}END{printf "%s %s ", t[1], t[int((NR+1)/2)]}'; grep -o '[0-9.]*%' /tmp/rtt; }
# Waits until the round trip to an address is above a number of ms.
until_rtt() { local n=0; for i in $(seq 900); do [ $(ping -c1 -W2 $1 | awk -F'[= ]' '/time=/{print int($(NF-1))}' | grep . || echo 0) -gt $2 ] && n=$((n+1)) || n=0; [ $n = 3 ] && return; sleep 0.1; done; }
until_up() { for i in $(seq 90); do ping -c1 -W1 $1 >/dev/null 2>&1 && return; sleep 0.5; done; say "no answer from $1"; }
once() { curl -s --max-time 40 -o /dev/null -w '%{speed_download}' http://$1/$2; }
# Bytes a second. A pause of a VM can cost TCP a lot of time, so if it was slow it tries again.
speed() { local s=$(once $1 $2); [ ${s%.*} -ge 437500 ] || s=$(once $1 $2); echo $s; }
# The round trip while idle, then the average and the third longest during a download, and its speed.
loaded() { say idle $(rtt $1 20); curl -s --max-time 35 -o /dev/null -w '%{speed_download}' http://$1/big > /tmp/speed & sleep 5
say busy $(ping -c140 -i0.2 -W2 $1 | times | awk '{t[NR]=$1;s+=$1}END{print s/NR, t[NR-2]}'); wait; say filled $(cat /tmp/speed); }
gre() { ip link add $1 type gre local $2 remote $3 ttl 64; ip addr add $4/30 dev $1; ip link set $1 up; }
wg() { # name, private key, public key, our tunnel address, other end
printf '[NetDev]\nName=wg0\nKind=wireguard\nMTUBytes=1420\n[WireGuard]\nPrivateKey=%s\nListenPort=51820\n[WireGuardPeer]\nPublicKey=%s\nAllowedIPs=172.30.9.0/24\nEndpoint=%s:51820\n' $1 $2 $4 > /etc/systemd/network/50-wg0.netdev
printf '[Match]\nName=wg0\n[Network]\nAddress=%s/24\n' $3 > /etc/systemd/network/50-wg0.network
chmod 644 /etc/systemd/network/50-wg0.*; networkctl reload; }
"""
# Published example keys (RFC 7748, section 6.1). They protect nothing here.
KEY_A = ("dwdtCnMYpX08FsFyUbJmRd9ML4frwJkqsXf7pR25LCo=", "hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=")
KEY_B = ("XasIfmJKikt54X+Lg4AO5m87sSkmGLb9HC+LJ/+I4Os=", "3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08=")
SOURCE = PRELUDE + rf"""
wg {KEY_A[0]} {KEY_B[1]} 172.30.9.1 10.3.0.10
until_up 10.3.0.10; until_up 10.2.0.10
gre over0 10.1.0.10 10.2.0.10 172.30.1.1; ip route add 172.30.2.0/30 via 172.30.1.2
until_up 172.30.2.2; until_up 172.30.9.2
say base-direct $(rtt 10.3.0.10)
say base-overlay $(rtt 172.30.2.2)
say base-speed $(speed 10.3.0.10 big)
say PHASE1
until_rtt 10.3.0.10 140
say direct $(rtt 10.3.0.10)
say relay $(rtt 10.2.0.10)
say gateway $(rtt 10.3.0.1)
say overlay $(rtt 172.30.2.2)
say wireguard $(rtt 172.30.9.2)
say full-size $(ping -c3 -M do -s 1472 10.3.0.10 | grep -o "3 received")
say path $(tracepath -n -m 4 172.30.2.2 | grep -E '^ *[1-4]:' | awk '!s[$1]++{{print $1 $2}}')
say speed $(speed 10.3.0.10 small)
say overlay-speed $(speed 172.30.2.2 small)
say wireguard-speed $(speed 172.30.9.2 small)
say PHASE2
until_rtt 10.3.0.10 190
say changed $(rtt 10.3.0.10 100)
say relay-unchanged $(rtt 10.2.0.10 10)
say PHASE3
until_rtt 10.3.0.10 390
loaded 10.3.0.10
say END
"""
RELAY = PRELUDE + r"""
sysctl -qw net.ipv4.ip_forward=1
gre over0 10.2.0.10 10.1.0.10 172.30.1.2
gre over1 10.2.0.10 10.3.0.10 172.30.2.1
until_up 10.3.0.10
say base-near $(rtt 10.3.0.10)
until_rtt 10.1.0.10 40
say near $(rtt 10.3.0.10)
say PHASE2
until_rtt 10.3.0.10 390
loaded 10.3.0.10
say END
"""
DEST = PRELUDE + rf"""
wg {KEY_B[0]} {KEY_A[1]} 172.30.9.2 10.1.0.10
gre over1 10.3.0.10 10.2.0.10 172.30.2.2; ip route add 172.30.1.0/30 via 172.30.2.1
mkdir -p /srv/www; cd /srv/www; head -c 100M /dev/urandom > big; head -c 4M big > small
systemd-run --unit=web --working-directory=/srv/www python3 -m http.server 80
say END
"""


def step(text):
    print(f"{time.monotonic() - started:5.1f} s  {text}", flush=True)


def cli(*args):
    r = subprocess.run([str(CLI), "--home", str(HOME), *args], capture_output=True, text=True,
                       encoding="utf-8", timeout=120)
    assert r.returncode == 0, f"{args}: {r.stdout}{r.stderr}"
    return r.stdout


def results(vm, marker, seconds):
    log = HOME / "vms" / vm / "console.log"
    deadline = time.monotonic() + seconds
    while True:
        text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
        if f"MCF {marker}" in text:
            return {k: v.split() for k, v in re.findall(r"MCF (\S+) ?(.*?)\s*\n", text.replace("\r", "\n"))}
        assert time.monotonic() < deadline, f"{vm} did not reach {marker}; see {log}"
        time.sleep(0.2)


def between(what, value, low, high):
    good = low <= value <= high
    print(f"         {what}: {value:.2f}, expected {low:g} to {high:g}{'' if good else '   WRONG'}")
    if not good:
        problems.append(what)


def read_pcap(path):
    data, frames, at = path.read_bytes(), [], 24
    assert struct.unpack_from("<I", data)[0] == 0xA1B23C4D
    while at < len(data):
        s, ns, n, _ = struct.unpack_from("<IIII", data, at)
        frames.append((s + ns / 1e9, data[at + 16:at + 16 + n]))
        at += 16 + n
    return frames


def path_alone(name, pick=0.5):
    """The median round trip in ms between source and dest, without the time dest
    took to answer. It uses only MCFabric's own timestamps, so slow VMs do not matter."""
    trips = []
    for vm, ours in (("source", True), ("dest", False)):
        sent, took = {}, {}
        for at, f in read_pcap(HOME / f"{name}-{vm}.pcap"):
            if f[12:14] != b"\x08\0" or f[23] != 1 or {f[26:30], f[30:34]} != {bytes((10, 1, 0, 10)), bytes((10, 3, 0, 10))}:
                continue
            if f[34] == 8:
                sent[f[38:42]] = at
            elif f[34] == 0 and f[38:42] in sent:
                took[f[38:42]] = (at - sent[f[38:42]]) * 1000
        trips.append(took)
    alone = sorted(trips[0][k] - trips[1][k] for k in trips[0] if k in trips[1])
    assert len(alone) >= 15, f"only {len(alone)} pings were recorded"
    return alone[int(len(alone) * pick)]


def record(name, action):
    for vm in ("source", "dest"):
        cli("capture", action, NET, vm, *([str(HOME / f"{name}-{vm}.pcap")] if action == "start" else []))


def main():
    cli("net", "start", str(ROOT / "docs" / "examples" / f"{NET}.topology"))
    pairs = ((AWS, AZURE), (AWS, GCP), (AZURE, GCP))
    for a, b in pairs:
        cli("path", "set", NET, a, b, "delay=0ms", "bandwidth=unlimited")
    for vm, script in zip(VMS, (SOURCE, RELAY, DEST)):
        cli("vm", "create", vm, "--base", NAME, "--memory", "1024", "--password", "ubuntu")
        (HOME / "vms" / vm / "seed" / "user-data").write_text("#cloud-config\n" + json.dumps({
            "password": "ubuntu", "chpasswd": {"expire": False},
            "write_files": [{"path": "/opt/test.sh", "content": script}],
            "runcmd": [["systemd-run", "--unit=mcf-test", "bash", "/opt/test.sh"]]}), newline="\n")
        # Regions here have no DNS server, which Ubuntu otherwise waits for.
        (HOME / "vms" / vm / "seed" / "network-config").write_text(json.dumps(
            {"version": 2, "ethernets": {"lan": {"match": {"driver": "virtio_net"},
                                                 "dhcp4": True, "optional": True}}}))
        cli("net", "attach", NET, vm, vm)
        cli("vm", "start", vm, "--headless")
    step("three VMs started")
    base = results("source", "PHASE1", 100)
    near = results("relay", "base-near", 20)
    direct, overlay = float(base["base-direct"][1]), float(base["base-overlay"][1])
    print(f"         with no impairment: direct {direct:.2f} ms, overlay {overlay:.2f} ms, "
          f"{float(base['base-speed'][0]) * 8e-6:.0f} Mbps")

    for a, b in pairs:
        cli("path", "set", NET, a, b, "reset")
    record("metrics", "start")
    step("applied the metrics file")
    r = results("source", "PHASE2", 100)
    record("metrics", "stop")
    # Sending a 98-byte ping each way at 5 Mbps takes 0.31 ms.
    between("direct path alone, ms by MCFabric's clock", path_alone("metrics"), 150.25, 150.45)
    # Times from inside the VMs vary by up to about 1 ms, and so does the baseline.
    between("direct, ms over the baseline", float(r["direct"][1]) - direct, 149, 153)
    between("relay, ms over the baseline", float(r["relay"][1]) - direct, 49.5, 53)
    between("other region's gateway, ms", float(r["gateway"][1]), 150, 153)
    between("overlay through the relay, ms over the baseline", float(r["overlay"][1]) - overlay, 51.5, 56)
    between("WireGuard, ms", float(r["wireguard"][1]), 150, 155)
    near = results("relay", "PHASE2", 20)
    between("relay to destination, ms over the baseline",
            float(near["near"][1]) - float(near["base-near"][1]), 1, 4)
    for name in ("speed", "overlay-speed", "wireguard-speed"):
        between(f"{name}, Mbps of a 5 Mbps limit", float(r[name][0]) * 8e-6, 3.5, 5)
    assert r["full-size"] == ["3", "received"], r["full-size"]
    print("         overlay route:", *r["path"])

    frames = read_pcap(HOME / "metrics-source.pcap")
    sent = {f[38:42]: at for at, f in frames if f[23:24] == b"\1" and f[34] == 8 and f[30:34] == bytes((10, 3, 0, 10))}
    trips = [at - sent[f[38:42]] for at, f in frames if f[23:24] == b"\1" and f[34] == 0 and
             f[26:30] == bytes((10, 3, 0, 10)) and f[38:42] in sent]
    print(f"         capture: {len(frames)} frames, protocols {sorted({f[23] for _, f in frames if f[12:14] == bytes((8, 0))})}")
    between("ping seen in the capture, ms", sorted(trips)[len(trips) // 2] * 1000, 150, 153)
    assert {1, 6, 17, 47} <= {f[23] for _, f in frames if f[12:14] == b"\x08\0"}

    cli("path", "set", NET, AWS, GCP, "rtt=200ms", "loss=10%", "bandwidth=unlimited")
    record("changed", "start")
    step("changed one path while it was in use")
    r = results("source", "PHASE3", 60)
    record("changed", "stop")
    between("changed path alone, ms by MCFabric's clock", path_alone("changed"), 199.95, 200.1)
    between("changed path, ms over the baseline", float(r["changed"][1]) - direct, 199, 203)
    between("changed path, % lost of 100 pings (19% on average)", float(r["changed"][2].strip("%")), 7, 33)
    between("the other path, ms over the baseline", float(r["relay-unchanged"][1]) - direct, 49.5, 53)

    cli("path", "set", NET, AWS, GCP, "reset", "rtt=407ms")
    cli("path", "set", NET, AZURE, GCP, "reset", "rtt=407ms", "queue=400ms")
    record("longest", "start")
    step("two paths at 407 ms, with queues of 100 and 400 ms")
    for vm, queue in (("source", 100), ("relay", 400)):
        r = results(vm, "END", 90)
        between(f"{queue} ms queue, idle, ms over the baseline", float(r["idle"][1]) - direct, 405.5, 410)
        between(f"{queue} ms queue, longest waits in a download, ms", float(r["busy"][1]) - 407, queue * 0.6, queue + 12)
        print(f"         {queue} ms queue: average {float(r['busy'][0]):.0f} ms in a download "
              f"at {float(r['filled'][0]) * 8e-6:.2f} Mbps")
    print(cli("link", "show", NET))
    costs = cli("egress", "show", NET)
    print(costs)
    # To another cloud, the price is that to the internet. Relays pay for what they send on.
    for a, b, price in ((AWS, GCP, "0.1093"), (GCP, AWS, "0.11"), (AZURE, GCP, "0.099")):
        if not re.search(rf"{a} +{b} +{price} +\S+ [kM]B +\d+\.\d+ USD", costs):
            problems.append(f"the price from {a} to {b} is not {price}")
    record("longest", "stop")
    # Only the pings before the download did not queue: the shortest ones.
    between("407 ms path alone, ms by MCFabric's clock", path_alone("longest", 0.02), 407.25, 407.45)


def stop_all():
    for args in [("vm", "stop", vm) for vm in VMS] + [("net", "stop", NET)]:
        subprocess.run([str(CLI), "--home", str(HOME), *args], capture_output=True)


problems = []
if HOME.exists():
    stop_all()
    shutil.rmtree(HOME)
(HOME / "images").mkdir(parents=True)
os.link(BASE / "images" / NAME, HOME / "images" / NAME)
passed = False
try:
    main()
    passed = not problems
finally:
    stop_all()
    if passed:
        time.sleep(1)  # for the programs to exit
        shutil.rmtree(HOME)  # after a failure, the logs stay for inspection
print("PASSED" if passed else f"FAILED: {problems}")
sys.exit(not passed)
