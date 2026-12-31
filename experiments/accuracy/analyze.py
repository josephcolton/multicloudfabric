#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compares what run.py measured with an ideal link, which is worked out for each frame.

    python analyze.py FOLDER          (needs numpy)

No system counts as right: each is compared with what it was told to do.
"""
import csv
import json
import math
import sys
from pathlib import Path

import numpy as np

MS = 1e6


def wilson(lost, n, z=1.96):
    p, d = lost / n, 1 + z * z / n
    half = z * math.sqrt(p * (1 - p) / n + z * z / 4 / n / n) / d
    return (p + z * z / 2 / n) / d - half, (p + z * z / 2 / n) / d + half


def ideal(sent, accepted, s):
    """When a link with this rate and delay would deliver each frame that it accepted."""
    if not s["rate"]:
        return sent + s["delay"] * MS
    due, free, takes = np.empty(len(sent)), 0.0, s["size"] * 8e3 / s["rate"]
    for i, (t, ok) in enumerate(zip(sent, accepted)):
        start = max(t, free)
        due[i] = start + takes
        if ok:
            free = due[i]
    return due + s["delay"] * MS


def measure(runs, s):
    r = {"frames": sum(len(x) for x in runs)}
    late, delays, lost, rates, behind, passed, unseen = [], [], 0, [], [], 0, []
    for x in runs:
        _, sent, arrived, order, away = x.T
        ok = arrived >= 0
        lost += int((~ok).sum())
        late.append((arrived - ideal(sent, ok, s))[ok] / MS)
        unseen.append(away[ok] / MS)
        delays.append((arrived - sent)[ok] / MS)
        behind.append((x[:, 1] - x[:, 0]) / MS)
        o = order[ok]
        passed += int((o < np.maximum.accumulate(o)).sum())
        t = np.sort(arrived[ok])
        k = len(t) // 5  # after the queue has filled
        rates.append((len(t) - 1 - k) * s["size"] * 8e3 / (t[-1] - t[k]))
    late, delays, behind, unseen = map(np.concatenate, (late, delays, behind, unseen))
    # The probe itself was stopped by the system just then, so these say nothing about the link.
    r["probe stopped %"] = 100 * float((unseen > 0.2).mean())
    late, delays = late[unseen <= 0.2], delays[unseen <= 0.2]
    r["lost %"] = 100 * lost / r["frames"]
    r["lost low"], r["lost high"] = (100 * x for x in wilson(lost, r["frames"]))
    for name, q in (("median", 50), ("p95", 95), ("p99", 99), ("p99.9", 99.9)):
        r["late " + name] = float(np.percentile(late, q))
    r["late max"], r["late min"] = float(late.max()), float(late.min())
    r["over 1 ms %"] = 100 * float((late > 1).mean())
    r["mean delay"], r["sd delay"] = float(delays.mean()), float(delays.std())
    r["low delay"], r["high delay"] = float(np.percentile(delays, 0.1)), float(np.percentile(delays, 99.9))
    r["mbps"] = float(np.mean(rates))
    r["overtook %"] = 100 * passed / max(1, len(late))
    r["sender p99 late"] = float(np.percentile(behind, 99))
    return r


def table(title, columns, rows):
    print(f"\n### {title}\n")
    print("| " + " | ".join(columns) + " |")
    print("|" + "---|" * len(columns))
    for row in rows:
        print("| " + " | ".join(row) + " |")


def main():
    out = Path(sys.argv[1])
    scenarios = json.loads((out / "scenarios.json").read_text())
    systems = sorted(d.name for d in out.iterdir() if d.is_dir() and d.name != "home")
    results = {}
    for s in scenarios:
        for k in systems:
            files = sorted((out / k).glob(f"*/{s['name']}.csv"))
            if files:
                results[k, s["name"]] = measure([np.loadtxt(f, delimiter=",", skiprows=1, ndmin=2) for f in files], s)
    pick = lambda test: [(s, k, results[k, s["name"]]) for s in scenarios if test(s) for k in systems if (k, s["name"]) in results]
    n = lambda x, d=3: f"{x:.{d}f}"
    table("How late frames are, in ms", ["scenario", "system", "median", "p95", "p99", "p99.9", "worst", "later than 1 ms", "lost", "probe stopped"],
          [[s["name"], k, *(n(r["late " + q]) for q in ("median", "p95", "p99", "p99.9", "max")), n(r["over 1 ms %"], 2) + "%", n(r["lost %"], 2) + "%", n(r["probe stopped %"], 2) + "%"]
           for s, k, r in pick(lambda s: not s["jitter"] and not s["loss"] and "full" not in s["name"])])
    table("Jitter, in ms. Ideal: uniform, so the mean is the delay and the spread is jitter / √3", ["scenario", "system", "mean", "spread (sd)", "ideal spread", "0.1% to 99.9%", "overtaken"],
          [[s["name"], k, n(r["mean delay"], 2), n(r["sd delay"], 2), n(s["jitter"] / math.sqrt(3), 2), f"{n(r['low delay'], 1)} to {n(r['high delay'], 1)}", n(r["overtook %"], 1) + "%"]
           for s, k, r in pick(lambda s: s["jitter"])])
    table("Loss", ["scenario", "system", "lost", "95% confidence", "frames"],
          [[s["name"], k, n(r["lost %"], 2) + "%", f"{n(r['lost low'], 2)} to {n(r['lost high'], 2)}%", str(r["frames"])] for s, k, r in pick(lambda s: s["loss"])])
    table("Rate, with 20% more traffic than fits", ["scenario", "system", "Mbps", "error", "mean delay, ms", "sender late, p99 ms"],
          [[s["name"], k, n(r["mbps"]), f"{100 * (r['mbps'] / s['rate'] - 1):+.3f}%", n(r["mean delay"], 1), n(r["sender p99 late"])] for s, k, r in pick(lambda s: "full" in s["name"])])
    with open(out / "summary.csv", "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["system", "scenario", *next(iter(results.values()))])
        w.writerows([k, s, *r.values()] for (k, s), r in results.items())


if __name__ == "__main__":
    main()
