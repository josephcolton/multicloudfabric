#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Starts two Ubuntu VMs joined by mcf-wire and tests the network between them.

    python tests/vm/two_vms.py            run the test, then stop the VMs
    python tests/vm/two_vms.py --keep     open both VMs in windows to use by hand

The VMs have no other network. Their disks are thrown away on the next run.
"""
import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WINDOWS = os.name == "nt"
IMAGE = "ubuntu-26.04-server-cloudimg-amd64.img"
VMS = {"vm-a": ("10.0.0.1", "52:54:00:00:00:0a"),
       "vm-b": ("10.0.0.2", "52:54:00:00:00:0b")}
MEGABYTES = 200

# Runs inside vm-a. Results go to the second serial port, which the host logs.
# The first is unsuitable: the login prompt disconnects anything else using it.
GUEST_TEST = r"""#!/bin/bash
exec >/dev/ttyS1 2>&1
echo "MCF begin"
for i in $(seq 90); do ping -c1 -W1 10.0.0.2 >/dev/null && break; done
ping -c 50 -i 0.2 10.0.0.2 | sed 's/^/MCF ping /'
ping -c 5 -i 0.2 -M do -s 1472 10.0.0.2 | sed 's/^/MCF full /'
python3 - <<'PY'
import hashlib, os, socket, time
block = os.urandom(1 << 20)
for attempt in range(60):
    try:
        s = socket.create_connection(("10.0.0.2", 5000), 5)
        break
    except OSError:
        time.sleep(1)
s.settimeout(120)
h = hashlib.sha256()
start = time.monotonic()
for i in range(MEGABYTES):
    s.sendall(block)
    h.update(block)
s.shutdown(socket.SHUT_WR)
reply = s.makefile().read().strip()
seconds = time.monotonic() - start
print("MCF tcp", "match" if reply == h.hexdigest() else "MISMATCH",
      round(MEGABYTES * 8 * 1.048576 / seconds), "Mbps")
PY
echo "MCF end"
""".replace("MEGABYTES", str(MEGABYTES))

# Runs inside vm-b: replies with the checksum of whatever it receives.
GUEST_SERVER = r"""import hashlib, socket
s = socket.create_server(("", 5000))
while True:
    c, _ = s.accept()
    h = hashlib.sha256()
    while data := c.recv(1 << 16):
        h.update(data)
    c.sendall(h.hexdigest().encode())
    c.close()
