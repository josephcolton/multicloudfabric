#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Measures Linux Traffic Control inside an Ubuntu virtual machine, as run.py does outside one.

    python in_vm.py --image UBUNTU-CLOUD-IMAGE --probe LINUX-PROBE --cli MCFABRIC-CLI --out FOLDER
                    [--rounds 3] [--seconds 4] [--cpus 4]

The probe must be built for Linux with -static. The files go in and out on a USB drive.
"""
import argparse
import os
import shutil
import subprocess
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SCRIPT = """#!/bin/bash
mkdir -p /usb; mount /dev/disk/by-label/MCFABRIC /usb || poweroff
exec >/usb/vm.log 2>&1
mkdir /root/a; cp /usb/* /root/a; cd /root/a; chmod +x probe
if ! modprobe sch_netem; then apt-get update -qq; apt-get install -y -qq linux-modules-extra-$(uname -r); modprobe sch_netem; fi
modprobe sch_tbf
uname -a; cat /sys/devices/system/clocksource/clocksource0/current_clocksource
sleep 20
python3 run.py netem,tbf --probe probe --out out --rounds ROUNDS --seconds SECONDS --label=-vm && cp -r out /usb/ && echo MEASURED
exec >/dev/null 2>&1
cd /; umount /usb; poweroff
"""


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("image", "probe", "cli", "out"):
        p.add_argument("--" + name, required=True, type=Path)
    p.add_argument("--rounds", type=int, default=3)
    p.add_argument("--seconds", type=float, default=4)
    p.add_argument("--cpus", type=int, default=4)
    a = p.parse_args()
    home, stick = a.out.resolve() / "vm-home", a.out.resolve() / "stick"
    for folder in (home / "images", stick):
        folder.mkdir(parents=True)
    os.link(a.image, home / "images" / "ubuntu.img")
    shutil.copy(a.probe, stick / "probe")
    shutil.copy(HERE / "run.py", stick)

    def cli(*command):
        done = subprocess.run([str(a.cli.resolve()), "--home", str(home), *command], capture_output=True, text=True, encoding="utf-8")
        if done.returncode:
            raise SystemExit(f"{command}: {done.stdout}{done.stderr}")
        return done.stdout

    cli("vm", "create", "measure", "--base", "ubuntu.img", "--memory", "2048", "--cpus", str(a.cpus), "--password", "ubuntu")
    try:
        script = SCRIPT.replace("ROUNDS", str(a.rounds)).replace("SECONDS", str(a.seconds))
        (home / "vms" / "measure" / "seed" / "user-data").write_text(script, newline="\n")
        cli("vm", "usb", "plug", "measure", str(stick))
        cli("vm", "start", "measure", "--headless")
        while "running" in cli("vm", "list"):
            time.sleep(5)
        cli("vm", "usb", "unplug", "measure", "--keep")
        log = stick / "vm.log"
        if not log.exists() or "MEASURED" not in log.read_text(errors="replace"):
            raise SystemExit(f"the measurement failed; see {stick} and {home}")
        shutil.copy(log, a.out)
        shutil.copytree(stick / "out", a.out, dirs_exist_ok=True)
    finally:
        subprocess.run([str(a.cli.resolve()), "--home", str(home), "vm", "stop", "measure"], capture_output=True)
    cli("vm", "delete", "measure", "--yes")
    (home / "images" / "ubuntu.img").unlink()
    shutil.rmtree(home)
    shutil.rmtree(stick)
    print("done")


if __name__ == "__main__":
    main()
