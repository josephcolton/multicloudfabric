# multicloudfabric
Multi-Cloud Fabric for connecting virtual machines.


Licensed under the GNU GPL, version 3 or later.

**Status:** early development. `mcfabric-cli` creates virtual machines and connects them through a network described in a text file. So far this has been tested only on Windows. See [docs/mvp.md](docs/mvp.md) for the plan.

## Build and test

On Windows, this needs MSYS2 (UCRT64 GCC), CMake, Ninja, Python 3 and libslirp (`mingw-w64-ucrt-x86_64-libslirp`). If libslirp is not installed in MSYS2, set `MCF_SLIRP_ROOT` to the folder that holds it. On Linux, this needs GCC, CMake 3.21 or later, Ninja, Python 3 and libslirp 4.7 or later with its development files. On Ubuntu 26.04, install `gcc libc6-dev cmake ninja-build python3 libslirp-dev`, and `qemu-system-x86 qemu-utils` to run VMs. On Alpine, install `gcc musl-dev cmake ninja python3 libslirp-dev`. Then use the `linux` preset instead of `mingw`.

```text
cmake --preset mingw
cmake --build --preset mingw
ctest --preset mingw
```

## Manage virtual machines

Set `MCFABRIC_HOME` to the folder for images and VMs, ideally on a fast disk with plenty of space. Without it, they go in your user data folder. On Windows, `mcfabric-cli` is in `build\mingw`.

```text
mcfabric-cli check                                    # is this computer ready?
mcfabric-cli help                                     # every command
```

Install Ubuntu from an ISO, then reuse it for other VMs:

```text
mcfabric-cli vm create master --iso ubuntu-26.04-live-server-amd64.iso
mcfabric-cli vm start master                          # install in the window, then:
mcfabric-cli vm shutdown master
mcfabric-cli vm eject master
mcfabric-cli image save master ubuntu-server
mcfabric-cli vm create server1 --base ubuntu-server
```

`vm reset server1` returns it to its image. A VM made from an image stores only its changes, so keep the image.

For an Ubuntu cloud image, add `--password`, which sets the password for the user `ubuntu` and gives the VM its own host name. The password is stored unencrypted in the VM's folder, so use one meant only for labs.

Test all of this with `python tests/vm/test_cli.py`. It takes about two minutes.

## Build a network

Describe the network in a [topology file](docs/topology_format.md), such as [small-network.topology](docs/examples/small-network.topology), then plug VMs in at its hosts:

```text
mcfabric-cli net check small-network.topology         # look for mistakes
mcfabric-cli net start small-network.topology
mcfabric-cli net attach small-network server server1  # the VM must be stopped
mcfabric-cli vm start server1
mcfabric-cli net status small-network                 # who is connected, and their addresses
mcfabric-cli net stop small-network
```

The network runs in the background until you stop it. Stopping it is like unplugging every cable: the VMs keep running, and reconnect when it starts again. After editing the file, stop and start the network to apply the changes.

`net detach server1` unplugs a VM and gives it plain internet access.

VMs can reach the internet through a router with a `nat` interface, but not this computer or the network it is on.

Test it with `python tests/vm/test_net.py`, which needs the cloud image described below, about 5 GB of free memory and about 90 seconds.

## Change links and emulate clouds

Links can be changed while they are in use, by naming the host at either end:

```text
mcfabric-cli link set small-network client delay=20ms loss=1%
mcfabric-cli link set small-network client down       # or up, or reset
mcfabric-cli link show small-network                  # settings and frame counts
mcfabric-cli capture start small-network client client.pcap    # open it in Wireshark
mcfabric-cli capture stop small-network client
```

A backbone connects cloud regions, using delays and bandwidths from a metrics file. See [multi-cloud-relay.topology](docs/examples/multi-cloud-relay.topology). To change the path between two regions:

```text
mcfabric-cli path set multi-cloud-relay aws.ap-south-2 gcp.me-central1 rtt=200ms
```

Test it with `python tests/vm/test_clouds.py`, which takes about 90 seconds.

## Test a single cable

This needs QEMU, and the Ubuntu cloud image `ubuntu-26.04-server-cloudimg-amd64.img` in `D:\vm\mcfabric\images` (on Linux, `~/mcfabric-vms/images`).

```text
python tests/vm/two_vms.py            # run the network test
python tests/vm/two_vms.py --keep     # open both machines to use by hand
```
