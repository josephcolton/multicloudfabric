#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Connects real Ubuntu VMs to MCFabric networks and tests from inside them.

    python tests/vm/test_net.py [routed | own-dhcp | routers | experiment | mtu | failures | firewall | firewall6 | vlans | ipv6 | clouds6 | streams6 | tcp]

routed    docs/examples/small-network.topology: a server and another machine in
          a DMZ, a client on its own LAN, and one router between them
own-dhcp  a LAN whose DHCP server is one of the VMs, as a student would set up
routers   docs/examples/three-routers.topology, with a VM at Router 1 and the
          internet at Router 3
mtu       links that take only small packets, and jumbo frames
experiment  docs/examples/link_sweep.py: SSH from this computer to the VMs, and a
          test repeated while the link between them changes
failures  timed events: a download between two VMs goes on while links and routers fail
firewall  two VMs behind routers with manual routes, one of which has firewall rules
firewall6 the same for IPv6, with a virtual machine that has several addresses
vlans     two VMs in different VLANs with one router on a trunk, and one that tags frames itself
ipv6      two VMs behind different routers that make their own IPv6 addresses, also in tunnels
clouds6   two VMs in different regions of a cloud that talk by IPv6, and what that costs
streams6  streams of test hosts by IPv6 to and from VMs, and a relay between two VMs
tcp       the TCP of test hosts beside that of Linux, and a relay between two VMs

