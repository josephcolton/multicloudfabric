#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""NAT experiment: two VMs on different subnets use the internet via nat-probe.

    python experiments/nat/run.py path/to/nat-probe
"""
import hashlib
import json
import os
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

WINDOWS = os.name == "nt"
BASE = Path("D:/vm/mcfabric") if WINDOWS else Path.home() / "mcfabric-vms"
IMAGE = BASE / "images" / "ubuntu-26.04-server-cloudimg-amd64.img"
URL = "https://cloud-images.ubuntu.com/releases/26.04/release/" + IMAGE.name
SIZE = 30_000_000  # bytes downloaded by each VM, compared with the local copy
QEMU = Path("C:/Program Files/qemu" if WINDOWS else "/usr/bin")
EXE = ".exe" if WINDOWS else ""

GUEST = r"""#!/bin/bash
exec >/dev/ttyS1 2>&1
me=$1; other=$2
check() { local name=$1; shift; if out=$("$@" 2>&1); then echo "$name: ok $out"; else echo "$name: FAILED $out"; fi; }
dns() { getent ahostsv4 archive.ubuntu.com | head -1 | grep . ; }
subnet() { for i in $(seq 40); do ping -c1 -W1 $other >/dev/null && break; done
  ping -c5 -i0.2 $other | grep -oE 'ttl=[0-9]+|[0-9]+ received' | sort -u | xargs; }
# Both VMs use source port 40000 to the same server at the same time.
download() { set -o pipefail; curl -4sSL --max-time 60 --local-port 40000-40001 -r 0-$((SIZE-1)) -w '%{stderr}%{speed_download}' URL | sha256sum | cut -c1-64; }
# Many source addresses at once: 6 per VM, then 30 per VM.
many() { local n=$1 net=${me%.*} dev start=$(date +%s%N); dev=$(ip -o route get $other | grep -oP 'dev \K\S+')
  for i in $(seq 101 $((100+n))); do ip addr replace $net.$i/24 dev $dev; done
  codes=$(for i in $(seq 101 $((100+n))); do curl -4sS --max-time 20 --interface $net.$i -o /dev/null -w '%{http_code}:%{errormsg}\n' -I http://archive.ubuntu.com/ubuntu/dists/resolute/Release 2>/dev/null & done | sort | uniq -c | xargs)
  echo "[$codes] $(( ($(date +%s%N)-start)/1000000 )) ms"; [[ $codes == "$n 200:" ]]; }
blocked() { ! timeout 4 bash -c "echo > /dev/tcp/$1/$2"; }
check dns dns
check subnet subnet
check download download
check many-6 many 6
sleep 3
check many-30 many 30
check apt bash -c 'apt-get update 2>&1 | tail -1 | grep -v Err'
check icmp bash -c 'ping -c3 -W2 1.1.1.1 | grep " 3 received"'
check host-blocked blocked 10.0.2.2 LISTEN
check private-blocked blocked 192.168.255.1 80
echo END
""".replace("SIZE", str(SIZE)).replace("URL", URL)


def seed(folder, name, number, listen):
    me, other = f"10.{number}.0.10", f"10.{3 - number}.0.10"
    folder.mkdir(parents=True)
    script = GUEST.replace("LISTEN", str(listen))
    user = {"password": "ubuntu", "chpasswd": {"expire": False},
            "write_files": [{"path": "/opt/test.sh", "content": script}],
            "runcmd": [["bash", "/opt/test.sh", me, other]]}
    net = {"version": 2, "ethernets": {"lan": {
        "match": {"macaddress": f"52:54:00:00:01:0{number}"},
        "addresses": [me + "/24"], "nameservers": {"addresses": ["10.0.2.3"]},
        "routes": [{"to": "default", "via": f"10.{number}.0.1"}]}}}
    for file, text in {"user-data": "#cloud-config\n" + json.dumps(user),
                       "meta-data": json.dumps({"instance-id": name, "local-hostname": name}),
                       "network-config": json.dumps(net)}.items():
        (folder / file).write_text(text, encoding="utf-8", newline="\n")


def main():
    import socket
    listener = socket.create_server(("127.0.0.1", 0))  # must stay unreachable
    run = BASE / "runs" / "nat"
    if run.exists():
        shutil.rmtree(run)
    with open(IMAGE, "rb") as f:
        expected = hashlib.sha256(f.read(SIZE)).hexdigest()
    flags = subprocess.CREATE_NEW_PROCESS_GROUP if WINDOWS else 0
    probe = subprocess.Popen([os.path.abspath(sys.argv[1])], stdout=subprocess.PIPE, text=True,
                             creationflags=flags)
    vms = []
    results = {}
    try:
        ports = probe.stdout.readline().split()[1:]
        for n in (1, 2):
            name = "vm-" + "ab"[n - 1]
            home = run / name
            seed(home / "seed", name, n, listener.getsockname()[1])
            subprocess.run([QEMU / f"qemu-img{EXE}", "create", "-q", "-f", "qcow2",
                            "-F", "qcow2", "-b", str(IMAGE), str(home / "disk.qcow2")], check=True)
            vms.append(subprocess.Popen([
                QEMU / f"qemu-system-x86_64{EXE}", "-machine", "q35", "-smp", "2", "-m", "1024",
                "-accel", "whpx" if WINDOWS else "kvm", "-display", "none", "-monitor", "none",
                "-drive", f"file={(home / 'disk.qcow2').as_posix()},format=qcow2,if=virtio",
                "-drive", f"file.driver=vvfat,file.dir={(home / 'seed').as_posix()},"
                          "file.label=CIDATA,format=raw,if=virtio,read-only=on",
                "-netdev", f"stream,id=n,server=off,addr.type=inet,addr.host=127.0.0.1,addr.port={ports[n - 1]}",
                "-device", f"virtio-net-pci,netdev=n,mac=52:54:00:00:01:0{n}",
                "-serial", f"file:{(home / 'console.log').as_posix()}",
                "-serial", f"file:{(home / 'result.log').as_posix()}",
            ], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=open(home / "qemu.log", "w")))
        deadline = time.monotonic() + 100
        while time.monotonic() < deadline and len(results) < 2:
            time.sleep(1)
            for name in ("vm-a", "vm-b"):
                log = run / name / "result.log"
                text = log.read_text(errors="replace") if log.exists() else ""
                if "END" in text:
                    results[name] = text
        for name in ("vm-a", "vm-b"):
            log = run / name / "result.log"
            text = log.read_text(errors="replace") if log.exists() else "(nothing)"
            print(f"== {name}\n{text.strip()}")
            print("download checksum", "matches" if expected in text else "DOES NOT MATCH")
        listener.setblocking(False)
        try:
            listener.accept()
            print("PROBLEM: a VM reached a service on the host")
        except BlockingIOError:
            print("no VM reached the host's private service")
    finally:
        for p in vms:
            p.kill()
            p.wait()
        probe.send_signal(signal.CTRL_BREAK_EVENT if WINDOWS else signal.SIGINT)
        print("== router\n" + probe.communicate(timeout=10)[0])


main()
