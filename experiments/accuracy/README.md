# How accurate are links?

This measures how closely a link does what it was told to: its delay, jitter, loss and rate. It measures MCFabric and Linux Traffic Control (`tc`) in the same way.

**Traffic Control is not the standard here.** It has errors of its own, so agreeing with it would prove nothing. Each system is compared with its settings: for every frame, the time at which an ideal link would deliver it is worked out from when it was sent.

## How it works

`probe.c` sends numbered frames into one end of a link and receives them at the other. Both ends are in one program, so there is only one clock. Neither end ever sleeps. It connects to MCFabric as two QEMU virtual machines would, and to Traffic Control through a pair of virtual Ethernet interfaces.

The operating system sometimes stops the probe itself. The probe notices when that happens at the receiving end, and those frames are left out of the delays and counted separately.

- `run.py` measures every scenario, in random order and several times.
- `in_vm.py` does the same with Traffic Control inside an Ubuntu virtual machine.
- `analyze.py` compares the results with an ideal link.
- `stall.c` only watches the clock, to see how often a system stops a busy program.

## Results of 2026-12-30

All on one computer (Intel Core i7-12700, Windows 11), with MCFabric 0.2.1 (and the version after it for [jitter](#jitter)), three rounds of 4 seconds, and 1,000 frames per second for the delays:

- **MCFabric, Windows:** as most people use it.
- **MCFabric, Linux** and **netem, Linux:** in WSL 2, with Linux 6.18.
- **netem, VM:** Traffic Control in an Ubuntu 26.04 virtual machine that MCFabric runs on Windows, with Linux 7.0.

[summary.csv](summary.csv) has all scenarios.

### Delay

How much later than on an ideal link frames arrive, in ms, with a delay of 80 ms:

| System | Median | 99% are within | 99.9% are within | Worst | Later than 1 ms |
|---|---|---|---|---|---|
| MCFabric, Linux | 0.004 | 0.059 | 0.144 | 0.487 | 0.00% |
| netem, Linux | 0.005 | 0.051 | 0.118 | 0.441 | 0.00% |
| MCFabric, Windows | 0.012 | 1.640 | 5.520 | 7.574 | 2.06% |
| netem, VM | 0.014 | 0.305 | 3.079 | 7.012 | 0.36% |

MCFabric is not less accurate with longer delays: its median error is the same from 1 to 300 ms.

**The late frames come with Windows.** The same MCFabric has almost none on Linux, and Traffic Control has them too in a virtual machine on Windows. Windows stops any busy program now and then: `stall.c`, which uses neither MCFabric nor a network, was stopped for longer than 0.2 ms about 250 times in 15 seconds on Windows, and about 50 times on Linux. On another run it was 140 times on Windows. A higher priority for MCFabric did not clearly help. Whether MCFabric can avoid some of these stops is not known yet.

Without any settings, a frame takes 0.03 ms through MCFabric on Windows and 0.05 ms on Linux. Traffic Control takes 0.001 ms, because it is inside the kernel.

### Rate

With 20% more traffic than fits, as the error of the rate that arrived:

| Rate | MCFabric, Windows | MCFabric, Linux | netem, Linux | tbf, Linux | netem, VM | tbf, VM |
|---|---|---|---|---|---|---|
| 10 Mbps | 0.000% | 0.000% | -0.001% | -0.001% | -0.007% | -0.080% |
| 100 Mbps | 0.000% | 0.000% | 0.000% | -0.019% | -0.004% | -2.564% |
| 1 Gbps | -0.261% | 0.000% | 0.000% | -0.521% | -0.007% | -9.084% |

`tbf` is the other way to limit the rate in Traffic Control, here with a burst of two full frames. It also lets a frame through at once when the link was idle, without the time that sending it takes: 1.2 ms too early for 1,500 bytes at 10 Mbps. A larger burst would make it reach high rates more closely, and be early more often.

### Loss

With 1%, 5% and 10%, from 60,000 frames each, every system lost what it should within the 95% confidence interval.

### Jitter

With 50 ms and a jitter of 20 ms, frames should take from 30 to 70 ms, each time in between being as likely. Here with 1,000 frames per second:

| | Mean | Spread (sd) | Frames that overtook another |
|---|---|---|---|
| Ideal | 50.0 | 11.5 | |
| MCFabric, Windows | 50.3 | 11.5 | 0% |
| MCFabric, Linux | 50.1 | 11.6 | 0% |
| MCFabric 0.2.1 and older | 63.0 | 3.8 | 0% |
| netem, Linux | 50.0 | 11.5 | 80% |

**netem draws a new delay for every frame**, so frames that follow each other closely arrive in another order. On real paths, that is rare within one connection.

**MCFabric lets the delay wander** between its limits, slowly enough that no frame catches up with the one before it. Frames close together have similar delays, and frames that are further apart than twice the jitter have unrelated ones. A paper that uses jitter should say which kind it was.

MCFabric 0.2.1 and older drew a new delay for every frame, and held frames back to keep them in order. That made the mean longer and the spread smaller. netem does the same once it also has a rate: with 80 ms, 10 ms of jitter and 50 Mbps, its mean was 88.9 ms, where 80.2 ms is right. MCFabric now gives 80.5 ms.

The MCFabric measurements with jitter were repeated after this change, with 20 seconds a round for 20 ms of jitter. A wandering delay needs longer runs than independent ones for its mean to settle: over a few seconds, it can be a millisecond or two off.

## Limits

- One computer, with other programs open. WSL 2 is itself a virtual machine, so Traffic Control may do better on a computer that runs Linux directly.
- No processor load was added on purpose. Windows results differ from run to run.
- This is the link alone. Traffic between virtual machines also passes QEMU and the network card and system of each one.
- Runs are short. For a paper, use `--seconds 60 --rounds 5` or more, on the computer that the experiments use.

## Do it again

Windows, in the MSYS2 UCRT64 shell, after building MCFabric:

```sh
gcc -O2 -std=gnu17 -D_WIN32_WINNT=0x0A00 -Isource experiments/accuracy/probe.c build/mingw/libmcfabric.a -lws2_32 -lbcrypt -lwinmm -o probe.exe
python experiments/accuracy/run.py mcfabric --probe probe.exe --cli build/mingw/mcfabric-cli.exe --out results --label=-windows
```

Linux, as root because of Traffic Control, which only gets a network namespace of its own. The folder must be on a Linux file system:

```sh
gcc -static -O2 -std=gnu17 -Isource experiments/accuracy/probe.c build/linux/libmcfabric.a -lm -lpthread -o probe
modprobe -a sch_netem sch_tbf
python3 experiments/accuracy/run.py mcfabric,netem,tbf --probe probe --cli build/linux/mcfabric-cli --out results --label=-linux
```

Then `python experiments/accuracy/analyze.py results`, which needs numpy. Put the folders of all systems in one folder to compare them.
