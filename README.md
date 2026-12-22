# multicloudfabric
Multi-Cloud Fabric for connecting virtual machines.


Licensed under the GNU GPL, version 3 or later.

**Status:** early development. So far, two QEMU virtual machines can be joined by a virtual network cable (`mcf-wire`). See [docs/mvp.md](docs/mvp.md) for the plan.

## Build and test

On Windows, this needs MSYS2 (UCRT64 GCC), CMake, Ninja and Python 3. On Linux, use the `linux` preset instead of `mingw`.

```text
cmake --preset mingw
cmake --build --preset mingw
ctest --preset mingw
```

## Try it with two virtual machines

This needs QEMU, and the Ubuntu cloud image `ubuntu-26.04-server-cloudimg-amd64.img` in `D:\vm\mcfabric\images` (on Linux, `~/mcfabric-vms/images`).

```text
python tests/vm/two_vms.py            # run the network test
python tests/vm/two_vms.py --keep     # open both machines to use by hand
```
