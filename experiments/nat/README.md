# NAT experiment

**Question:** can libslirp give VMs on several subnets internet access through one router that we control, without administrator rights?

**Answer:** yes, on Windows. Use libslirp for the MVP.

## Method

`nat_probe.c` is a throwaway router with two subnets, one Ubuntu VM on each. It forwards internet traffic to libslirp without changing the guests' addresses. libslirp uses ARP to ask who owns each guest address, and the router answers for all of them. `run.py` starts the VMs and runs the checks on both at the same time.

## Results

Windows 11, libslirp 4.9.1, QEMU 11.2.0-rc4, 2026-12-22.

| Check | Result |
|---|---|
| DNS through libslirp | Works |
| Traffic between subnets | Works, routed directly, not sent through NAT |
| 30 MB HTTPS download on both VMs at once, from the same local ports | Checksums match; about 9 to 12 MB/s each over three runs. The host alone reached about 11 MB/s in one download. |
| `apt-get update` | Works |
| Ping to an internet address | Works |
| 60 guest addresses at once (30 per VM), one short request each | All answered in under 0.5 s |
| Service on the host's `127.0.0.1` | Not reachable from the VMs |
| Private addresses outside the lab | Blocked by our router, not by libslirp |

An early version of the many-address check failed because the web server refused the page it asked for. NAT was not at fault.

## What this means for MCFabric

- One libslirp instance per running topology can serve all of its subnets.
- MCFabric's router must do its own filtering of private addresses.
- The router should answer DNS on its own address, as the format spec says, and pass queries to libslirp's DNS address. The experiment pointed the VMs at libslirp's address directly.
- libslirp needs GLib and a few smaller libraries, which the Windows package must include. Their licenses must be listed.

## Not tested

- Linux.
- Many VMs downloading heavily at once, or long-running connections.
- Changing networks, sleep, or a VPN while VMs are running.
- Choosing a specific network adapter, which is planned for after the MVP.

## Run it again

Needs the libslirp development files; this run used the MSYS2 package unpacked into `D:\vm\mcfabric\deps\root`. From the project folder, in Git Bash:

```sh
R=/d/vm/mcfabric/deps/root/ucrt64
export PATH=$R/bin:/c/msys64/ucrt64/bin:$PATH
gcc -std=gnu17 -O2 -D_WIN32_WINNT=0x0A00 -Isource -isystem $R/include \
    experiments/nat/nat_probe.c source/network/transport/frame_stream.c \
    source/platform/net.c -L$R/lib -lslirp -lws2_32 -o build/nat-probe.exe
python experiments/nat/run.py build/nat-probe.exe
```

MSYS2 may also have a `python`; the script needs the Windows one.
