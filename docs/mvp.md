# MCFabric MVP

**Status:** draft, 2026-12-21

This document defines the first usable version of MCFabric. The [development guide](development_guide.md) describes the long-term design; where the two differ about what comes first, this document wins. The file format is defined in [topology_format.md](topology_format.md).

## Purpose

MCFabric runs QEMU virtual machines on one computer and connects them through an emulated network. It has two uses:

1. **Teaching.** Students learning to configure Linux clients and servers build a small network, change things, and test them. The focus is the client/server relationship, not configuring routers and switches.
2. **Research.** Emulate the network between cloud regions with realistic latency, bandwidth and loss, then test overlays and tunnels built inside the VMs.

## The MVP is done when both scenarios work

### Scenario 1: small LAN

Using [`small-lan.topology`](examples/small-lan.topology):

- [ ] One Ubuntu Desktop and two Ubuntu Server VMs, created from shared base images, start and attach to `client`, `server` and `other`.
- [ ] Each VM gets its address by DHCP, and `server` always gets `192.168.0.10`.
- [ ] The client reaches a service on the server, such as a web server.
- [ ] VMs can install packages from the internet through the router's `nat` interface.
- [ ] With `dhcp=off`, a DHCP server running in one of the VMs serves the others.
- [ ] All three VMs run together on a laptop with 16 GB of memory, with a web browser open.
- [ ] Shutting down one VM does not affect the others or the network.
- [ ] A broken VM can be reset to its original state without affecting the others.

### Scenario 2: multi-cloud relay

Using [`multi-cloud-relay.topology`](examples/multi-cloud-relay.topology):

- [ ] A ping from `source` to `dest` shows about 150 ms, plus measured baseline overhead.
- [ ] Pings from `source` to `relay` and from `relay` to `dest` show about 50.6 ms and 2.0 ms, plus overhead.
- [ ] A ping to another region's gateway shows that region's latency, even with no VM there.
- [ ] A tunnel from `source` to `dest` through `relay` works, and takes about 52.6 ms plus overhead.
- [ ] GRE and WireGuard tunnels both work. Packets too large for the path are handled correctly.
- [ ] Measured throughput between two regions respects the configured bandwidth.
- [ ] Changing a number and rerunning needs only a text edit or one command.

"Overhead" is measured first, with the same VMs and no impairment, and reported alongside the results.

## In scope

**Virtual machines**
- Create VMs from a base image, using shared base disks to save space. Clones get new MAC addresses.
- Install a VM from an installer ISO, such as Ubuntu Desktop or Server, and turn the installed VM into a base image.
- Start, shut down, force-stop, reset to original, and delete.
- Set memory, CPU count and network cards.
- A console window for each VM.

**Network**
- Load and validate topology files, with clear errors that give the line number.
- Switches, router interfaces, DHCP with reservations, DNS forwarding, and basic NAT through the computer's own internet connection.
- NAT needs to support at least 16 VMs using the internet at once per running topology.
- Backbones with regions, metrics files, `-path` settings, and optional `nat`.
- Link delay, jitter, loss and bandwidth, all adjustable while running.
- Links that can be taken down and brought back up.
- Forwarding of every IPv4 protocol, with a 1500-byte MTU and correct "fragmentation needed" replies.
- Packet capture on a link, in a format Wireshark can open.

**Control**
- A command-line tool, backed by a background process that keeps the network running.
- A setup check that detects missing QEMU or disabled virtualization and explains how to fix it. It tests by briefly starting QEMU with acceleration, because the Windows feature settings can be misleading.

**Platforms**
- Windows 11 and Linux, both x86-64. Development is Windows-first, and both are tested.

**Computer requirements**
- Student labs must fit a laptop with 16 GB of memory. Two setups matter: one Ubuntu Desktop with one Server (first classes), and one Desktop with two Servers (later classes, for example with Ansible). Planning target: 4 GB for Desktop and 2 GB for each Server, so 6 GB and 8 GB in total. These are estimates to check by measurement.
- MCFabric warns before starting VMs that need more memory than is free.
- Research topologies may assume more memory.
- Students are not expected to set latency or bandwidth. Links work with no settings.

## Not in the MVP

| Later | Why it can wait |
|---|---|
| Graphical interface | Next after the MVP, and needed before general classroom use. It depends on a working core. |
| Lab packaging, submission and automatic checks | Belongs with the classroom release. |
| Multiple connected routers with automatic routing | Neither scenario needs it. |
| Python API and experiment runner | Scripts can call the command-line tool until then. |
| Choosing which network adapter NAT uses | The computer's default connection is enough. |
| Formal comparison with Linux Traffic Control | Needed before publishing results, not before using the tool. |

Not planned for the first release: Apple Silicon or other non-x86-64 computers, VLANs, IPv6 routing, and networks spanning several computers.

## Build order

Each step ends with something that can be demonstrated.

1. **Two VMs talking.** Two Linux VMs with static addresses, started by script, ping each other through the engine on Windows, then on Linux.
2. **VM management.** Create, clone, start, stop and reset VMs from the command line, with consoles and the setup check.
3. **Small LAN.** Topology loader, switches, router interfaces, DHCP, DNS and NAT. *Scenario 1 passes.* Students could try it at this point, from the command line.
4. **Multi-cloud.** Link settings, backbones, metrics files and capture. *Scenario 2 passes.*

NAT will use libslirp. An [experiment](../experiments/nat/README.md) showed it serving two subnets at once on Windows; Linux is still to be tested.

## Command-line sketch

Names are provisional.

```text
mcfabric-cli check
mcfabric-cli image add ubuntu.qcow2
mcfabric-cli vm create server1 --base ubuntu.qcow2 --memory 2048
mcfabric-cli vm reset server1
mcfabric-cli validate small-lan.topology
mcfabric-cli start small-lan.topology
mcfabric-cli attach small-lan server.int1 server1
mcfabric-cli link set small-lan client.int1 --delay 20ms --loss 1%
mcfabric-cli path set multi-cloud-relay aws.ap-south-2 gcp.me-central1 --rtt 200ms
mcfabric-cli capture start small-lan client.int1 --output client.pcapng
mcfabric-cli stop small-lan
```

An interface belongs to only one link, so naming either end is enough to identify the link.

## Open questions

1. VMs made from a saved installation keep its host name and machine ID. What should MCFabric change for each new VM, and what should students do themselves?
2. Which Ubuntu release do classes use?
3. Should MCFabric supply the Desktop and Server base images, or explain how to make them?
4. How are VM-to-host attachments saved? A small text file in the same style as the topology file is the likely answer.
5. What do students submit for a lab? This shapes the classroom release, not the MVP.
