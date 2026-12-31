#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Measures how closely a link does what it was told to, on MCFabric or Linux Traffic Control.

    python run.py SYSTEM[,SYSTEM...] --probe PROGRAM --out FOLDER [--cli MCFABRIC-CLI]
                  [--rounds 3] [--seconds 4] [--only TEXT]

SYSTEM is mcfabric, netem or tbf. The last two need Linux and root, and only touch a
network namespace of their own. See README.md, and analyze.py for the results.
"""
import argparse
import json
import os
import platform
import random
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SPACE = "mcf-accuracy"
QUEUE_MS = 100  # what MCFabric uses unless told otherwise


def scenario(name, size=1000, pps=1000, delay=0, jitter=0, loss=0, rate=0, seconds=1):
    """delay and jitter in ms, loss in %, rate in Mbps, and seconds as a part of --seconds"""
    return dict(name=name, size=size, pps=pps, delay=delay, jitter=jitter, loss=loss, rate=rate, seconds=seconds)


def filling(rate, share, size=1500):
    return max(1, round(rate * 1e6 * share / 8 / size))


SCENARIOS = [
    *[scenario(f"none-{s}B", size=s) for s in (64, 256, 1500)],
    *[scenario(f"delay-{d}ms", delay=d) for d in (1, 10, 50, 80, 150, 300)],
    # Frames 1 ms apart overtake each other when the jitter is more than that; those 20 ms apart cannot.
    scenario("jitter-50-5ms", delay=50, jitter=5),
    scenario("jitter-50-20ms", delay=50, jitter=20, seconds=5),
    scenario("jitter-50-9ms-sparse", delay=50, jitter=9, pps=50, seconds=3),
    *[scenario(f"loss-{p}%", loss=p, pps=5000) for p in (1, 5, 10)],
    # More than fits, and then somewhat less than that.
    *[scenario(f"rate-{r}mbps-full", rate=r, size=1500, pps=filling(r, 1.2)) for r in (1, 10, 50, 100, 500, 1000)],
    *[scenario(f"rate-{r}mbps-80%", rate=r, size=1500, pps=filling(r, 0.8)) for r in (10, 100)],
    scenario("rate-10mbps-64B-full", rate=10, size=64, pps=filling(10, 1.2, 64)),
    scenario("all-80ms-10ms-1%-50mbps", delay=80, jitter=10, loss=1, rate=50, size=1500, pps=filling(50, 0.8)),
]


def run(*command, **options):
    done = subprocess.run([str(c) for c in command], capture_output=True, text=True, **options)
    if done.returncode:
        raise SystemExit(f"failed: {' '.join(map(str, command))}\n{done.stdout}{done.stderr}")
    return done.stdout


class McFabric:
    def __init__(self, arguments):
        self.cli = [arguments.cli, "--home", str(arguments.out.resolve() / "home")]
        self.about = {}

    def open(self):
        run(*self.cli, "net", "start", HERE / "link.topology")
        place = Path(self.cli[2]) / "networks" / "link"
        self.ends = ["wire", place / "a.int1.sock", place / "b.int1.sock"]

    def set(self, s):
        run(*self.cli, "link", "set", "link", "a.int1", f"delay={s['delay']}ms", f"jitter={s['jitter']}ms", f"loss={s['loss']}%",
            f"bandwidth={s['rate']}mbps" if s["rate"] else "bandwidth=unlimited")

    def close(self):
        subprocess.run([*map(str, self.cli), "net", "stop", "link"], capture_output=True)


class TrafficControl:
    def __init__(self, arguments, kind):
        self.kind = kind
        self.about = {"tc": run("tc", "-V").strip()}

    def open(self):
        self.close()
        run("ip", "netns", "add", SPACE)
        run("ip", "-n", SPACE, "link", "add", "lab-a", "type", "veth", "peer", "name", "lab-b")
        for end in ("lab-a", "lab-b"):
            run("ip", "netns", "exec", SPACE, "sysctl", "-qw", f"net.ipv6.conf.{end}.disable_ipv6=1")
            run("ip", "-n", SPACE, "link", "set", end, "mtu", "1500", "up")
        self.ends = ["packet", "lab-a", "lab-b"]

    def set(self, s):
        tc = ["ip", "netns", "exec", SPACE, "tc", "qdisc"]
        subprocess.run([*tc, "del", "dev", "lab-a", "root"], capture_output=True)
        # The queue of netem also holds the frames that are on their way.
        held = s["rate"] * 1e6 / 8 / s["size"] * (QUEUE_MS + s["delay"] + s["jitter"]) / 1000 if s["rate"] else 1e6
        if self.kind == "tbf":
            run(*tc, "add", "dev", "lab-a", "root", "tbf", "rate", f"{s['rate']}mbit", "burst", "3028", "latency", f"{QUEUE_MS}ms")
            return
        command = [*tc, "add", "dev", "lab-a", "root", "netem", "limit", max(32, round(held))]
        if s["delay"]:
            command += ["delay", f"{s['delay']}ms"] + ([f"{s['jitter']}ms"] if s["jitter"] else [])
        if s["loss"]:
            command += ["loss", f"{s['loss']}%"]
        if s["rate"]:
            command += ["rate", f"{s['rate']}mbit"]
        run(*command)

    def close(self):
        subprocess.run(["ip", "netns", "del", SPACE], capture_output=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("systems")
    p.add_argument("--probe", required=True, type=Path)
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--cli", type=Path)
    p.add_argument("--rounds", type=int, default=3)
    p.add_argument("--seconds", type=float, default=4)
    p.add_argument("--only", default="")
    p.add_argument("--label", default="", help="added to the names of the systems, such as -windows")
    a = p.parse_args()
    a.probe, a.cli = a.probe.resolve(), a.cli and a.cli.resolve()
    a.out.mkdir(parents=True, exist_ok=True)
    systems = {k: McFabric(a) if k == "mcfabric" else TrafficControl(a, k) for k in a.systems.split(",")}
    (a.out / f"about{a.label}.json").write_text(json.dumps({
        "system": platform.platform(), "processor": platform.processor(), "cores": os.cpu_count(), "started": time.strftime("%Y-%m-%d %H:%M"),
        "seconds": a.seconds, "rounds": a.rounds, **{k: v for s in systems.values() for k, v in s.about.items()}}, indent=1))
    for number in range(a.rounds):
        order = [(k, s) for s in SCENARIOS if a.only in s["name"] for k in systems if k != "tbf" or (s["rate"] and not s["delay"])]
        random.Random(number).shuffle(order)  # so that nothing else on the computer favors one of them
        for kind, s in order:
            system, folder = systems[kind], a.out / (kind + a.label) / str(number)
            folder.mkdir(parents=True, exist_ok=True)
            system.open()
            try:
                system.set(s)
                count = max(10, round(s["pps"] * s["seconds"] * a.seconds))
                inside = ["ip", "netns", "exec", SPACE] if kind != "mcfabric" else []
                said = run(*inside, a.probe, *system.ends, s["size"], round(1e9 / s["pps"]), count, round(400 + s["delay"] + s["jitter"]), folder / (s["name"] + ".csv"))
            finally:
                system.close()
            print(number, kind, s["name"], said.strip(), flush=True)
    shutil.rmtree(a.out / "home", ignore_errors=True)
    (a.out / "scenarios.json").write_text(json.dumps(SCENARIOS, indent=1))


if __name__ == "__main__":
    sys.exit(main())
