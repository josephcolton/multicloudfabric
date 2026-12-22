# multicloudfabric
Multi-Cloud Fabric for connecting virtual machines.


Licensed under the GNU GPL, version 3 or later.

**Status:** early development. `mcfabric-cli` creates and runs virtual machines, and `mcf-wire` joins two of them with a virtual network cable. The two are not connected yet: VMs made with `mcfabric-cli` have internet access but cannot reach each other. See [docs/mvp.md](docs/mvp.md) for the plan.

## Build and test

On Windows, this needs MSYS2 (UCRT64 GCC), CMake, Ninja and Python 3. On Linux, use the `linux` preset instead of `mingw`.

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

## Connect two virtual machines

This needs QEMU, and the Ubuntu cloud image `ubuntu-26.04-server-cloudimg-amd64.img` in `D:\vm\mcfabric\images` (on Linux, `~/mcfabric-vms/images`).

```text
python tests/vm/two_vms.py            # run the network test
python tests/vm/two_vms.py --keep     # open both machines to use by hand
```