With no name, all of them run, some together, which needs about 5 GB of free memory. The
internet must be reachable.
"""
import csv
import hashlib
import json
import os
import re
import shlex
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WINDOWS = os.name == "nt"
BASE = Path("D:/vm/mcfabric") if WINDOWS else Path.home() / "mcfabric-vms"
NAME = "ubuntu-26.04-server-cloudimg-amd64.img"
IMAGE = BASE / "images" / NAME
# MCF_BUILD is the folder to test, such as when the usual one is in use.
BUILD = Path(os.environ.get("MCF_BUILD") or ROOT / "build" / ("mingw" if WINDOWS else "linux")).resolve()
CLI = BUILD / ("mcfabric-cli.exe" if WINDOWS else "mcfabric-cli")
SIZE = 30_000_000
started = time.monotonic()

# Each guest writes its results to the serial port, opening it anew each time
# because the login prompt disconnects whatever else is using it.
PRELUDE = r"""#!/bin/bash
say() { echo "MCF $*" > /dev/ttyS0; }
check() { local name=$1 out t=$SECONDS; shift; if out=$("$@" 2>&1); then say "$name ok $(echo $out) [$((SECONDS-t)) s]"; else say "$name FAILED $(echo $out) [$((SECONDS-t)) s]"; fi; }
address() { ip -4 -o addr show scope global | awk '{print $4}'; }
retry() { for i in $(seq 60); do "$@" >/dev/null 2>&1 && return; sleep 1; done; "$@"; }
"""
SERVER = PRELUDE + r"""
mkdir -p /srv/www; cd /srv/www; echo "hello from server" > index.html
head -c 200M /dev/urandom > big; sha256sum big | cut -c1-64 > big.sum
systemd-run --unit=web --working-directory=/srv/www python3 -m http.server 80
check address address
say END
"""
CLIENT = PRELUDE + r"""
fetch() { curl -sS --max-time 40 http://192.168.0.10/; }
big() { curl -sS --max-time 40 -w '%{stderr}%{speed_download}' http://192.168.0.10/big | sha256sum | cut -c1-64 | grep -xf <(curl -sS http://192.168.0.10/big.sum); }
download() { curl -sSL --max-time 60 -r 0-$((SIZE-1)) https://cloud-images.ubuntu.com/releases/26.04/release/NAME | sha256sum | cut -c1-64; }
refused() { curl -sS --max-time 5 http://192.168.1.1/; [ $? = 7 ]; }
nobody() { ping -c1 -W8 192.168.0.99 | grep "Host Unreachable"; }
blocked() { ! timeout 4 bash -c 'echo > /dev/tcp/192.168.77.1/80'; }
hops() { tracepath -n -m 5 192.168.0.10 | grep -E '^ *[12]:' ; }
check address address
check dns-server bash -c "resolvectl dns | grep -o 192.168.1.1"
retry fetch
check web fetch
check ping bash -c 'ping -c20 -i0.2 192.168.0.10 | tail -2'
check ttl bash -c 'ping -c1 192.168.0.10 | grep -o ttl=63'
check hops hops
check refused refused
check nobody nobody
check big big
check names getent ahostsv4 archive.ubuntu.com
check internet download
check blocked blocked
say END
while true; do ping -c1 -W1 192.168.0.10 >/dev/null; sleep 1; done
""".replace("SIZE", str(SIZE)).replace("NAME", NAME)
OTHER = PRELUDE + r"""
# Every probe must be answered: first by the router, then by the client.
trace() { local out=$(traceroute -n "$@" 192.168.1.100 | tail -n +2); echo "$out"; [ $(echo "$out" | wc -l) = 2 ] && ! grep -q '[*!]' <<< "$out" && grep -q '^ 1  192.168.0.1 ' <<< "$out" && grep -q '^ 2  192.168.1.100 ' <<< "$out"; }
trace_internet() { traceroute -n -I -m 12 91.189.92.22 | tail -n +2 | tee /dev/stderr | grep -q "^ 1  192.168.0.1 "; }
trace_router() { local out=$(traceroute -n $1 | tail -n +2); echo "$out"; [ $(echo "$out" | wc -l) = 1 ] && ! grep -q '[*!]' <<< "$out" && grep -q "^ 1  $1 " <<< "$out"; }
check address address
check ping bash -c 'ping -c3 192.168.0.10 | grep -o "3 received"'
check ttl bash -c 'ping -c1 192.168.0.10 | grep -o ttl=64'
check apt timeout 80 bash -c 'apt-get update 2>&1 | tee /dev/ttyS0 | grep -E "^(Err|W:|E:)" && exit 1; exit 0'
check install timeout 60 bash -c "apt-get install -qq -y traceroute >/dev/null 2>&1"
retry ping -c1 -W1 192.168.1.100
check traceroute trace
check traceroute-icmp trace -I
check traceroute-tcp trace -T -p 81
check traceroute-near trace_router 192.168.0.1
check traceroute-far trace_router 192.168.1.1
check traceroute-internet trace_internet
say END
"""
STUDENT_DHCP = PRELUDE + r"""
mkdir -p /etc/systemd/network/10-netplan-lan.network.d
printf '[Network]\nDHCPServer=yes\n[DHCPServer]\nPoolOffset=50\nPoolSize=10\nEmitRouter=no\n' \
  > /etc/systemd/network/10-netplan-lan.network.d/dhcp.conf
networkctl reload; networkctl reconfigure $(ip -o -4 addr show | awk '/10.9.0.1/{print $2}')
check address address
say END
"""
STUDENT_CLIENT = PRELUDE + r"""
retry bash -c "ip -4 -o addr show scope global | grep 10.9.0"
check address address
check ping bash -c 'ping -c3 10.9.0.1 | grep -o "3 received"'
say END
"""

ROUTERS = PRELUDE + r"""
# trace TARGET HOP... [-- OPTION...]: every hop must answer, in this order.
trace() { local to=$1 want="" n=0; shift; while [ $# -gt 0 ] && [ "$1" != -- ]; do n=$((n+1)); want="$want$n $1 "; shift; done; shift; local out=$(traceroute -n "$@" $to | tail -n +2); echo "$out"; ! grep -q '[*!]' <<< "$out" && [ "$(awk '{printf "%s %s ", $1, $2}' <<< "$out")" = "$want" ]; }
first() { traceroute -n -I -m 3 91.189.92.22 | tail -n +2 | tee /dev/stderr | awk '{print $2}' | head -2 | tr '\n' ' ' | grep -q "^10.0.1.1 10.0.13.2 "; }
big() { ping -c2 -M do -s 1472 10.0.3.10 | grep -o "2 received"; }
check address address
check dns-server bash -c "resolvectl dns | grep -o 10.0.1.1"
check echo-near bash -c 'ping -c3 10.0.1.10 | grep -o "3 received"'
check echo-far bash -c 'ping -c3 10.0.2.10 | grep -E -o "ttl=62|3 received"'
check big big
check apt timeout 80 bash -c 'apt-get update 2>&1 | grep -E "^(Err|W:|E:)" && exit 1; exit 0'
check install timeout 60 bash -c "apt-get install -qq -y traceroute >/dev/null 2>&1"
check trace-near trace 10.0.1.10 10.0.1.10
check trace-udp trace 10.0.2.10 10.0.1.1 10.0.12.2 10.0.2.10
check trace-icmp trace 10.0.2.10 10.0.1.1 10.0.12.2 10.0.2.10 -- -I
check trace-tcp trace 10.0.3.10 10.0.1.1 10.0.13.2 10.0.3.10 -- -T -p 81
check trace-internet first
check to-consumer bash -c 'for i in $(seq 300); do echo hello > /dev/udp/10.0.2.20/5001; done; echo sent'
say END
"""

MTU = PRELUDE + r"""
# fits SIZE TO: whether a packet of this size arrives, without being split.
fits() { ping -c2 -W2 -M do -s $(($1-28)) $2 | grep -o "2 received"; }
silent() { ! fits "$@"; }
told() { ping -c1 -W2 -M do -s 1372 10.0.3.10 | grep -o "Frag needed.*mtu = 1300"; }
path() { tracepath -n -m 6 10.0.3.10 | tee /dev/stderr | grep -q "Resume: pmtu 1300"; }
download() { curl -sSL --max-time 60 -r 0-$((SIZE-1)) https://cloud-images.ubuntu.com/releases/26.04/release/NAME | sha256sum | cut -c1-64; }
check address address
card=$(ip -o route show default | awk '{print $5; exit}')
check dhcp grep -x 1400 /sys/class/net/$card/mtu
check near fits 1400 10.0.1.10
check told told
check far fits 1300 10.0.3.10
check path path
check split bash -c 'ping -c2 -M dont -s 1372 10.0.3.10 | grep -o "2 received"'
check large bash -c 'ping -c2 -M dont -s 8000 10.0.3.10 | grep -o "2 received"'
check internet download
# A VM that ignores the network's MTU: nobody tells it, but it stays connected.
ip link set $card mtu 1500; ip route flush cache
check silent silent 1500 10.0.1.10
ip link set $card mtu 9000; ip route flush cache
check too-big silent 9000 10.0.1.10
check still ping -c2 -W1 10.0.1.10
say END
""".replace("SIZE", str(SIZE)).replace("NAME", NAME)
JUMBO = PRELUDE + r"""
fits() { ping -c2 -W2 -M do -s $(($1-28)) $2 | grep -o "2 received"; }
told() { ping -c1 -W2 -M do -s 8000 91.189.92.22 | grep -o "Frag needed.*mtu = 1500"; }
download() { curl -sSL --max-time 60 -r 0-$((SIZE-1)) https://cloud-images.ubuntu.com/releases/26.04/release/NAME | sha256sum | cut -c1-64; }
check address address
check dhcp grep -x 9000 /sys/class/net/$(ip -o route show default | awk '{print $5; exit}')/mtu
check near fits 9000 10.0.1.10
check far fits 9000 10.0.3.10
check told told
check internet download
say END
""".replace("SIZE", str(SIZE)).replace("NAME", NAME)


def step(text):
    print(f"{time.monotonic() - started:5.1f} s  {PART}: {text}", flush=True)


def cli(*args, ok=True, says=""):
    r = subprocess.run([str(CLI), "--home", str(HOME), *args], capture_output=True, text=True,
                       encoding="utf-8", timeout=120)
    text = r.stdout + r.stderr
    assert (r.returncode == 0) == ok and says in text, f"{args} gave {r.returncode}: {text}"
    return text


def make(vm, script, network=None):
    cli("vm", "create", vm, "--base", NAME, "--memory", "1024", "--password", "ubuntu")
    seed = HOME / "vms" / vm / "seed"
    (seed / "user-data").write_text("#cloud-config\n" + json.dumps({
        "password": "ubuntu", "chpasswd": {"expire": False},
        "write_files": [{"path": "/opt/test.sh", "content": script}],
        "runcmd": [["systemd-run", "--unit=mcf-test", "bash", "/opt/test.sh"]]}), newline="\n")
    if network:
        (seed / "network-config").write_text(json.dumps(network), newline="\n")


def results(vm, seconds=110):
    """Waits for a guest's results: a dictionary of name to text."""
    deadline = time.monotonic() + seconds
    log = HOME / "vms" / vm / "console.log"
    while True:
        text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
        if "MCF END" in text:
            break
        assert time.monotonic() < deadline, f"{vm} did not finish; see {log}"
        time.sleep(0.5)
    found = dict(re.findall(r"MCF (\S+) (.*?)\s*\n", text.replace("\r", "\n")))
    for name, value in found.items():
        print(f"         {vm} {name}: {value[:110]}")
    failed = [n for n, v in found.items() if not v.startswith("ok")]
    assert not failed, f"{vm} failed: {failed}"
    return found


def address_of(host):
    line = next(x for x in cli("net", "status", NET).splitlines() if x.startswith(host + ".int1"))
    return line.split()[-1]


def pings(name):
    """Records the client's pings for a few seconds: a list of ms, or None if unanswered."""
    file = HOME / f"{name}.pcap"
    cli("capture", "start", NET, "client", str(file))
    time.sleep(5)
    cli("capture", "stop", NET, "client")
    data, at, sent, answered = file.read_bytes(), 24, {}, {}
    while at < len(data):
        s, ns, n, _ = struct.unpack_from("<IIII", data, at)
        f = data[at + 16:at + 16 + n]
        at += 16 + n
        if f[12:14] == b"\x08\0" and f[23] == 1:
            (sent if f[34] == 8 else answered)[f[38:42]] = s * 1000 + ns / 1e6
    assert len(sent) >= 2, f"only {len(sent)} pings were recorded"
    # The last one may still have been on its way when recording stopped.
    return [answered[k] - sent[k] if k in answered else None for k in list(sent)[:-1]]


def median(times):
    return sorted(times)[len(times) // 2]


def routed():
    global NET
    NET = "small-network"
    file = ROOT / "docs" / "examples" / "small-network.topology"
    cli("net", "attach", NET, "client", "x", ok=False, says="there is no network")
    cli("net", "start", str(file))
    # The VMs' own names differ from the topology's labels on purpose.
    for vm, host, script in (("ada", "client", CLIENT), ("web1", "server", SERVER),
                             ("bob", "other", OTHER)):
        make(vm, script)
        cli("net", "attach", NET, host, vm)
    cli("net", "attach", NET, "server", "bob", ok=False, says="already there")
    cli("net", "attach", NET, "r1.int2", "bob", ok=False, says="not a host")
    for vm in ("web1", "ada", "bob"):
        cli("vm", "start", vm, "--headless")
    step("three VMs started")
    client, server, other = results("ada"), results("web1"), results("bob")
    assert "192.168.1.10" in client["address"] and "192.168.0.10/24" in server["address"]
    assert "192.168.0.100/24" in other["address"]
    assert "hello from server" in client["web"] and "192.168.1.1" in client["hops"]
    with open(IMAGE, "rb") as f:
        assert hashlib.sha256(f.read(SIZE)).hexdigest() in client["internet"]
    assert address_of("server") == "192.168.0.10" and address_of("client") == "192.168.1.100"
    status = cli("net", "status", NET)
    assert re.search(r"server\.int1\s+Server Machine\s+web1\s+connected\s+\d+\s+192\.168\.0\.10\n", status)
    step("every check inside the VMs passed")

    cli("vm", "stop", "bob")
    assert re.search(r"other\.int1 .* empty", cli("net", "status", NET))
    cli("net", "stop", NET)
    cli("net", "start", str(file))
    deadline = time.monotonic() + 20
    while address_of("client") != "192.168.1.100" or address_of("server") != "192.168.0.10":
        assert time.monotonic() < deadline, "the VMs did not reconnect"
        time.sleep(0.5)
    step("the VMs reconnected by themselves after the network was restarted")

    # The client pings the server every second; watch it from outside.
    assert median(pings("before")) < 10
    cli("link", "set", NET, "client", "rtt=60ms")
    slow = pings("slow")
    cli("link", "set", NET, "client", "down")
    cut = pings("cut")
    cli("link", "set", NET, "client", "reset")
    again = pings("again")
    assert 60 < median(slow) < 65 and set(cut) == {None} and median(again) < 10, (slow, cut, again)
    step(f"link changed to {median(slow):.1f} ms, cut, and restored while in use")


def own_dhcp():
    global NET
    NET = "own-dhcp"
    file = HOME / "own-dhcp.topology"
    file.write_text("""[global]
version=1
name=Student DHCP
[routers]
r1|Router
-iface|int1|address=10.9.0.254/24|dhcp=off
[switches]
s1|Switch
-iface|intX
[hosts]
server|Server
-iface|int1
client|Client
-iface|int1
[links]
r1.int1|s1.intX
server.int1|s1.intX
client.int1|s1.intX
""")
    cli("net", "start", str(file))
    make("dhcp-server", STUDENT_DHCP, {"version": 2, "ethernets": {"lan": {
        "match": {"driver": "virtio_net"}, "addresses": ["10.9.0.1/24"], "optional": True}}})
    make("dhcp-client", STUDENT_CLIENT, {"version": 2, "ethernets": {"lan": {
        "match": {"driver": "virtio_net"}, "dhcp4": True, "optional": True}}})
    for vm, host in (("dhcp-server", "server"), ("dhcp-client", "client")):
        cli("net", "attach", NET, host, vm)
        cli("vm", "start", vm, "--headless")
    results("dhcp-server")
    client = results("dhcp-client")
    assert re.search(r"10\.9\.0\.5\d/24", client["address"]), client["address"]
    step("the client got its address from the student's DHCP server")


def routers():
    global NET
    NET = "routers"
    text = (ROOT / "docs" / "examples" / "three-routers.topology").read_text()
    for old, new in (("-iface|int3|address=10.0.23.2/30", "-iface|int3|address=10.0.23.2/30\n-iface|int4|nat"),
                     ("[links]", "[hosts]\nclient|Client\n-iface|int1\n\n"
                      "[test-hosts]\ngen|Generator\n-iface|int1|address=10.0.2.20/24\n-send|pings|client|icmp|rate=2mbps\n"
                      "-send|web|client|udp|rate=2mbps\n-listen|udp|5001|start=auto\n\n"
                      "[egress]\nclient|gen|0.05\nclient|10.0.2.0/24|0.02\nclient|default|1\nr3.int4|default|0.09\n\n"
                      "[links]\nclient.int1|s1.intX\ngen.int1|s2.intX")):
        assert text.count(old) == 1
        text = text.replace(old, new)
    file = HOME / "routers.topology"
    file.write_text(text)
    cli("net", "start", str(file))
    make("walker", ROUTERS)
    cli("net", "attach", NET, "client", "walker")
    cli("net", "attach", NET, "test1", "walker", ok=False, says="not a host")
    cli("vm", "start", "walker", "--headless")
    # A VM's own firewall allows ping, so test hosts can test it too.
    found = results("walker")
    assert "10.0.1.128/24" in found["address"], found["address"]
    assert "Reply from 10.0.1.128" in cli("net", "ping", NET, "test2", "client")
    assert re.search(r"3  10\.0\.1\.128", cli("net", "trace", NET, "test3", "client"))
    for router in ("r1", "r3"):  # one through the other, and one by itself
        assert "Reply from 91.189.92.22" in cli("net", "ping", NET, router, "91.189.92.22")
        assert "Reply from 10.0.1.128" in cli("net", "ping", NET, router, "client")
        assert "Reply from 91.189.92.22:443 in " in cli("net", "tcpping", NET, router, "91.189.92.22", "443")
    for source in ("test2", "r1"):
        for port, state in (("22", "open"), ("81", "closed")):  # both are answers
            found = cli("net", "tcpping", NET, source, "client", port)
            assert len(re.findall(rf"Reply from 10\.0\.1\.128:{port} in [\d.]+ ms: {state}", found)) == 4, found
    cli("net", "tcpping", NET, "test2", "10.0.1.99", ok=False, says="10.0.1.99 did not answer")
    cli("net", "tcpping", NET, "test2", "client", "0", ok=False, says="from 1 to 65535")
    step("the VM, the routers and the test hosts reached each other, and the internet")

    # A test host counts what the VM sent to it, and sends to the VM.
    assert re.search(r"running +300 packets", cli("traffic", "show", NET)), cli("traffic", "show", NET)
    # What the VM sent was billed by its destination: 300 packets of 34 bytes went to that host.
    text = cli("egress", "show", NET)
    print(text)
    assert re.search(r"client.int1 +gen +0.05 +10.2 kB +0.000001 USD", text), text
    assert re.search(r"client.int1 +default +1 +\S+ [kM]B", text) and re.search(r"r3.int4 +default +0.09 +\S+ [kM]B", text), text
    step("what left the VM cost what its destinations cost")
    cli("traffic", "start", NET, "gen")
    time.sleep(6)
    text = cli("traffic", "show", NET)
    sent, lost, pings = re.search(r"gen pings -> client +running  sent .*\((\S+) Mbps\).*lost (\d+) of (\d+)", text).groups()
    assert 1.98 < float(sent) < 2.02 and int(lost) == 0 and int(pings) > 600, text
    assert "nothing listens at that port" in text, text  # says the VM
    cli("traffic", "send", NET, "gen", "out", "1.1.1.1", "udp", "start=auto")
    time.sleep(1)
    assert "not in this network" in cli("traffic", "show", NET)
    cli("traffic", "send", NET, "gen", "out", "nobody", "udp", ok=False, says="no such device")
    cli("traffic", "stop", NET)
    assert "running" not in cli("traffic", "show", NET)
    step("traffic went both ways between a test host and the VM")


def mtu():
    global NET
    NET = "mtu"
    example = text = (ROOT / "docs" / "examples" / "three-routers.topology").read_text()
    for old, new in (("version=1", "version=1\nmtu=1400"), ("r1.int3|r3.int2", "r1.int3|r3.int2|mtu=1300"),
                     ("-iface|int3|address=10.0.23.2/30", "-iface|int3|address=10.0.23.2/30\n-iface|int4|nat"),
                     ("[links]", "[hosts]\nclient|Client\n-iface|int1\n\n[links]\nclient.int1|s1.intX")):
        assert text.count(old) == 1
        text = text.replace(old, new)
    file = HOME / "mtu.topology"
    file.write_text(text)
    cli("net", "start", str(file))
    make("sizer", MTU)
    cli("net", "attach", NET, "client", "sizer")
    cli("vm", "start", "sizer", "--headless")
    found = results("sizer")
    with open(IMAGE, "rb") as f:
        assert hashlib.sha256(f.read(SIZE)).hexdigest() in found["internet"]
    step("large packets were split, refused or dropped where they should be, and downloads worked")
    cli("link", "set", NET, "r1.int3", "mtu=9001", ok=False, says="not valid")
    cli("link", "set", NET, "r1.int3", "mtu=1200")
    assert "mtu=1200" in cli("link", "show", NET)
    cli("vm", "stop", "sizer")
    cli("net", "stop", NET)

    NET = "jumbo"
    text = example.replace("version=1", "version=1\nmtu=9000").replace(
        "-iface|int3|address=10.0.23.2/30", "-iface|int3|address=10.0.23.2/30\n-iface|int4|nat").replace(
        "[links]", "[hosts]\nclient|Client\n-iface|int1\n\n[links]\nclient.int1|s1.intX")
    file = HOME / "jumbo.topology"
    file.write_text(text)
    cli("net", "start", str(file))
    make("jumper", JUMBO)
    cli("net", "attach", NET, "client", "jumper")
    cli("vm", "start", "jumper", "--headless")
    found = results("jumper")
    with open(IMAGE, "rb") as f:
        assert hashlib.sha256(f.read(SIZE)).hexdigest() in found["internet"]
    step("jumbo frames stayed whole inside the network, and the internet still worked")


def ssh_to(host, command, **more):
    port = cli("net", "ssh", NET, host).strip()
    return subprocess.run(["ssh", "-p", port, "-i", str(HOME / "key"), "-o", "BatchMode=yes", "-o", "ConnectTimeout=5",
                           "-o", "StrictHostKeyChecking=accept-new", "-o", "UserKnownHostsFile=known",
                           "ubuntu@127.0.0.1", command], cwd=HOME, capture_output=True, timeout=60, **more)


def start_reachable(hosts):
    """Makes and starts a VM with iperf3 at each host, and waits until SSH reaches them."""
    key = HOME / "key"
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", str(key)], check=True)
    for host in hosts:
        make(f"vm-{host}", "")
        (HOME / "vms" / f"vm-{host}" / "seed" / "user-data").write_text("#cloud-config\n" + json.dumps({
            "ssh_authorized_keys": [Path(f"{key}.pub").read_text().strip()],
            "packages": ["iperf3"], "package_update": True}), newline="\n")
        cli("net", "attach", NET, host, f"vm-{host}")
    cli("net", "start-vms", NET, "--headless")
    deadline = time.monotonic() + 110
    for host in hosts:
        while subprocess.run([str(CLI), "--home", str(HOME), "net", "ssh", NET, host], capture_output=True).returncode or \
                ssh_to(host, "cloud-init status --wait >/dev/null; which iperf3").returncode:
            assert time.monotonic() < deadline, f"cannot reach {host} by SSH"
            time.sleep(1)


def stream(name):
    """What the test host 'gen' has done: a dictionary of numbers."""
    text = cli("traffic", "show", NET)
    m = re.search(rf"gen {name} -> \S+ +(\S+) +sent .*? in (\S+) s \(\S+ Mbps\), arrived (\S+ .B), sent again (\d+) of (\d+)", text)
    assert m, text
    return {"state": m[1], "seconds": float(m[2]), "arrived": m[3], "again": int(m[4]), "sent": int(m[5]), "text": text}


def tcp():
    """Compares the TCP of test hosts with that of Linux, across a slow link."""
    global NET
    NET = "tcp"
    file = HOME / "tcp.topology"
    file.write_text("""[global]
version=1
[routers]
r1|R1
-iface|a|address=10.0.1.1/24|dhcp=server
-iface|b|address=10.0.3.1/30
-iface|w|nat
r2|R2
-iface|a|address=10.0.2.1/24|dhcp=server
-iface|b|address=10.0.3.2/30
[switches]
s1|S1
-iface|intX
s2|S2
-iface|intX
[hosts]
client|Client
-iface|int1
server|Server
-iface|int1
[test-hosts]
gen|Generator
-iface|int1|address=10.0.1.10/24
sink|Sink
-iface|int1|address=10.0.2.10/24
-listen|tcp|5001|start=auto
relay|Relay
-iface|int1|address=10.0.2.11/24
-forward|tcp|8080|server|80
[links]
relay.int1|s2.intX
r1.a|s1.intX
client.int1|s1.intX
gen.int1|s1.intX
r2.a|s2.intX
server.int1|s2.intX
sink.int1|s2.intX
r1.b|r2.b
""")
    cli("net", "start", str(file))
    start_reachable(("client", "server"))
    server = re.search(r"server.int1 .* (\S+)$", cli("net", "status", NET), re.M)[1]
    step("both VMs reached by SSH")
    cli("link", "set", NET, "r1.b", "bandwidth=20mbps", "delay=10ms", "loss=1%")

    # Linux gets exactly what was sent, in spite of losses, and the end of it.
    receiver = subprocess.Popen(["ssh", "-p", cli("net", "ssh", NET, "server").strip(), "-i", str(HOME / "key"), "-o", "BatchMode=yes",
                                 "-o", "StrictHostKeyChecking=accept-new", "-o", "UserKnownHostsFile=known", "ubuntu@127.0.0.1",
                                 "timeout 50 python3 -c \"" + "import socket; s = socket.create_server(('', 5001)); c = s.accept()[0]; n = z = 0\n"
                                 "while b := c.recv(65536): n += len(b); z += b.count(0)\nprint(n, z)\""], cwd=HOME, stdout=subprocess.PIPE)
    time.sleep(2)
    cli("traffic", "send", NET, "gen", "file", server, "tcp", "total=5mb", "start=auto")
    out = receiver.communicate(timeout=55)[0].split()
    assert out == [b"5000000", b"5000000"], out
    s = stream("file")
    assert s["state"] == "done" and s["again"] > 10, s["text"]
    print(s["text"])
    step("Linux received exactly what a test host sent, with losses on the way")

    # And the other way: a sink takes all that Linux sends.
    r = ssh_to("client", "python3 -c \"" + "import socket; c = socket.create_connection(('10.0.2.10', 5001)); c.sendall(bytes(5000000)); "
               "c.shutdown(1); print(c.recv(9))\"")
    assert r.stdout.strip() == b"b''", r
    step("a test host took all that Linux sent, and both said goodbye")

    # A real file through a relay, with losses on the way, from a real web server.
    ssh_to("server", "head -c 3000000 /dev/urandom > big; sudo systemd-run --unit=web --working-directory=$PWD python3 -m http.server 80; sleep 1")
    there = ssh_to("server", "sha256sum < big").stdout
    here = ssh_to("client", "curl -s --max-time 50 http://10.0.2.11:8080/big | sha256sum").stdout
    assert there == here and len(there) > 60, (there, here)
    seen = ssh_to("server", "journalctl -u web -o cat").stdout.decode()
    assert "10.0.2.11 - -" in seen, seen
    text = cli("traffic", "show", NET)
    assert re.search(r"relay tcp/8080 -> server port 80 +running +passed on \d+ packets, 3\.\d MB, 1 connections", text), text
    step("a relay passed on a file between two VMs unchanged")

    # Alone, and then side by side, through a link with a queue of 100 ms.
    cli("link", "set", NET, "r1.b", "reset", "bandwidth=20mbps", "delay=20ms")
    ssh_to("server", "iperf3 -s -D")
    for kind in ("reno", "cubic"):
        def linux(seconds, omit=3):
            r = json.loads(ssh_to("client", f"iperf3 -c {server} -C {kind} -t {seconds} -O {omit} -J").stdout)
            return r["end"]["sum_received"]["bits_per_second"] / 1e6
        def frames():
            return int(cli("traffic", "show", NET).split("packets")[0].split()[-1])
        alone = linux(8)
        def send():
            cli("traffic", "send", NET, "gen", kind, "sink", "tcp", f"cc={kind}", "start=auto")
        send()
        time.sleep(3)
        before = frames()
        time.sleep(8)
        ours = (frames() - before) * 1460 * 8 / 8e6
        before, at = frames(), time.monotonic()
        theirs = linux(25)
        mine = (frames() - before) * 1460 * 8 / (time.monotonic() - at) / 1e6
        window = cli("traffic", "window", NET, "gen", kind).splitlines()
        cli("traffic", "stop", NET, "gen", kind)
        # The one that is there first keeps more of the link for a minute, also between two of Linux. So now Linux is.
        first = {}
        worker = threading.Thread(target=lambda: first.update(rate=linux(22, omit=8)))
        worker.start()
        time.sleep(4)
        send()
        time.sleep(5)
        before, at = frames(), time.monotonic()
        time.sleep(20)
        second = (frames() - before) * 1460 * 8 / (time.monotonic() - at) / 1e6
        worker.join()
        cli("traffic", "stop", NET, "gen", kind)
        print(f"         {kind}: Linux alone {alone:.2f} Mbps, test host alone {ours:.2f}; "
              f"together {theirs:.2f} and {mine:.2f}, and with Linux first {first['rate']:.2f} and {second:.2f}")
        assert window[0].startswith("seconds,window") and len(window) > 500
        assert 18 < alone < 19.5 and 18 < ours < 19.8 and 0.5 < (theirs + first["rate"]) / (mine + second) < 2, (alone, ours, theirs, mine, first, second)
    step("alone and side by side, whichever came first, it is about as fast as the TCP of Linux")


def failures():
    """A download between two Linux VMs goes on while links and routers fail at set times."""
    global NET
    NET = "failures"
    file = HOME / "failures.topology"
    file.write_text("""[global]
version=1
reroute=1s
[routers]
r1|R1
-iface|a|address=10.0.1.1/24|dhcp=server
-iface|b|address=10.0.12.1/30
-iface|c|address=10.0.13.1/30
-iface|w|nat
r2|R2
-iface|a|address=10.0.2.1/24|dhcp=server
-iface|b|address=10.0.12.2/30
-iface|c|address=10.0.23.1/30
r3|R3
-iface|b|address=10.0.13.2/30
-iface|c|address=10.0.23.2/30
[hosts]
client|Client
-iface|int1
server|Server
-iface|int1
[links]
client.int1|r1.a
server.int1|r2.a
r1.b|r2.b|delay=5ms|bandwidth=50mbps
r1.c|r3.b|delay=20ms|bandwidth=50mbps
r2.c|r3.c|delay=20ms|bandwidth=50mbps
[events]
4s|link|r1.b|down
10s|link|r1.b|up
14s|power|r3|off
17s|power|r3|on
18s|link|r2.b|down
""")
    cli("net", "start", str(file))
    start_reachable(("client", "server"))
    server = re.search(r"server.int1 .* (\S+)$", cli("net", "status", NET), re.M)[1]
    step("both VMs reached by SSH")
    ssh_to("server", "iperf3 -s -D")

    def ttl():
        r = ssh_to("client", f"ping -c 1 -W 2 {server}")
        return int(re.search(rb"ttl=(\d+)", r.stdout)[1]) if b"ttl=" in r.stdout else None

    direct = ttl()
    assert direct
    seconds = []
    for run in range(2):
        cli("events", "start", NET)
        began = time.monotonic()
        # Beside it, 20 small pings each second show when the way was cut, however TCP recovers.
        out = ssh_to("client", f"ping -D -i 0.05 -w 26 {server} >pings & iperf3 -c {server} -t 26 -J; wait; echo =====; cat pings").stdout.decode()
        report, answers = out.split("=====")
        r = json.loads(report)
        assert time.monotonic() - began < 34 and "error" not in r, r.get("error")
        at = [float(x) for x in re.findall(r"\[([\d.]+)\] .*icmp_seq=\d+ ttl=", answers)]
        cuts = [(round(a - at[0], 2), round(b - a, 2)) for a, b in zip(at, at[1:]) if b - a > 0.4]
        print("         the way was cut (at second, for seconds):", cuts)
        rates = [round(i["sum"]["bits_per_second"] / 1e6, 1) for i in r["intervals"]]
        print("         Mbps each second:", rates)
        text = cli("events", "show", NET)
        assert "The events are done" in text and text.count(" done ") == 5, text
        assert ttl() == direct - 1, "the packets do not go through R3"
        # The way was cut for the time of "reroute" at both failures, and not when an unused router failed.
        assert len(cuts) == 2 and all(0.8 < long < 1.6 for _, long in cuts), cuts
        assert 2.5 < cuts[0][0] < 4.5 and 13.7 < cuts[1][0] - cuts[0][0] < 14.3, cuts
        # TCP always went on. How soon it is fast again is up to Linux, and differs much from run to run.
        assert max(rates[:3]) > 35 and max(rates[6:14]) > 35 and min(rates[14:17]) > 20 and max(rates[20:]) > 20, rates
        seconds.append(r["end"]["sum_received"]["bytes"])
    assert 0.6 < seconds[0] / seconds[1] < 1.7, seconds
    cli("events", "stop", NET)
    assert ttl() == direct and " down" not in cli("link", "show", NET), cli("link", "show", NET)
    step("a TCP connection between VMs survived two failures, twice in the same way, and all was put back")
    cli("net", "power", NET, "r2", "off")
    assert "r2 is turned off" in cli("net", "status", NET) and ttl() is None
    cli("net", "power", NET, "client", "off", ok=False, says="its own power")
    cli("net", "power", NET, "r2", "on")
    time.sleep(1.5)
    assert ttl() == direct
    step("a router was turned off and on again")


def firewall():
    """Routes set by hand, and a firewall between two Linux VMs, whose rules change during a transfer."""
    global NET
    NET = "firewall"
    file = HOME / "firewall.topology"
    file.write_text("""[global]
version=1
routing=manual
[routers]
r1|R1
-iface|a|address=10.0.1.1/24|dhcp=server
-iface|b|address=10.0.12.1/30
-route|default|10.0.12.2
r2|R2
-iface|a|address=10.0.2.1/24|dhcp=server
-iface|b|address=10.0.12.2/30
-iface|w|nat
-route|10.0.1.0/24|10.0.12.1
-rule|allow|any|server|tcp/5201
-rule|allow|any|internet|any
-rule|allow|any|r2|udp/53
-otherwise|block
[hosts]
client|Client
-iface|int1
server|Server
-iface|int1
[links]
client.int1|r1.a
r1.b|r2.b
server.int1|r2.a
""")
    cli("net", "start", str(file))
    start_reachable(["client", "server"])  # installs iperf3, so names and the internet work, by the default route
    server = address_of("server")

    def client(command):
        return ssh_to("client", command).stdout.decode()

    ssh_to("server", "nohup iperf3 -s -D >/dev/null 2>&1; sleep 1")
    assert "succeeded" in client(f"nc -vzw3 {server} 5201 2>&1")
    assert "timed out" in client(f"nc -vzw3 {server} 22 2>&1") and "100% packet loss" in client(f"ping -c2 -W1 {server}")
    assert "0% packet loss" in client("ping -c2 -W3 91.189.92.22")
    cli("net", "tcpping", NET, "r1", "server", "22", ok=False, says="did not answer")
    step("the firewall let only one port of the server through, and everything to the internet")

    cli("firewall", "otherwise", NET, "r2", "reject")
    began = time.monotonic()
    assert "No route to host" in client(f"nc -vzw9 {server} 22 2>&1") and time.monotonic() - began < 6
    assert "Packet filtered" in client(f"ping -c1 -W2 {server}")
    cli("firewall", "add", NET, "r2", "allow", "client", "server", "icmp", "1")
    assert "0% packet loss" in client(f"ping -c3 -W2 -s 4000 {server}")  # in three pieces each
    assert re.search(r" 1 +allow +client +server +icmp +\d+", cli("firewall", "show", NET, "r2")), cli("firewall", "show", NET, "r2")
    step("a rejected connection failed at once, and large pings passed in pieces")

    # The rules change while a transfer runs: it goes on, until its own rule is gone.
    out = {}
    worker = threading.Thread(target=lambda: out.update(text=client(f"timeout 13 iperf3 -c {server} -t 10 -f m --forceflush 2>&1")))
    worker.start()
    time.sleep(4)
    cli("firewall", "add", NET, "r2", "block", "server", "client", "udp", "1")
    time.sleep(3)
    cli("firewall", "remove", NET, "r2", "3")
    worker.join()
    speeds = [float(x) for x in re.findall(r"sec +\S+ [KMG]?Bytes +([\d.]+) Mbits/sec +\d+ ", out["text"].split("- - -")[0])]
    print("Mbps each second:", speeds)
    assert len(speeds) >= 8 and min(speeds[1:5]) > 50 and speeds[-1] < 1, out["text"]
    step("a transfer went on while another rule was added, and stopped when its own was removed")

    # Without the way back, nothing arrives, although the way there is right.
    cli("route", "remove", NET, "r2", "10.0.1.0/24")
    assert "100% packet loss" in client(f"ping -c2 -W1 {server}")
    cli("route", "add", NET, "r2", "10.0.1.0/24", "10.0.12.1")
    assert "0% packet loss" in client(f"ping -c2 -W2 {server}")
    cli("net", "keep", NET)
    kept = (HOME / "networks" / NET / "active.topology").read_text()
    assert "-rule|block|server|client|udp\n-rule|allow|client|server|icmp\n-rule|allow|any|internet|any\n" in kept and "-otherwise|reject" in kept, kept
    step("a route was taken away and put back, and the changes were kept")


def vlans():
    """Two switches and a router joined by trunks. One VM is in VLAN 10, and the other uses a trunk itself."""
    global NET
    NET = "vlans"
    file = HOME / "vlans.topology"
    file.write_text("""[global]
version=1
[routers]
r1|R1
-iface|int1|address=10.0.1.1/24|dhcp=server
-iface|int1.10|address=10.0.10.1/24|dhcp=server
-iface|int1.20|address=10.0.20.1/24|dhcp=server
-iface|w|nat
[switches]
s1|S1
-iface|intX
s2|S2
-iface|intX
[hosts]
client|Client
-iface|int1
server|Server
-iface|int1
[test-hosts]
guest|Guest
-iface|int1|address=10.0.20.10/24
[links]
r1.int1|s1.intX|trunk=all
s1.intX|s2.intX|trunk=all
client.int1|s1.intX|vlan=10
server.int1|s2.intX|trunk=all
guest.int1|s2.intX|vlan=20
""")
    cli("net", "start", str(file))
    start_reachable(["client", "server"])  # installs iperf3, so names and the internet work in both
    near, far = address_of("client"), address_of("server")
    assert near.startswith("10.0.10.") and far.startswith("10.0.1."), (near, far)

    def on(vm, command):
        return ssh_to(vm, command).stdout.decode()

    on("server", "nohup iperf3 -s -D >/dev/null 2>&1; sleep 1")
    assert "ttl=63" in on("client", f"ping -c1 -W2 -M do -s 1472 {far}") and "ttl=63" in on("client", "ping -c1 -W2 10.0.20.10")
    routed_speed = float(on("client", f"iperf3 -c {far} -t 5 -f m | awk '/receiver/{{print $7}}'"))
    step(f"DHCP worked in two VLANs, and the router joined them at {routed_speed:.0f} Mbps, with whole packets")

    # The server joins VLANs 10 and 20 with tags of its own. Now it is next to both.
    tape = HOME / "trunk.pcap"
    cli("capture", "start", NET, "server.int1", str(tape))
    print(on("server", "D=$(ip -o route get 10.0.1.1 | grep -o 'dev [^ ]*' | cut -c5-); for v in 10 20; do sudo ip link add link $D name v$v type vlan id $v && "
             "sudo ip addr add 10.0.$v.5/24 dev v$v && sudo ip link set v$v up; done; ip -4 -br addr"))
    assert "ttl=64" in on("client", "ping -c1 -W2 -M do -s 1472 10.0.10.5") and "ttl=64" in on("server", "ping -c1 -W2 10.0.20.10")
    speed = float(on("client", "iperf3 -c 10.0.10.5 -t 5 -f m | awk '/receiver/{print $7}'"))
    cli("capture", "stop", NET, "server.int1")
    data, at, tags = tape.read_bytes(), 24, {}
    while at + 16 <= len(data):
        size = struct.unpack_from("<I", data, at + 8)[0]
        kind, tag = struct.unpack_from(">HH", data, at + 16 + 12)
        tags[tag & 4095 if kind == 0x8100 else 1] = tags.get(tag & 4095 if kind == 0x8100 else 1, 0) + 1
        at += 16 + size
    print("Frames in each VLAN:", tags)
    assert tags.get(10, 0) > 1000 and tags.get(20, 0) >= 2 and set(tags) <= {1, 10, 20}
    assert speed > 100 and routed_speed > 100
    table = cli("net", "macs", NET, "s2")
    assert re.search(r"^VLAN ", table) and re.search(r"^10 .*server", table, re.M) and re.search(r"^20 .*guest", table, re.M), table
    step(f"a VM with tags of its own was next to both VLANs, at {speed:.0f} Mbps, and the recording shows the tags")

    # A VM in one VLAN cannot get into another by writing tags.
    on("client", "D=$(ip -o route get 10.0.10.1 | grep -o 'dev [^ ]*' | cut -c5-); sudo ip link add link $D name v20 type vlan id 20 && sudo ip addr add 10.0.20.66/24 dev v20 && sudo ip link set v20 up")
    assert "100% packet loss" in on("client", "ping -c2 -W1 -I v20 10.0.20.10")
    step("a VM in VLAN 10 could not get into VLAN 20 by writing tags")


def firewall6():
    """Firewall rules between two Linux VMs that talk by IPv6."""
    global NET
    NET = "firewall6"
    file = HOME / "firewall6.topology"
    file.write_text(IPV6_TOPOLOGY.replace(
        "r3|Router 3", "-rule|allow|client|server|tcp/8000\n-rule|allow|any|internet|any\n-rule|allow|any|r2|udp/53\n-otherwise|block\nr3|Router 3"))
    cli("net", "start", str(file))
    start_reachable(["client", "server"])

    def on(host, command):
        return ssh_to(host, "sudo bash -c " + shlex.quote(command)).stdout.decode()

    def client(command):
        return on("client", command)

    address = "for i in $(seq 40); do ip -6 -o addr show scope global -tentative | awk '{print $4}' | cut -d/ -f1 | grep . && break; sleep 0.5; done"
    b = on("server", address).split()[0]
    client(address)
    on("server", "head -c 50M /dev/zero > /tmp/big; cd /tmp; nohup python3 -m http.server --bind :: 8000 >/dev/null 2>&1 & sleep 2")
    get = f"curl -sS --max-time 9 -o /dev/null -w '%{{http_code}} %{{size_download}}' 'http://[{b}]:8000/big' 2>&1"
    assert client(get) == "200 52428800"
    assert "timed out" in client(f"nc -6 -vzw3 {b} 22 2>&1") and "100% packet loss" in client(f"ping -c2 -W1 {b}")
    assert "fd00:12::2" not in client(f"ping -c1 -W1 fd00:12::2 | grep 'bytes from'")
    out = client(f"ip addr add fd00:1::77/64 dev $(ip -6 route show default | grep -o 'dev [^ ]*' | head -1 | cut -c5-); sleep 3; {get.replace('-sS', '-sS --interface fd00:1::77')}")
    assert out == "200 52428800", out
    step("the firewall let only one port of the server through, from each address of the client")

    cli("firewall", "otherwise", NET, "r2", "reject")
    began = time.monotonic()
    out = client(f"nc -6 -vzw9 {b} 22 2>&1; ping -c1 -W2 {b} 2>&1")
    assert "ermission denied" in out and "dministratively prohibited" in out and time.monotonic() - began < 6, out
    cli("firewall", "add", NET, "r2", "allow", "fd00:1::/64", "server", "icmp", "1")
    out = client(f"ping -c3 -W2 -s 4000 {b}; ping -c3 -i0.3 -W2 -s 4000 {b}")  # in pieces, once it knows the MTU
    assert ", 0% packet loss" in out.split("statistics")[-1], out
    assert re.search(r" 1 +allow +fd00:1::/64 +server +icmp +[1-9]", cli("firewall", "show", NET, "r2")), cli("firewall", "show", NET, "r2")
    cli("net", "ping", NET, "probe", "server", "-6", ok=False)
    cli("net", "ping", NET, "r2", "server", "-6", says="Reply from")
    step("a rejected connection failed at once, large pings passed in pieces, and the router's own ping was answered")

    # The rules change while a transfer runs: it goes on, until its own rule is gone.
    out = {}
    slow = get.replace("-sS --max-time 9", "-sS --limit-rate 2M --speed-time 3 --speed-limit 1000 --max-time 20")
    worker = threading.Thread(target=lambda: out.update(text=client(slow)))
    worker.start()
    time.sleep(3)
    cli("firewall", "add", NET, "r2", "block", "server", "client", "udp", "1")
    time.sleep(3)
    cli("firewall", "remove", NET, "r2", "3")
    worker.join()
    size = int(out["text"].split()[-1])
    assert 8e6 < size < 4e7, out
    cli("net", "keep", NET)
    kept = (HOME / "networks" / NET / "active.topology").read_text()
    assert "-rule|block|server|client|udp\n-rule|allow|fd00:1::/64|server|icmp\n-rule|allow|any|internet|any\n" in kept and "-otherwise|reject" in kept, kept
    step(f"a download stopped after {size / 1e6:.0f} MB, when its rule was removed, and the changes were kept")


def experiment():
    global NET
    NET = "small-network"
    file = ROOT / "docs" / "examples" / "small-network.topology"
    cli("net", "start", str(file))
    key = HOME / "key"
    subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", str(key)], check=True)
    cli("net", "start-vms", NET, ok=False, says="has no virtual machines")
    cli("net", "ssh", NET, "client", ok=False, says="no virtual machine is running")
    cli("net", "ssh", NET, "s1", ok=False, says="no host of that name")
    for vm, host in (("ada", "client"), ("web1", "server")):
        make(vm, "")
        (HOME / "vms" / vm / "seed" / "user-data").write_text("#cloud-config\n" + json.dumps({
            "ssh_authorized_keys": [Path(f"{key}.pub").read_text().strip()],
            "packages": ["iperf3"], "package_update": True}), newline="\n")
        cli("net", "attach", NET, host, vm)
    cli("net", "start-vms", NET, "--headless", says="Started web1")
    cli("net", "start-vms", NET, "--headless", says="web1 is already on")
    step("both VMs started")

    ssh = ssh_to

    def frames():
        return sum(int(x.split()[3]) for x in cli("link", "show", NET).splitlines() if x.startswith("client.int1"))

    deadline = time.monotonic() + 100
    for host in ("client", "server"):
        while (r := subprocess.run([str(CLI), "--home", str(HOME), "net", "ssh", NET, host], capture_output=True)).returncode or \
                ssh(host, "cloud-init status --wait >/dev/null; which iperf3").returncode:
            assert time.monotonic() < deadline, f"cannot reach {host} by SSH: {r}"
            time.sleep(1)
    step("this computer reached both by SSH")

    sweep = subprocess.run([sys.executable, str(ROOT / "docs" / "examples" / "link_sweep.py"), "--cli", str(CLI),
                            "--home", str(HOME), "--key", str(key), "--runs", "1", "--results", str(HOME / "results"),
                            "--test", "iperf3 -c {server} -t 5 -J", "--condition", "",
                            "--condition", "bandwidth=10mbps", "--condition", "bandwidth=40mbps delay=20ms",
                            "--condition", "delay=30ms loss=3%"], capture_output=True, text=True, timeout=110)
    print(sweep.stdout + sweep.stderr)
    assert sweep.returncode == 0
    with open(HOME / "results" / "summary.csv", newline="") as f:
        plain, slow, far, lossy = [float(row["mbps"]) for row in csv.DictReader(f)]
    assert plain > 100 and 8 < slow < 10 and 25 < far < 40 and lossy < plain / 5, (plain, slow, far, lossy)
    assert "no impairment" in cli("link", "show", NET)
    step("the same test gave a different result under each condition")

    # With its cable cut, the VM can still be reached, and nothing of that is seen on the link.
    cli("link", "set", NET, "client", "down")
    before, data = frames(), os.urandom(20_000_000)
    r = ssh("client", "sha256sum; ping -c1 -W1 192.168.0.10 >/dev/null || echo cut off", input=data)
    assert r.stdout.decode().split("-\n") == [hashlib.sha256(data).hexdigest() + "  ", "cut off\n"], r
    cli("link", "set", NET, "client", "up")
    assert frames() == before
    r = ssh("client", "timeout 3 bash -c 'echo > /dev/tcp/192.168.1.254/22' && echo open; echo $SSH_CLIENT")
    assert r.stdout.decode().startswith("192.168.1.254 "), r  # it only works the other way
    port = int(cli("net", "ssh", NET, "client"))
    assert re.search(rf"127.0.0.1 port {port}\b", cli("net", "status", NET))
    other = cli("net", "ssh", NET, "client", "45022").strip()
    assert other == "45022" and ssh("client", "true").returncode == 0
    cli("net", "ssh", NET, "server", "45022", ok=False, says="in use")
    cli("net", "ssh", NET, "client", "off")
    for closed in (port, 45022):
        try:
            socket.create_connection(("127.0.0.1", closed), 3).close()
            raise SystemExit(f"port {closed} is still open")
        except OSError:
            pass
    step("SSH worked while the cable was cut, stayed off the link, and was turned off again")
    cli("net", "shutdown-vms", NET, says="Shutting down web1")
    assert all("off" in x or "stopped" in x for x in cli("vm", "list").splitlines() if x.startswith(("ada", "web1"))), cli("vm", "list")
    step("both VMs were shut down with one command")


# https://github.com/josephcolton/tcpping measures how long TCP connections take to open.
TCPPING = "https://raw.githubusercontent.com/josephcolton/tcpping/a163d547bd6068b9421a7eb11c004d269105d673/tcpping.c"
IPV6_TOPOLOGY = """[global]
version=1
name=IPv6
[routers]
r1|Router 1
-iface|int1|address=10.0.1.1/24|address6=fd00:1::1/64|dhcp=server
-iface|int2|address=10.0.12.1/30|address6=fd00:12::1/64
-iface|int3|address=10.0.13.1/30|address6=fd00:13::1/64
-iface|int4|nat
r2|Router 2
-iface|int1|address=10.0.2.1/24|address6=fd00:2::1/64|dhcp=server
-iface|int2|address=10.0.12.2/30|address6=fd00:12::2/64
-iface|int3|address=10.0.23.1/30|address6=fd00:23::1/64
r3|Router 3
-iface|int1|address=10.0.13.2/30|address6=fd00:13::2/64
-iface|int2|address=10.0.23.2/30|address6=fd00:23::2/64
-iface|int3|address=10.0.3.1/24|address6=fd00:3::1/64
[hosts]
client|Client
-iface|int1
server|Server
-iface|int1
[test-hosts]
probe|Probe
-iface|int1|address=10.0.3.10/24|address6=fd00:3::10/64
[links]
client.int1|r1.int1
server.int1|r2.int1
probe.int1|r3.int3
r1.int2|r2.int2|delay=10ms|mtu=1400
r1.int3|r3.int1
r2.int3|r3.int2
"""


def ipv6():
    """Two Linux VMs that find their own IPv6 addresses, behind different routers."""
    global NET
    NET = "six"
    (HOME / "six.topology").write_text(IPV6_TOPOLOGY)
    cli("net", "start", str(HOME / "six.topology"))
    start_reachable(["client", "server"])

    def on(host, command):
        return ssh_to(host, "sudo bash -c " + shlex.quote(command)).stdout.decode()

    def client(command):
        return on("client", command)

    def server(command):
        return on("server", command)

    address = "for i in $(seq 40); do ip -6 -o addr show scope global -tentative | awk '{print $4}' | cut -d/ -f1 | grep . && break; sleep 0.5; done"
    a, b = client(address).split()[0], server(address).split()[0]
    assert a.startswith("fd00:1:") and b.startswith("fd00:2:"), (a, b)
    step(f"the VMs made their own addresses, {a} and {b}")
    install = "export DEBIAN_FRONTEND=noninteractive; apt-get install -qq -y --no-install-recommends -o DPkg::Lock::Timeout=120 wireguard-tools"
    build = f" gcc libc6-dev; curl -sSo /tmp/tcpping.c {TCPPING}; gcc -O2 -o /usr/local/bin/tcpping /tmp/tcpping.c"
    client(f"systemd-run --unit=tools bash -c '{install}{build}'")  # meanwhile the tests go on
    server(f"systemd-run --unit=tools bash -c '{install}'")

    out = client(f"ping -c5 -i0.3 {b}")
    assert "5 received" in out and "ttl=62" in out, out
    least = float(re.search(r"= ([\d.]+)/", out)[1])  # the first one also waits for MAC addresses
    assert 20 <= least < 30, out
    assert "3 received" in client("ping -c3 -i0.3 fd00:23::2"), "the third router does not answer"
    out = client(f"tracepath -6 -n -m 6 {b}")
    assert "fd00:1::1" in out and "fd00:12::2" in out and f"{b}" in out and "pmtu 1400" in out, out
    step(f"ping took {least} ms over a 10 ms link, and tracepath saw both routers and the MTU of 1400")

    server("head -c 50M /dev/urandom > /tmp/big; cd /tmp; nohup python3 -m http.server --bind :: 8000 >/dev/null 2>&1 & sleep 2")
    want = server("sha256sum /tmp/big | cut -c1-64").strip()
    assert client(f"curl -sS --max-time 60 'http://[{b}]:8000/big' | sha256sum | cut -c1-64").strip() == want
    out = client(f"curl -sS --max-time 5 'http://[{b}]:81/' 2>&1; echo exit $?; ping -c1 -W5 fd00:2::9999 2>&1; ping -c1 -W3 2606:4700:4700::1111 2>&1; true")
    assert "exit 7" in out and "Address unreachable" in out and "No route" in out, out
    step("a download arrived whole, and what does not exist was refused at once")

    # MCFabric's own tools, to and from the VMs.
    assert "2 received" in client("ping -c2 -i0.3 fd00:3::10")
    out = client("traceroute -6 -n fd00:3::10 2>&1 || tracepath -6 -n -m 4 fd00:3::10")
    assert "fd00:1::1" in out and "fd00:13::2" in out and "fd00:3::10" in out, out
    status = cli("net", "status", NET)
    assert f"IPv6: {a}" in status and f"IPv6: {b}" in status and "IPv6: fd00:3::10" in status, status
    cli("net", "ping", NET, "probe", b, says=f"Reply from {b} in")
    cli("net", "ping", NET, "r1", "server", "-6", says=f"Reply from {b} in 2")
    cli("net", "tcpping", NET, "probe", "server", "8000", "-6", says=f"Reply from [{b}]:8000 in")
    cli("net", "tcpping", NET, "probe", "client", "81", "-6", says="closed")
    out = cli("net", "trace", NET, "probe", "client", "-6")
    assert re.search(r"1  fd00:3::1 .*\n 2  fd00:1[23]::1 .*\n 3  " + a, out), out
    step("test hosts and routers reached the VMs by IPv6, and the other way")

    # The internet still works by IPv4, although the VM has an IPv6 address.
    out = client("curl -sS --max-time 20 -o /dev/null -w '%{http_code} %{remote_ip} %{time_total}' http://archive.ubuntu.com/ubuntu/")
    assert int(out.split()[0]) and "." in out.split()[1] and float(out.split()[2]) < 10, out
    step(f"the internet still worked by IPv4: {out.strip()}")

    cli("link", "set", NET, "r1.int2", "down")
    time.sleep(3)
    out = client(f"ping -c3 -i0.3 {b}")
    assert "3 received" in out and "ttl=61" in out, out
    cli("link", "set", NET, "r1.int2", "up")
    time.sleep(3)
    assert "ttl=62" in client(f"ping -c1 {b}")
    step("the third router was used while a link was cut")

    routes, near = cli("net", "routes", "six", "r1"), cli("net", "arp", "six", "r1")
    print(routes + "\n" + near)
    assert re.search(r"fd00:2::/64 +fd00:12::2 +int2 +1", routes) and "fd00:12::2" in near and "client" in near

    # TCP connections, with tcpping. One VM builds it for both.
    for host in ("client", "server"):
        for _ in range(5):
            if "inactive" in on(host, "for i in $(seq 45); do systemctl is-active tools | grep inactive && break; sleep 1; done"):
                break
    program = ssh_to("client", "cat /usr/local/bin/tcpping").stdout
    assert program.startswith(b"\x7fELF"), "tcpping could not be built"
    ssh_to("server", "cat > tcpping; sudo install tcpping /usr/local/bin", input=program)

    def tcpping(host, to, port, *more):
        """Returns its exit code, how many worked and failed, the shortest time, and everything it said."""
        said = on(host, f"tcpping {' '.join(more)} -p {port} {to}; echo code=$?")
        count = re.search(r"(\d+) success, (\d+) failed", said)
        least = re.search(r"jitter = ([\d.]+)/", said)
        return int(said.split("code=")[1]), int(count[1]), int(count[2]), float(least[1]) if least else None, said

    six, four = tcpping("client", b, 8000, "-6", "-c 5"), tcpping("client", address_of("server"), 22, "-4", "-c 5")
    assert six[:3] == four[:3] == (0, 5, 0) and 20 <= six[3] < 30 and 20 <= four[3] < 30, (six, four)
    back = tcpping("server", a, 22, "-6", "-c 5")
    assert back[:3] == (0, 5, 0) and 20 <= back[3] < 30, back
    step(f"tcpping took {six[3]} ms by IPv6, {back[3]} ms the other way, and {four[3]} ms by IPv4")
    for to, port, what in ((b, 81, "a closed port"), ("fd00:23::2", 22, "a router"), ("fd00:2::9999", 22, "an address that nobody has"),
                           ("2606:4700:4700::1111", 443, "the IPv6 internet")):
        r = tcpping("client", to, port, "-6", "-c 2", "-t 8")
        assert r[:3] == (1, 0, 2) and r[4].count("connection error") == 2 and "timeout" not in r[4], (what, r)
    step("tcpping was told about a closed port, a router, an unused address and the internet")
    job = threading.Thread(target=lambda: (time.sleep(4), cli("link", "set", NET, "r1.int2", "down")))
    job.start()
    r = tcpping("client", b, 8000, "-6", "-c 14", "-t 1")
    job.join()
    cli("link", "set", NET, "r1.int2", "up")
    time.sleep(3)
    assert r[0] == 0 and 1 <= r[2] <= 4 and "time=" in r[4].split("---")[0].strip().splitlines()[-1], r
    step(f"a link was cut while tcpping ran: {r[2]} of 14 connections failed, and then it went another way")

    # Tunnels, with IPv6 inside and outside. Their links are found by the addresses of the VMs.
    old = {"client": address_of("client"), "server": address_of("server")}
    new = {"client": a, "server": b}
    keys = {}
    for host in old:
        keys[host] = on(host, "umask 077; wg genkey | tee /etc/wireguard/key | wg pubkey").strip()
        assert keys[host], "wireguard-tools could not be installed"
    for host, other, n in (("client", "server", 1), ("server", "client", 2)):
        said = on(host, f"exec 2>&1; modprobe -a ip_gre ip6_gre wireguard; ip link add gre4 type gre local {old[host]} remote {old[other]} ttl 64; "
                 f"ip addr add fd00:a::{n}/64 dev gre4 nodad; ip link set gre4 up; "
                 f"ip link add gre6 type ip6gre local {new[host]} remote {new[other]} ttl 64; "
                 f"ip addr add fd00:b::{n}/64 dev gre6 nodad; ip addr add 10.99.0.{n}/24 dev gre6; ip link set gre6 up; "
                 f"ip link add wg0 type wireguard; wg set wg0 listen-port 51820 private-key /etc/wireguard/key peer {keys[other]} "
                 f"allowed-ips fd00:c::/64 endpoint '[{new[other]}]:51820'; ip addr add fd00:c::{n}/64 dev wg0 nodad; ip link set wg0 up; wg show")
    for to, what in (("fd00:a::2", "IPv6 in GRE over IPv4"), ("fd00:b::2", "IPv6 in GRE over IPv6"),
                     ("10.99.0.2", "IPv4 in GRE over IPv6"), ("fd00:c::2", "IPv6 in WireGuard over IPv6")):
        out = client(f"ping -c4 -i0.3 -W3 {to} 2>&1")
        assert re.search("[34] received", out), (what, out, said)
        if ":" in to:
            r = tcpping("client", to, 8000, "-6", "-c 3")
            assert r[:3] == (0, 3, 0), (what, r)
        step(what + " worked")


CLOUDS6_TOPOLOGY = """[global]
version=1
name=Clouds with IPv6
[clouds]
clouds|Clouds
-region|aws.us-east-1|address=10.0.1.1/24|address6=fd00:1::1/64|dhcp=server|nat
-region|gcp.us-east1|address=10.0.2.1/24|address6=fd00:2::1/64|dhcp=server|nat
-path|aws.us-east-1|gcp.us-east1|delay=20ms|bandwidth=200mbps|mtu=1400
[hosts]
client|Client
-iface|int1
server|Server
-iface|int1
[test-hosts]
probe|Probe
-iface|int1|address=10.0.1.10/24|address6=fd00:1::10/64
[links]
client.int1|aws.us-east-1.intX
probe.int1|aws.us-east-1.intX
server.int1|gcp.us-east1.intX
[egress]
aws.us-east-1|gcp.us-east1|0.09
aws.us-east-1|aws.us-east-1|0.02
gcp.us-east1|aws.us-east-1|0.11
server.int1|client|1
server.int1|default|2
"""


def clouds6():
    """Two Linux VMs in regions of different clouds, by IPv6."""
    global NET
    NET = "clouds6"
    (HOME / "clouds6.topology").write_text(CLOUDS6_TOPOLOGY)
    cli("net", "start", str(HOME / "clouds6.topology"))
    start_reachable(["client", "server"])

    def on(host, command):
        return ssh_to(host, "sudo bash -c " + shlex.quote(command)).stdout.decode()

    def costs():
        """The IP bytes that were sent for each price."""
        lines = []
        for line in cli("egress", "show", NET).splitlines():
            m = re.match(r"(\S+) +(\S+) +([\d.]+) +([\d.]+) ([kMG]?)B +[\d.]+ USD$", line)
            if m:
                lines.append(((m[1], m[2]), float(m[4]) * {"": 1, "k": 1e3, "M": 1e6, "G": 1e9}[m[5]]))
        return dict(lines)

    address = "for i in $(seq 40); do ip -6 -o addr show scope global -tentative | awk '{print $4}' | cut -d/ -f1 | grep . && break; sleep 0.5; done"
    a, b = on("client", address).split()[0], on("server", address).split()[0]
    assert a.startswith("fd00:1:") and b.startswith("fd00:2:"), (a, b)
    out = on("client", f"ping -c5 -i0.3 {b}; ping -c3 -i0.3 fd00:2::1; ping -c3 -i0.3 fd00:1::1; ping -c2 -i0.3 fd00:1::10")
    least = [float(x) for x in re.findall(r"= ([\d.]+)/", out)]
    assert "ttl=63" in out and len(least) == 4 and all(40 <= x < 50 for x in least[:2]) and all(x < 10 for x in least[2:]), out
    step(f"{a} reached {b} in {least[0]} ms and its gateway in {least[1]} ms, over a path of 20 ms each way")
    out = on("client", f"tracepath -6 -n -m 5 {b}; ping -c1 -W5 fd00:2::9999; ping -c1 -W3 2606:4700:4700::1111; true")
    assert "fd00:1::1" in out and "pmtu 1400" in out and "Address unreachable" in out and "No route" in out, out
    step("tracepath found the MTU of the path, and what does not exist was refused")
    cli("net", "ping", NET, "probe", "gcp.us-east1", "-6", says="Reply from fd00:2::1 in 4")
    cli("net", "ping", NET, "probe", "gcp.us-east1", says="Reply from 10.0.2.1 in 4")
    cli("net", "tcpping", NET, "probe", "server", "22", "-6", says=f"Reply from [{b}]:22 in 4")
    step("a test host reached a gateway by the name of its region, and SSH of a VM by IPv6")

    # The same download by both kinds. Each packet has 1400 bytes, of which IPv6 needs 20 more for its header.
    size = 40_000_000
    on("server", f"head -c {size} /dev/urandom > /tmp/big; cd /tmp; nohup python3 -m http.server --bind :: 8000 >/dev/null 2>&1 & sleep 2")
    want = on("server", "sha256sum /tmp/big | cut -c1-64").strip()
    sent = {}
    for what, to, header in (("IPv6", f"[{b}]", 72), ("IPv4", address_of("server"), 52)):
        cli("egress", "clear", NET)
        assert on("client", f"curl -sS --max-time 50 http://{to}:8000/big | sha256sum | cut -c1-64").strip() == want, what
        time.sleep(0.5)
        now = costs()
        least = size * 1400 / (1400 - header)
        for key in (("gcp.us-east1", "aws.us-east-1"), ("server.int1", "client")):
            assert least * 0.998 <= now[key] < least * 1.05, (what, key, least, now)
        assert 0 < now["aws.us-east-1", "gcp.us-east1"] < size / 10, now  # only acknowledgments
        sent[what] = now["gcp.us-east1", "aws.us-east-1"]
        step(f"a download of {size / 1e6:g} MB by {what} cost {sent[what] / 1e9 * 0.11:.6f} USD for {sent[what] / 1e6:.2f} MB")

    # Within a region, only its own price counts, and the internet still works by IPv4.
    cli("egress", "clear", NET)
    on("client", "ping -c4 -i0.3 fd00:1::10")
    now = costs()
    assert 4 * 104 <= now["aws.us-east-1", "aws.us-east-1"] <= 20 * 104 and ("aws.us-east-1", "gcp.us-east1") not in now, now
    out = on("client", "curl -sS --max-time 20 -o /dev/null -w '%{http_code} %{remote_ip}' http://archive.ubuntu.com/ubuntu/")
    assert int(out.split()[0]) and "." in out.split()[1], out  # whatever it answers
    step("pings within a region cost its own price, and the internet still worked by IPv4")


def streams6():
    """The traffic of test hosts by IPv6, to and from Linux, and through a relay."""
    global NET
    NET = "streams6"
    file = HOME / "streams6.topology"
    file.write_text("""[global]
version=1
[routers]
r1|R1
-iface|a|address=10.0.1.1/24|address6=fd00:1::1/64|dhcp=server
-iface|b|address=10.0.3.1/30|address6=fd00:3::1/64
-iface|w|nat
r2|R2
-iface|a|address=10.0.2.1/24|address6=fd00:2::1/64|dhcp=server
-iface|b|address=10.0.3.2/30|address6=fd00:3::2/64
[switches]
s1|S1
-iface|intX
s2|S2
-iface|intX
[hosts]
client|Client
-iface|int1
server|Server
-iface|int1
[test-hosts]
gen|Generator
-iface|int1|address=10.0.1.10/24|address6=fd00:1::10/64
-send|file|server|tcp|ip=6|total=5mb
-send|packets|server|udp|ip=6|rate=4mbps|total=2mb
-send|pings|server|icmp|ip=6|rate=400kbps|size=500
-send|four|sink|tcp
-send|six|sink|tcp|ip=6
sink|Sink
-iface|int1|address=10.0.2.10/24|address6=fd00:2::10/64
-listen|tcp|5001|start=auto
-listen|udp|5001|start=auto
relay|Relay
-iface|int1|address=10.0.2.11/24|address6=fd00:2::11/64
-forward|tcp|8080|server|80
[links]
relay.int1|s2.intX
r1.a|s1.intX
client.int1|s1.intX
gen.int1|s1.intX
r2.a|s2.intX
server.int1|s2.intX
sink.int1|s2.intX
r1.b|r2.b|mtu=1400
""")
    cli("net", "start", str(file))
    start_reachable(("client", "server"))
    address = "for i in $(seq 40); do ip -6 -o addr show scope global -tentative | awk '{print $4}' | cut -d/ -f1 | grep . && break; sleep 0.5; done"
    a, b = (ssh_to(host, address).stdout.decode().split()[0] for host in ("client", "server"))
    assert a.startswith("fd00:1:") and b.startswith("fd00:2:"), (a, b)
    step(f"both VMs reached by SSH, with {a} and {b}")
    cli("link", "set", NET, "r1.b", "bandwidth=20mbps", "delay=10ms", "loss=1%")

    def listening(code):
        """Python in the server VM, which goes on by itself."""
        return subprocess.Popen(["ssh", "-p", cli("net", "ssh", NET, "server").strip(), "-i", str(HOME / "key"), "-o", "BatchMode=yes",
                                 "-o", "StrictHostKeyChecking=accept-new", "-o", "UserKnownHostsFile=known", "ubuntu@127.0.0.1",
                                 "timeout 50 python3 -c " + shlex.quote("import socket\n" + code)], cwd=HOME, stdout=subprocess.PIPE)

    receiver = listening("s = socket.create_server(('::', 5001), family=socket.AF_INET6); c, who = s.accept(); n = z = 0\n"
                         "while b := c.recv(65536): n += len(b); z += b.count(0)\nprint(n, z, who[0])")
    time.sleep(2)
    cli("traffic", "start", NET, "gen", "file")
    out = receiver.communicate(timeout=55)[0].split()
    assert out == [b"5000000", b"5000000", b"fd00:1::10"], out
    s = stream("file")
    assert s["state"] == "done" and s["again"] > 10, s["text"]
    step("Linux received exactly what a test host sent by TCP, with losses on the way")

    # Linux drops what has a wrong checksum, so all of these were right.
    cli("link", "set", NET, "r1.b", "reset", "bandwidth=20mbps", "delay=10ms")
    receiver = listening("s = socket.socket(socket.AF_INET6, socket.SOCK_DGRAM); s.bind(('::', 5001)); s.settimeout(6); n = z = 0\n"
                         "try:\n  while True: b, who = s.recvfrom(9000); n += 1; z += len(b) + 62\n"
                         "except TimeoutError: print(n, z, who[0])")
    time.sleep(2)
    cli("traffic", "start", NET, "gen", "packets")
    out = receiver.communicate(timeout=30)[0].split()
    sent = re.search(r"gen packets -> .*", cli("traffic", "show", NET))[0]
    print("         " + sent, out)
    # All but the first, which was too big for the way.
    assert len(out) == 3 and int(out[1]) == 2000000 - 1514 and out[2] == b"fd00:1::10", (out, sent)
    cli("traffic", "start", NET, "gen", "pings")
    time.sleep(3)
    cli("traffic", "stop", NET, "gen", "pings")
    lines = cli("traffic", "show", NET)
    m = re.search(r"gen pings -> .*", lines)[0]
    print("         " + m)
    assert "lost 0 of" in m and "(0.000" not in m, m
    step("UDP packets arrived, and pings came back")

    code = ("import socket; c = socket.create_connection(('fd00:2::10', 5001)); c.sendall(bytes(5000000)); c.shutdown(1); print(c.recv(9)); "
            "u = socket.socket(socket.AF_INET6, socket.SOCK_DGRAM); [u.sendto(bytes(1000), ('fd00:2::10', 5001)) for i in range(50)]")
    r = ssh_to("client", "python3 -c " + shlex.quote(code))
    assert r.stdout.strip() == b"b''", r
    time.sleep(1)
    text = cli("traffic", "show", NET)
    print(text)
    assert re.search(rf"sink udp/5001 .*{re.escape(a)}", text), text
    step("a test host took what Linux sent by TCP and UDP")

    # The relay is asked by both kinds. Its packets to the client must get smaller on the way, which the server finds out through it.
    cli("link", "set", NET, "r1.b", "loss=1%")
    ssh_to("server", "head -c 3000000 /dev/urandom > big; sudo systemd-run --unit=web --working-directory=$PWD python3 -m http.server --bind :: 80; sleep 1")
    there = ssh_to("server", "sha256sum < big").stdout
    for to in ("[fd00:2::11]", "10.0.2.11"):
        here = ssh_to("client", f"curl -s --max-time 50 http://{to}:8080/big | sha256sum").stdout
        assert there == here and len(there) > 60, (to, there, here)
    seen = ssh_to("server", "journalctl -u web -o cat").stdout.decode()
    assert "fd00:2::11 - -" in seen and "10.0.2.11 - -" in seen and a not in seen, seen
    out = ssh_to("client", "curl -sS --max-time 5 http://[fd00:2::11]:8081/ 2>&1; echo $?").stdout
    assert out.strip().endswith(b"7"), out
    step("a relay passed on a file between two VMs unchanged, by IPv6 and by IPv4")

    # The larger header leaves less room for data: 1340 and 1360 bytes of each 1414 on the link.
    cli("link", "set", NET, "r1.b", "reset", "bandwidth=20mbps", "delay=10ms")
    rates = {}
    for name, data in (("four", 1360), ("six", 1340)):
        cli("traffic", "start", NET, "gen", name)
        time.sleep(4)
        begin, at = int(cli("traffic", "show", NET).split("packets")[0].split()[-1]), time.monotonic()
        time.sleep(8)
        rates[name] = (int(cli("traffic", "show", NET).split("packets")[0].split()[-1]) - begin) * data * 8 / (time.monotonic() - at) / 1e6
        cli("traffic", "stop", NET, "gen", name)
    print(f"         data by IPv4 {rates['four']:.2f} Mbps, by IPv6 {rates['six']:.2f}")
    assert 18 < rates["six"] < 19.8 and 18 < rates["four"] < 20, rates
    step("TCP by IPv6 used the whole link, like IPv4")


PARTS = {"tcp": tcp, "failures": failures, "firewall": firewall, "firewall6": firewall6, "vlans": vlans, "ipv6": ipv6, "clouds6": clouds6, "streams6": streams6, "routed": routed, "own-dhcp": own_dhcp, "routers": routers, "experiment": experiment, "mtu": mtu}
if len(sys.argv) == 1:
    runs = [subprocess.Popen([sys.executable, __file__, part]) for part in ("routed", "own-dhcp")]
    runs[1].wait()  # makes room in memory for the next two
    runs += [subprocess.Popen([sys.executable, __file__, part]) for part in ("routers", "mtu")]
    runs[0].wait()
    runs.append(subprocess.Popen([sys.executable, __file__, "experiment"]))
    runs[-1].wait()  # this one compares speeds, so it runs alone
    for part in ("failures", "firewall", "firewall6", "vlans", "ipv6", "clouds6", "streams6"):
        runs.append(subprocess.Popen([sys.executable, __file__, part]))
        runs[-1].wait()
    runs.append(subprocess.Popen([sys.executable, __file__, "tcp"]))
    failed = [r.args[-1] for r in runs if r.wait() != 0]
    print("FAILED: " + ", ".join(failed) if failed else "PASSED")
    sys.exit(bool(failed))

PART = sys.argv[1]
HOME = BASE / "runs" / f"net-{PART}"
VMS = ("ada", "web1", "bob", "dhcp-server", "dhcp-client", "walker", "sizer", "jumper", "vm-client", "vm-server")


def stop_all():
    for vm in VMS:
        subprocess.run([str(CLI), "--home", str(HOME), "vm", "stop", vm], capture_output=True)
    for net in ("small-network", "own-dhcp", "routers", "mtu", "jumbo", "tcp", "failures", "firewall", "vlans", "six", "firewall6", "clouds6", "streams6"):
        subprocess.run([str(CLI), "--home", str(HOME), "net", "stop", net], capture_output=True)


if HOME.exists():
    stop_all()
    shutil.rmtree(HOME)
(HOME / "images").mkdir(parents=True)
os.link(IMAGE, HOME / "images" / NAME)
passed = False
try:
    PARTS[PART]()
    passed = True
finally:
    stop_all()
    if passed:
        time.sleep(1)  # for the programs to exit
        shutil.rmtree(HOME)  # after a failure, the logs stay for inspection
