#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Runs the same test under different link conditions, without stopping anything.

For each condition, this changes one link of a running network, runs a test in one
VM by SSH, and saves the result. The network and the VMs stay on throughout.

    python link_sweep.py                       # uses the settings below
    python link_sweep.py --runs 5 --test "wrk -t2 -c50 -d10s http://{server}/"

Before the first time:

1. Start the network and its VMs:

       mcfabric-cli net start small-network.topology
       mcfabric-cli net start-vms small-network

2. In both VMs:  sudo apt install openssh-server iperf3

3. Let this computer log in without a password. Make a key with "ssh-keygen", then
   add the line in its .pub file to ~/.ssh/authorized_keys in both VMs.

Results go in a new folder: summary.csv, which a spreadsheet can open, and the full
output of every test. Only iperf3's results are read for the summary. For another
program, read them in the function "measure".
"""
import argparse
import csv
import json
import shutil
import subprocess
import sys
import time
from pathlib import Path

# --- Change these to suit your experiment -------------------------------------
NETWORK = "small-network"  # as in "mcfabric-cli net status"
LINK = "client"            # the link to change, named by the host at either end
CLIENT = "client"          # the host that runs the test
SERVER = "server"          # the host that it tests
USER = "ubuntu"            # who to log in as, in both VMs
RUNS = 3                   # how often to repeat the test under each condition
SETTLE = 1                 # seconds to wait after a change
PREPARE = "pgrep -x iperf3 >/dev/null || iperf3 -s -D"  # once, on the server
TEST = "iperf3 -c {server} -t 10 -J"  # {server} becomes the server's address
CONDITIONS = [             # each one starts from the topology file's settings
    "",
    "delay=10ms",
    "delay=50ms",
    "delay=50ms loss=1%",
    "delay=50ms jitter=5ms",
    "bandwidth=10mbps",
    "bandwidth=10mbps delay=50ms loss=1%",
]
# ------------------------------------------------------------------------------


def measure(output):
    """Finds the numbers for the summary in what the test printed."""
    try:
        end = json.loads(output)["end"]
        return {"mbps": round(end["sum_received"]["bits_per_second"] / 1e6, 3),
                "retransmits": end["sum_sent"].get("retransmits", "")}
    except (ValueError, KeyError, TypeError):
        return {}


p = argparse.ArgumentParser(description="Runs a test under different link conditions.")
p.add_argument("--network", default=NETWORK)
p.add_argument("--link", default=LINK)
p.add_argument("--client", default=CLIENT)
p.add_argument("--server", default=SERVER)
p.add_argument("--user", default=USER)
p.add_argument("--key", help="the private key file, if it is not one that ssh finds itself")
p.add_argument("--runs", type=int, default=RUNS)
p.add_argument("--prepare", default=PREPARE)
p.add_argument("--test", default=TEST)
p.add_argument("--condition", action="append", help="such as \"delay=20ms loss=1%%\", or \"reset\" for the topology file's settings; may be repeated")
p.add_argument("--results", help="the folder to make; default: results-DATE-TIME")
p.add_argument("--cli", default="mcfabric-cli", help="where mcfabric-cli is")
p.add_argument("--home", help="MCFabric's folder, if it is not the usual one")
args = p.parse_args()

program = shutil.which(args.cli)
if not program:
    sys.exit("mcfabric-cli was not found. Give its place with --cli.")
if not shutil.which("ssh"):
    sys.exit("ssh was not found. On Windows, add the optional feature 'OpenSSH Client'.")
folder = Path(args.results or time.strftime("results-%Y%m%d-%H%M%S")).resolve()
folder.mkdir(parents=True)


def mcfabric(*words, check=True):
    r = subprocess.run([program, *(["--home", args.home] if args.home else []), *words],
                       capture_output=True, text=True, encoding="utf-8")
    if check and r.returncode:
        sys.exit(r.stderr.strip())
    return r


def in_vm(port, command, seconds=None):
    """Runs a command in a VM. Its own folder keeps the list of known VMs, because
    another VM may use the same port tomorrow."""
    key = ["-i", str(Path(args.key).resolve()), "-o", "IdentitiesOnly=yes"] if args.key else []
    return subprocess.run(
        ["ssh", "-p", port, *key, "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "-o", "LogLevel=ERROR",
         "-o", "StrictHostKeyChecking=accept-new", "-o", "UserKnownHostsFile=known_hosts",
         "-o", "ServerAliveInterval=15", f"{args.user}@127.0.0.1", command],
        cwd=folder, stdin=subprocess.DEVNULL, capture_output=True, text=True, encoding="utf-8",
        errors="replace", timeout=seconds)


def connect(host):
    """Waits until a host's VM can be reached, and returns the port for it."""
    deadline = time.monotonic() + 180
    while True:
        r = mcfabric("net", "ssh", args.network, host, check=False)
        if r.returncode == 0:
            port = r.stdout.strip()
            r = in_vm(port, "true", 30)
            if r.returncode == 0:
                return port
        if time.monotonic() > deadline or "Permission denied" in r.stderr:
            sys.exit(f"Cannot log in to {host}: {r.stderr.strip()}")
        time.sleep(2)


def address(host):
    for line in mcfabric("net", "status", args.network).stdout.splitlines():
        if line.startswith((host + ".", host + " ")):
            return line.split()[-1]
    sys.exit(f"There is no host {host} in {args.network}.")


client, server = connect(args.client), connect(args.server)
test = args.test.replace("{server}", address(args.server))
if args.prepare:
    r = in_vm(server, args.prepare, 60)
    if r.returncode:
        sys.exit(f"Preparing the server failed: {r.stderr.strip()}")

failed = 0
try:
    with open(folder / "summary.csv", "w", newline="", encoding="utf-8") as f:
        table = csv.writer(f)
        table.writerow(["test", "condition", "run", "ok", "seconds", "mbps", "retransmits"])
        number = 0
        for condition in CONDITIONS if args.condition is None else args.condition:
            mcfabric("link", "set", args.network, args.link, "reset", *condition.split())
            time.sleep(SETTLE)
            for run in range(1, args.runs + 1):
                number += 1
                began = time.monotonic()
                r = in_vm(client, test)
                took = time.monotonic() - began
                (folder / f"{number:03}.txt").write_text(r.stdout + r.stderr, encoding="utf-8")
                found = measure(r.stdout) if r.returncode == 0 else {}
                failed += r.returncode != 0
                table.writerow([number, condition or "as in the file", run, "yes" if r.returncode == 0 else "no",
                                f"{took:.1f}", found.get("mbps", ""), found.get("retransmits", "")])
                f.flush()
                print(f"{condition or 'as in the file':40} run {run}: "
                      + ("failed" if r.returncode else f"{found['mbps']} Mbps" if "mbps" in found else f"{took:.1f} s"),
                      flush=True)
finally:
    mcfabric("link", "set", args.network, args.link, "reset", check=False)
print(f"The results are in {folder}")
sys.exit(f"{failed} tests failed; see their files there." if failed else 0)