"""


def find_program(name, folder):
    path = shutil.which(name) or shutil.which(name, path=folder)
    if not path:
        sys.exit(f"{name} not found on PATH or in {folder}")
    return path


def write_seed(folder, name, address, mac):
    """Settings that cloud-init applies when the VM first boots."""
    folder.mkdir(parents=True)
    test = name == "vm-a"
    script, content = (("/opt/mcf-test.sh", GUEST_TEST) if test
                       else ("/opt/mcf-server.py", GUEST_SERVER))
    run = (["bash", script] if test else
           ["systemd-run", "--unit=mcf-server", "python3", script])
    user = {
        # A throwaway login for test VMs, which no other machine can reach.
        "password": "ubuntu", "chpasswd": {"expire": False}, "ssh_pwauth": False,
        "write_files": [{"path": script, "content": content}],
        "runcmd": [run],
    }
    network = {"version": 2, "ethernets": {"lan": {
        "match": {"macaddress": mac}, "addresses": [address + "/24"],
        # Without this, Ubuntu waits two minutes at boot for internet access.
        "optional": True}}}
    # JSON is valid YAML, which is what cloud-init reads.
    files = {"user-data": "#cloud-config\n" + json.dumps(user),
             "meta-data": json.dumps({"instance-id": name, "local-hostname": name}),
             "network-config": json.dumps(network)}
    for file, text in files.items():
        (folder / file).write_text(text, encoding="utf-8", newline="\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--vm-dir", type=Path, default=Path(
        "D:/vm/mcfabric" if WINDOWS else Path.home() / "mcfabric-vms"))
    parser.add_argument("--build-dir", type=Path,
                        default=ROOT / "build" / ("mingw" if WINDOWS else "linux"))
    parser.add_argument("--accel", default="whpx" if WINDOWS else "kvm")
    parser.add_argument("--memory", type=int, default=1024, help="MB per VM")
    parser.add_argument("--timeout", type=int, default=300, help="seconds")
    parser.add_argument("--keep", action="store_true",
                        help="open the VMs in windows and leave them running")
    args = parser.parse_args()

    folder = "C:/Program Files/qemu" if WINDOWS else "/usr/bin"
    qemu = find_program("qemu-system-x86_64", folder)
    qemu_img = find_program("qemu-img", folder)
    wire_exe = args.build_dir / ("mcf-wire.exe" if WINDOWS else "mcf-wire")
    image = args.vm_dir / "images" / IMAGE
    for path in (wire_exe, image):
        if not path.exists():
            sys.exit(f"missing: {path}")

    run = args.vm_dir / "runs" / "two-vms"
    if run.exists():
        shutil.rmtree(run)  # only ever holds this script's own files
    run.mkdir(parents=True)

    processes = []
    try:
        flags = subprocess.CREATE_NEW_PROCESS_GROUP if WINDOWS else 0
        wire = subprocess.Popen([str(wire_exe)], stdout=subprocess.PIPE,
                                text=True, creationflags=flags)
        processes.append(wire)
        ports = wire.stdout.readline().split()[1:]
        if len(ports) != 2:
            sys.exit("mcf-wire did not start")

        started = time.monotonic()
        for (name, (address, mac)), port in zip(VMS.items(), ports):
            write_seed(run / name / "seed", name, address, mac)
            disk = run / name / "disk.qcow2"
            # A small disk that stores only changes from the shared image.
            subprocess.run([qemu_img, "create", "-q", "-f", "qcow2", "-F", "qcow2",
                            "-b", str(image), str(disk)], check=True)
            log = open(run / name / "qemu.log", "w")
            processes.append(subprocess.Popen([
                qemu, "-name", name, "-machine", "q35", "-accel", args.accel,
                "-smp", "2", "-m", str(args.memory),
                "-drive", f"file={disk.as_posix()},format=qcow2,if=virtio",
                "-drive", f"file.driver=vvfat,file.dir={(run / name / 'seed').as_posix()},"
                          "file.label=CIDATA,format=raw,if=virtio,read-only=on",
                "-netdev", "stream,id=lan,server=off,addr.type=inet,"
                           f"addr.host=127.0.0.1,addr.port={port}",
                "-device", f"virtio-net-pci,netdev=lan,mac={mac}",
                "-serial", f"file:{(run / name / 'console.log').as_posix()}",
                "-serial", f"file:{(run / name / 'result.log').as_posix()}",
                "-monitor", "none", "-display", "gtk" if args.keep else "none",
            ], stdin=subprocess.DEVNULL, stdout=log, stderr=log))
        print(f"VMs starting (logs in {run})", flush=True)

        result_log = run / "vm-a" / "result.log"
        text = ""
        while "MCF end" not in text:
            if time.monotonic() - started > args.timeout:
                print(f"FAILED: no result within {args.timeout} s; see logs in {run}")
                return 1
            for p in processes:
                if p.poll() is not None:
                    print(f"FAILED: a program stopped early; see logs in {run}")
                    return 1
            time.sleep(1)
            if result_log.exists():
                text = result_log.read_text(encoding="utf-8", errors="replace")
        print(f"finished {time.monotonic() - started:.0f} s after starting the VMs\n")

        lines = [x.strip() for x in re.findall(r"MCF (?:ping|full|tcp) .*", text)]
        for line in lines:
            if re.search(r"transmitted|rtt|tcp", line):
                print(line[4:])
        result = "\n".join(lines)
        ok = (re.search(r"ping .*\b50 received", result) and
              re.search(r"full .*\b5 received", result) and "tcp match" in result)
        print("\nPASSED" if ok else "\nFAILED")

        if args.keep:
            print("\nLog in as ubuntu / ubuntu. "
                  "Shut both VMs down when finished, or press Ctrl+C here.", flush=True)
            try:
                # Each VM is independent: one stopping leaves the other running.
                running = dict(zip(VMS, processes[1:]))
                while running and wire.poll() is None:
                    time.sleep(1)
                    for name in [n for n, p in running.items() if p.poll() is not None]:
                        del running[name]
                        print(f"{name} stopped", flush=True)
            except KeyboardInterrupt:
                pass
        return 0 if ok else 1
    finally:
        # The VMs' disks are disposable, so they can simply be switched off.
        for p in processes[1:]:
            p.kill()
            p.wait()
        if processes:
            wire = processes[0]
            if wire.poll() is None:
                wire.send_signal(signal.CTRL_BREAK_EVENT if WINDOWS else signal.SIGINT)
            try:
                print("\nmcf-wire totals:\n" + wire.communicate(timeout=10)[0].strip())
            except subprocess.TimeoutExpired:
                wire.kill()


if __name__ == "__main__":
    sys.exit(main())
