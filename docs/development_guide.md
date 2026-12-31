# Multi-Cloud Fabric (MCFabric)
## Development and architecture guide

**Repository:** `multicloudfabric`  
**Application:** MCFabric (Multi-Cloud Fabric)  
**Document:** `docs/development_guide.md`  
**Status:** Engineering specification, v0.2 — 2026-12-21  
**See also:** [`mvp.md`](mvp.md) (first version scope and order) and [`topology_format.md`](topology_format.md) (topology files). Those documents take precedence over this one. "MVP" here means the scope in `mvp.md`.

> Design real virtual networks, attach real virtual machines, and control the conditions under which they communicate.

## 1. Project mission and decisions

MCFabric is an open-source desktop virtualization and network emulation platform. It combines general-purpose QEMU virtual machine management with a visual, centrally managed network fabric. It has two primary uses. **Teaching:** students learning to configure Linux clients and servers build small networks and test their configurations; they do not configure routers and switches beyond addresses and subnets. **Research:** emulated cloud regions with realistic latency, bandwidth and loss, for testing overlays and tunnels built inside the VMs. Everything runs on one computer; real clouds are not involved. It also suits software testing and ordinary VM use. It extends the conceptual direction of MultiCloudSim, which used Python and Linux Traffic Control (TC) to manipulate network behavior. MCFabric processes actual guest Ethernet frames and runs real operating systems and applications; it is not merely a mathematical simulator.

### 1.1 Confirmed requirements

Treat these as product requirements, not optional agent suggestions.

- **Windows and Linux are both first-class host platforms. Development is Windows-first:** the project owner develops on Windows. Every release milestone must include Windows testing; Linux is continuously tested, not a future port.
- Use QEMU for VM execution; provide an integrated VM configuration and lifecycle manager usable without the advanced topology designer.
- Implement the native, cross-platform network engine in C17. No mandatory Linux infrastructure VM, Linux namespace, WSL installation, or custom Windows kernel driver for isolated networks.
- Build the desktop interface in Qt 6, visually distinct from proprietary applications but with the familiar interaction pattern of a graphical drag-and-drop network laboratory.
- Users place logical routers, switches and hosts on a map; connect them with links; assign VMs to hosts after designing the topology.
- LANs have unique, non-overlapping subnets. The subnet and the DHCP on/off setting belong to the router interface (or backbone region) serving the LAN, not to the switch. Guests may use static addresses, and DHCP can be off so that students can run their own server.
- Topologies are defined in hand-editable text files (`topology_format.md`). The GUI reads and writes the same files and preserves comments.
- A backbone object emulates the network between cloud regions, from one or several clouds, using existing `.metrics` files. It always uses the direct path between two regions. MCFabric has no knowledge of overlays, which run inside the VMs.
- Logical routers forward actual traffic and automatically calculate paths centrally using a shortest-path-first approach; users do not configure individual routing protocols.
- A router interface or backbone region can provide external NAT, performed there only and never at interior routers. The MVP uses the host's default connection; a dropdown to select a physical host interface follows later.
- Each virtual link supports bandwidth, one-way latency, jitter and packet loss in both directions. Unconfigured links introduce no intentional impairment. Shared links limit aggregate traffic, not each individual connection.
- Provide CLI, Python API, unattended/headless operation, experiment management, packet capture and live statistics.
- Validate the network engine against Linux TC/netem and controlled reference measurements.
- Independent, modular components allow multiple coding agents to implement work packages in parallel. GUI is not required to run the core.
- Release under the GPL, version 3 or later (see `LICENSE`); source files carry the identifier `SPDX-License-Identifier: GPL-3.0-or-later`; ensure dependencies and packaging respect their respective licenses.

### 1.2 Proposed engineering decisions (change with documented rationale)

| Area | Initial choice |
|---|---|
| Core/network/VM orchestration | C17, portable C APIs |
| GUI | C++17 or C++20, Qt 6 Widgets; QGraphicsScene/QGraphicsView canvas. Chosen over SDL3 because the application is mostly forms, tables, dialogs and text, and needs keyboard and screen-reader support, none of which SDL3 provides ready-made |
| Async I/O | libuv plus platform-specific adapters as necessary |
| VM backend | External QEMU processes, QMP and qemu-img |
| Native accelerators | WHPX (Windows), KVM (Linux), TCG fallback explicitly labeled |
| Initial supported architecture | x86-64 host and guest; additional architectures later |
| Network attachment | QEMU stream/socket Ethernet backend on loopback; one connection per NIC |
| NAT backend | libslirp, shown to work with multiple internal subnets on Windows (`experiments/nat/README.md`). MVP: host default connection. Later: interface selection, with its own proof of concept |
| Persistence | Topologies: text format in `topology_format.md`. VM settings: a short text file, `vm.conf`. Experiments and the internal API: versioned JSON. UTF-8, atomic updates; optional SQLite statistics/index cache |
| Control | Local authenticated service/IPC, JSON requests/events; Python client and CLI |
| Build | CMake + CTest, Ninja, pinned dependencies, Windows GCC (MSYS2 UCRT64) first, matching the owner's existing setup, and Linux GCC/Clang; keep code MSVC-compatible where practical |
| Packaging | Windows installer/portable distribution and Linux packages; no bundled proprietary firmware without permission |
| License | GPL-3.0-or-later (decided); review dependencies before release |
| Routing | IPv4 first, hop count or explicit positive link cost, deterministic tie-break; IPv6 later |
| File extensions | `.topology` and `.metrics` (text); `vm.conf` (text) in each VM's folder; `.mcfexp` (JSON) |

**Scope boundary:** MCFabric does not recreate Cisco IOS, implement OSPF/BGP, emulate every commercial networking device, write a new hypervisor, or guarantee hard-real-time scheduling. The first release supports x86-64 hosts only; Apple Silicon is unsupported because it cannot be tested. Switches have VLANs with 802.1Q tags, but no spanning tree. Full VirtualBox appliance parity, GPU acceleration, live migration, IPv6 routing, containers, remote physical hosts, and distributed multi-host fabrics are later extensions. Do not promise an exact VirtualBox feature equivalent.

## 2. User experience

### 2.1 Workspaces

1. **Machines:** create, import, clone, configure, start, pause, resume, restart, gracefully shut down, force-stop with confirmation, and manage snapshots of VMs. Show state, OS, RAM, CPU, storage and connected topology.
2. **Networks:** graphical topology designer, saved network library, device palette, property inspector and validation panel.
3. **Monitor:** per-link and per-device throughput, latency configuration, queue occupancy, drops by reason, routes, DHCP leases, NAT status, interface status and capture controls.
4. **Experiments:** assign machines, set up initial state, time-vary network conditions, repeat parameter sweeps, capture and export results.

Use original icons/art and distinct visual design. Keep the canvas central and provide pan, zoom, selection, multi-select, snap-to-grid, drag, undo/redo, fit-to-view, keyboard shortcuts, names and optionally link labels. Make status and failures distinguishable without relying only on color. Provide context menus and accessible keyboard equivalents.

### 2.2 Core workflow

- Create a topology, place router R1 and R2, switches S1 and S2, hosts H1 and H2.
- Connect H1–S1–R1–R2–S2–H2.
- Give R1's LAN interface `10.1.0.1/24` and R2's `10.2.0.1/24`; enable DHCP independently on each.
- Set R1–R2 to 50 Mbps, 80 ms one-way delay, 10 ms jitter, 1% loss. Leave other links unconfigured.
- Add a NAT interface to R1 for internet access, or leave it out to keep the lab isolated.
- Create two Linux VMs, attach their virtual NICs to H1/H2, launch, obtain DHCP leases, ping and run iperf3.
- Edit permitted link settings while traffic flows, capture at a chosen link, inspect the routes, export experiment results.
- Save topology independently of VMs; reuse it with different machines.

A host icon is a virtual Ethernet attachment location, not a VM. Empty hosts are valid draft objects; the network design and VM library have independent IDs. Allow attaching multiple NICs of one VM to distinct host ports (MVP can restrict one NIC per host until port support is complete). Prevent accidental duplicate attachment of one NIC.

### 2.3 Property panels

- Host: name, VM/NIC dropdown, connection state, MAC display and learned IPs.
- Switch: name, attached ports and forwarding table.
- Router: name, interface addresses and subnets, DHCP enable/pool/reservations/leases/DNS per interface, NAT interface, routing costs and table.
- Backbone: regions with their address, DHCP and NAT settings; metrics file; per-pair overrides.
- Link: name, endpoints, active/down state, symmetric/asymmetric toggle, per-direction bandwidth, delay, jitter, loss, queue capacity and cost; capture button and counters.
- Exit (later than MVP): host interface selector, observed address, route status, NAT state, outbound policy, inbound port forwarding (advanced), exit priority and warnings.
- VM: hardware tabs and capability-aware settings; never display unsupported features as working.

Drafts may be incomplete. Starting requires validation of topology, resource availability, routing safety, DHCP, and selected external interfaces. Cosmetic edits do not restart machines.

## 3. Architecture

```mermaid
flowchart TD
  GUI[Qt 6 desktop] --> CTL[Local control API / mcfabricd]
  CLI[mcfabric-cli] --> CTL
  PY[Python mcfabric package] --> CTL
  CTL --> TOPO[Topology and routing control plane]
  CTL --> VM[VM lifecycle and storage manager]
  CTL --> EXP[Experiment scheduler]
  TOPO --> ENG[C17 Ethernet data plane]
  EXP --> ENG
  EXP --> VM
  VM --> Q[QEMU processes / QMP]
  Q <-->|Framed Ethernet on loopback| ENG
  ENG --> NAT[Exit-specific NAT adapter]
  NAT --> NIC[Selected host interface]
  ENG --> CAP[Capture and metrics]
  CTL --> STORE[Versioned configuration and results]
```

The control plane validates topology revisions and computes routes. The data plane processes actual Ethernet frames through switches, router interfaces and shared link queues. Internal packet processing never takes a shortcut through the host OS routing table or QEMU's default NAT. QEMU NICs attach to MCFabric ports; independent QEMU user networking is an alternative **only outside** designed fabrics.

A proposed local daemon, `mcfabricd`, owns fabric runtime state, QEMU process monitoring, leases, timers and captures. It must continue running when GUI closes; explicit stop terminates only resources it owns. Use opaque handles with reference counts or single ownership. Single event-loop ownership initially; scale after profiling. Configuration changes stage, validate, commit and atomically publish an immutable revision. Never expose partially updated forwarding tables. On failure retain previous working configuration and return a structured error.

### 3.1 Host portability

| Capability | Windows-first path | Linux path |
|---|---|---|
| VM acceleration | WHPX, check host capability before start | KVM, check /dev/kvm access |
| Fallback | TCG only with user-visible notice/opt-in | TCG same policy |
| Async socket/process/timer | libuv + Win32 adapters | libuv + POSIX adapters |
| Monotonic time | QPC or validated libuv high-resolution clock | CLOCK_MONOTONIC or libuv |
| Interface discovery | IP Helper API, stable adapter GUID/LUID and addresses | netlink/getifaddrs, interface index/name with revalidation |
| Exit binding | Native socket source/interface policy, verified through NIC captures | Source/interface policy sockets, capability-aware |
| Local control IPC | User-restricted named pipe or authenticated loopback | User-restricted Unix socket or authenticated loopback |
| State directory | User-selected workspace, default LocalAppData | XDG state/data directories |
| Packaging | GCC (MSYS2 UCRT64) x64, Windows 11 initial baseline | x86-64 Linux with documented tested distributions |

No Windows GUI dependency in engine. Isolate all OS operations behind interfaces; POSIX-only networking must never appear in common code. Avoid shell command strings; spawn via argv and platform quoting routines. Test paths with spaces, Unicode, drive letters and long filenames. Handle Windows firewall, sleep/wake, NIC address changes, and VM child processes. Use Linux CI in addition to local Windows tests; no WSL dependency for runtime.

## 4. Topology data model and validity

### 4.1 Entities

- Topology: format version and display name. Device names are the stable IDs and are unique within a file. Canvas positions are GUI metadata and must not clutter the hand-edited sections.
- Network: device objects, link objects, routing policy and seed.
- Host: one or more Ethernet ports; detached/assigned NIC reference.
- Switch: ports and LAN ID. It has no subnet settings.
- Router: interfaces, unique MAC/IP per L3 segment, per-interface DHCP and NAT settings; forwarding table generated by control plane.
- Backbone: regions, each acting as a LAN with its own gateway, and a directional policy for every ordered pair of regions.
- Link: exactly two ports, full-duplex with independent queues, administrative up/down, cost and impairment settings. Identified by either endpoint, since an interface belongs to only one link. No self-link.
- VM definition: hardware, disk references, NIC IDs, MACs, desired networking mode, not topology coordinates.
- Assignment: topology host port ↔ VM ID/NIC ID; separate from portable network template.
- Experiment: topology ID/revision, VM definitions/snapshot references, assignments, timeline, seed, repetitions, captures and result policy.

Supported initial link combinations: host–switch, switch–router, host–backbone region. Router–router follows the MVP. A direct switch–switch connection can be added as a later extension representing the **same** LAN, not two differently subnetted switches. Reject L2 cycles initially rather than creating broadcast storms; implement spanning tree or explicit loop controls only if later required. Router cycles are valid and necessary for alternate paths. MVP allows one attached router per switch LAN; redundant gateways/multiple attached routers can follow with explicitly defined gateway choice.

Unique CIDRs means no overlapping networks, including nested prefixes and transit/exit pools. Validate DHCP range lies inside subnet, excludes gateway/network/broadcast/reservations; require usable host addresses. Detect duplicate MAC/IP declarations, missing endpoints and unsupported interface modes. External subnet overlap: warn and reject ambiguous configurations unless a tested explicit policy exists.

LAN gateway addresses come from the topology file (the GUI may suggest the first usable IP). When router–router links are added, automatically allocate transit /30 networks from a reserved configurable non-overlapping pool, and persist allocations to keep repeat runs stable. Router and region MAC addresses are derived from interface names as defined in `topology_format.md`. Keep transit and internal IPv4 addresses independent of outgoing host adapters. Host default gateway is the locally attached logical router. Unattached LANs work locally without a gateway. Never advertise a nonexistent gateway.

### 4.2 Topology files

Topologies use the text format in [`topology_format.md`](topology_format.md). Examples: [`small-lan.topology`](examples/small-lan.topology) for teaching and [`multi-cloud-relay.topology`](examples/multi-cloud-relay.topology) for research.

The loader converts files to one internal model, which is also what the JSON API exposes. Internally, rates are **bits per second**, packet loss is a fraction from 0 to 1, delays are integer microseconds and queue limits are integer microseconds of waiting time. Conversion is explicit: 1 Mbps = 1,000,000 bps; 1 ms = 1,000 us; 1% = 0.01. Round-trip delays are halved for each direction.

Omitted settings: rate unlimited, delay/jitter/loss zero, finite queue limit (100 ms of traffic per direction unless `queue` is set; see the decisions in `mvp.md`). Unknown format versions reject clearly. Errors give the file and line number. Save via temporary file + atomic replace and backup, with platform-specific durability, and keep the user's comments and ordering. Paths are relative to the topology file. VM attachments are stored separately, and a missing VM is reported as unresolved, not silently replaced.

## 5. Network data plane

### 5.1 Ethernet transport

Each VM NIC connects to an engine-owned loopback listener; QEMU uses a tested socket/stream network backend. Example template (not a complete launch command):

```text
-device virtio-net-pci,netdev=nic0,mac=52:54:00:12:34:56
-netdev stream,id=nic0,server=off,addr.type=inet,addr.host=127.0.0.1,addr.port=<assigned-port>
```

Validate the precise wire framing on the pinned QEMU release (historically a 32-bit network-byte-order length prefix for stream Ethernet), including fragmented reads, concatenated frames, backpressure and reconnect. Do not mistake TCP stream reads for whole packets. Bound frame length and buffered bytes before allocation. Read/write asynchronously, support partial I/O and suppress avoidable small-write coalescing if supported. Disable guest offloads that produce frames the MVP cannot model; document MTU, Ethernet overhead and lack of real NIC FCS/preamble. Initially standard Ethernet/1500 IP MTU. Reject or count unsupported jumbo/VLAN traffic, never truncate silently. Bind local only; allocate port before starting VM. Raw QEMU stream protocol has no strong peer authentication: private local single-user trust boundary initially, protect endpoint exposure, document local injection risk; harden transport for hostile multi-user hosts before claiming isolation against local users.

This transport is not the emulated WAN; TCP buffering, VM scheduling and engine CPU introduce baseline error. No host sockets traverse an external network between local VM attachments.

### 5.2 Logical switches

Implement MAC-learning L2 forwarding per LAN: learn source port, age entries using monotonic time, known unicast to correct port, unknown unicast/broadcast/multicast flood to active eligible ports except ingress. Do not route L2 broadcasts across routers. Apply ingress and egress link queues to all frames (ARP, DHCP, ICMP, TCP, UDP). Remove forwarding entries upon port down or detachment. No real switch OS, CLI or protocol configuration. Bounded tables, per-device counters and optional promiscuous capture. Isolate LANs, even if guest assigns itself an address from another subnet.

### 5.3 Logical IPv4 routers

Forward every IPv4 protocol, including GRE and IPsec, because overlays and tunnels are a primary use. Correct MTU handling matters for the same reason. Parse Ethernet and IPv4 safely; local delivery to interface address, longest-prefix lookup, next-hop resolution via ARP, IPv4 TTL decrement and checksum repair at each logical hop, MAC rewrite, queue on outgoing link. Preserve source/destination IP except exit NAT. Generate appropriate ICMP echo replies for router interfaces, TTL exceeded and destination/network unreachable; rate-limit errors and avoid ICMP error recursion. Implement MTU/DF and ICMP fragmentation-needed; if full fragmentation not implemented initially, document limitations and reject unsupported cases rather than corrupting data. Test fragment forwarding, options handling, malformed lengths/checksums and ARP behavior. Neighbor caches age, queue unresolved packets within bounded limits, timeout safely. Use actual hop behavior so traceroute and TTL tests are meaningful. IPv6 link-local may remain switch-local; no IPv6 routed/NAT bypass in IPv4 MVP.

### 5.4 Automatic routing control plane

**Backbones do not use this section.** Traffic between two regions always takes their direct path, never a relay, even when a relay would be faster or cheaper; otherwise the backbone would hide the effect that overlays are meant to show. Cost in a metrics file is informational. Routing between multiple connected routers, described below, follows the MVP.

Construct a graph of active routers and router-to-router links; directed edges for asymmetric administrative costs if introduced later. Reachable LAN prefixes originate at attached router. Dijkstra from each router generates next hop for every reachable prefix plus optional default route. Costs positive, defaults 1, ties stable by next-hop ID then link ID. No unnecessary route recalculation when bandwidth/delay changes under cost/hop metric. Recompute on topology/port/exit health changes; default immediate, optional explicit simulated convergence delay. Publish routes atomically to data plane. Unreachable internal prefixes never fall through to external NAT: install explicit deny/unreachable routes for configured internal address spaces. Longest-prefix matching precedes default. Graph updates rollback on validation error.

Exit selection: reachable viable exit with lowest cost, then configured priority and stable ID (define lower numeric priority as preferred on equal path cost); first release may restrict to one active exit per connected component. If no reachable exit, no external default forwarding. On link down, stop new transmissions, drop pending frames according to specified semantics and flush affected neighbor cache. In-flight packets already delivered cannot be recalled. In failover, existing NAT sessions may break; do not promise transparent migration. Later add ECMP with flow hashing, explicit manual paths, latency-based metric and widest-path algorithm (not ordinary additive Dijkstra).

## 6. Link impairment (TC-style)

Each undirected link owns two independent directional states, each processing all traffic in that direction. No shared token bucket per VM or per flow. Define link model before tuning it to Linux TC.

### 6.1 Direction pipeline (proposed v1 semantics)

1. Validate administrative/link state; record ingress timestamp/length.
2. Apply seeded independent Bernoulli loss draw (0 never, 1 always). Count synthetic loss separately.
3. Admit to bounded FIFO serialization queue; tail drop if admission exceeds queue capacity. Account bytes of queued/transmitting frames, separate cap for propagation-delay storage.
4. Serialize at configured bit rate: start = max(arrival, previous transmission finish); duration = ceil(frame_bits / rate in seconds); unlimited = zero modeled duration. Use integer nanoseconds, checked arithmetic, fractional carry or documented rounding; capacity applies to aggregate frame bytes, not TCP payload. Optional overhead setting later. Do not allow idle token accumulation to create unintended bursts.
5. Sample seeded jitter (uniform in [-jitter,+jitter], from a wandering value that changes by half of the time that passes, so that order is kept without holding frames back; see `source/network/shaper.c`); propagation = max(0, base_delay + sampled_jitter). Record actual distribution; if jitter exceeds delay, clamping changes mean.
6. Deliver at finish + propagation using a bounded priority queue. Variable propagation can reorder frames; default **preserve order** by max(previous scheduled delivery, computed delivery); expose reorder mode later. Stable sequence breaks equal-time ties. Scheduler lateness recorded instead of silently treated as modeled jitter.
7. On delivery, enqueue at downstream device or link; if downstream queues saturated, count only at failing queue.

Apply settings at frame admission; existing scheduled frames retain their timing except link-down flush. For rate updates, serialize already admitted work according to captured policy; document transition and require drain or explicit flush when changing rate if implementation cannot preserve rates predictably. No implicit catch-up burst after sleep: pause/abort experiment and record gap; queues finite at every stage. Disabled impairment still obeys physical host resource limits, which are separate from intentional impairment.

### 6.2 Examples and acceptance semantics

- 80 ms one-way delay in both directions produces 160 ms configured round-trip propagation. Actual ping includes serialization, queue, guest, host processing.
- 50 Mbps constrained shared WAN means two opposing flows may each reach 50 Mbps in different directions; two same-direction flows share 50 Mbps aggregate serialization capacity.
- Independent 1% loss on two successive links yields 1 - 0.99² = 1.99% modeled path loss; not additive.
- A 1,500-byte accounted frame on a 10 Mbps link has 1.2 ms modeled serialization time; measured application goodput is lower than Ethernet bit rate.
- Link-down is 100% administrative drop and topology recalculation, not equivalent to probabilistic loss 100% (the latter leaves routes intact).
- No impairment path has baseline overhead; do not advertise zero measured delay.

Seed per experiment, link ID and direction using a stable documented PRNG and derivation. Seed reproduces stochastic choices for an identical ordered input sequence, not identical live guest arrivals. Store seed, algorithm version and event log. Use virtual clock injection for deterministic unit tests and real monotonic clock in live experiments. Consider timer heap, deadline-driven event loop and bounded batches; tune separately on Windows and Linux. Avoid busy-wait by default.

Later work: correlated/jitter distributions, burst loss, duplication, corruption, explicit reorder, RED/CoDel, HTB-like hierarchy, traffic classification, trace-driven links and scheduled queue changes. Do not claim bit-for-bit TC equivalent.

## 7. DHCP, DNS and egress

### 7.1 DHCP per router interface or region

DHCP is enabled per router interface or backbone region. A central service behaves as a DHCPv4 server on each enabled LAN. DHCP is in the fabric, not QEMU's built-in DHCP for topology-attached guests. Implement discover/offer/request/ack, NAK, renewal/rebind, release/decline, transaction ID/client ID handling and leases; validate messages and options. Provide subnet mask, gateway (only if attached router), lease time and DNS options. Exclude infrastructure and reserved addresses, handle exhaustion gracefully, expire leases on monotonic runtime clock; define cold restart lease behavior and persist reservations. Identify leases by MAC address, not client ID: cloned Linux VMs can send identical client IDs. Reservations name a topology host interface, and resolve to the MAC address of the VM attached there. Avoid conflict with static guests via reservations and documented conflict checks (ARP probing where appropriate); no claim that passive learning guarantees unique addresses. DHCP disabled means no server responses; static IP still works. DHCP request/reply travels host link so its impairments affect negotiation.

Allow DNS server addresses selected by user and a DNS forwarder on routers and regions that have NAT. Do not hand out unreachable external DNS on isolated networks. Isolated LAN can use explicitly configured lab DNS. Internal forwarding remains independent of external connectivity. No rogue DHCP server protection guarantee in MVP; optional DHCP snooping later.

### 7.2 Exit interface and NAT

**MVP:** NAT uses the host's default internet connection, and the user is told so. Each backbone region has its own `nat` setting, and never provides internet access to other regions. The interface selection described below follows later; the rules against silent fallback apply once a user has selected a specific adapter.

Default isolated. When enabled, route external destinations through the chosen exit only. A dropdown lists real host adapters with friendly name, stable OS ID, IPs, interface status and default-route availability; MVP IPv4 egress. Selection persisted by stable identifier and revalidated on startup and address change; never fall back to a different physical NIC silently. Expose ambiguous multiple addresses explicitly. NAT interface selection is a routing requirement, not only a label.

**Early spikes:** first, for the MVP, confirm that libslirp or an alternative can serve several internal subnets through the default connection. Second, before offering interface selection, evaluate libslirp source address binding and whether the host's routing policy actually uses the selected adapter. libslirp supports outbound address configuration, but binding a source IP alone does not necessarily guarantee interface egress. Validate operating system interface-specific socket options (Windows IP_UNICAST_IF and equivalent Linux facilities), DNS, TCP, UDP, and return path using two physical or virtual test adapters. If needed, integrate a narrow backend patch/custom adapter or another maintained library using secure socket binding; if unable to guarantee the requested exit, fail closed and show unsupported. Do not silently use the OS-default NIC. Keep dependency changes upstreamable; compare license requirements.

libslirp is a user-mode network stack/proxy, not a transparent full-protocol kernel NAT. Test support for routed multiple internal subnets, return routing/ARP/MAC ownership, TCP, UDP, ICMP echo/errors, forwarding and DNS. May need a dedicated transit segment and an adapter mapping return frames to original internal prefixes, or a different NAT backend. No hidden intermediate NAT that rewrites guest addresses before the exit. Do not ship interface selection until all required cases are verified; if a proxy changes TCP characteristics, disclose in measurements and use isolated internal fabrics for transport fidelity. NAT protocol limitations must be visible. Avoid implementing a complete TCP stack just to meet MVP.

Exit opens outbound connections only according to policy; related return traffic permitted. Unsolicited inbound blocked by default. Inbound port forwarding is an explicit later feature with bind address/port, destination VM, protocol and conflict checks; loopback bind default. Block host loopback, host management IPC, link-local/metadata and host-local private destinations by default on external exit unless explicitly allowed for a trusted lab; prevent DNS from bypassing policy. Guest traffic must never modify host-wide firewall/routing rules. Host network access is opt-in; warn before external access, especially when untrusted guests are used. No arbitrary host-device packet interception or custom kernel driver required. Bridged mode, routed/no-NAT with external route setup, host-only, and multi-exit redundancy can be future capabilities; not silently implemented as NAT.

Internal traffic never traverses the exit NAT to reach another internal subnet. Enforce configured internal prefix guards, non-overlap and per-fabric connection state. Exit selection/replacement must account for old NAT mappings, adapter loss and failover; close old connections or document session loss. Track per-exit metrics, active mappings, failures and selected interface. Capture pre/post NAT where supported; label when host-side traffic cannot be observed.

## 8. Integrated QEMU virtual machine manager

### 8.1 Hardware model and capability discovery

Discover configured QEMU installation directory and version, executable paths, system architectures, accelerators, machine models, device and display options, available firmware and qemu-img. Pin tested QEMU versions and capability matrix; probe actual binaries on both platforms, do not assume a particular distribution build provides every feature. Prefer host-native acceleration with explicit failure or explicit opt-in TCG fallback. Record accelerator selection. Do not silently reduce hardware resources. Provide a setup check for student laptops that detects missing QEMU, virtualization disabled in firmware, or a disabled Windows Hypervisor Platform feature, and explains how to fix each.

| Category | Initial release | Later/capability-gated |
|---|---|---|
| General | Name, UUID, OS template, description, architecture | Additional OS templates/architectures |
| CPU | vCPU count, supported CPU model, accelerator | Sockets/cores/threads, affinity, hotplug |
| RAM | Configurable memory and validation | Ballooning, NUMA |
| Machine/firmware | x86-64 supported machine, BIOS or tested UEFI | Secure Boot, TPM, additional machine families |
| Storage | QCOW2/raw disk creation/attachment, ISO, boot order, disk sizes | Advanced controllers, resize, backing-chain management |
| Display | QEMU native window or secured local console; headless | Embedded VNC/SPICE where supported, graphics acceleration |
| Network | One or more virtual NICs, MAC, attachment mode | Hotplug, advanced offloads, bridge/host-only |
| Audio/USB | Safe supported basic devices if tested | USB redirection/passthrough, shared folders |
| Snapshots | Shared base images with per-VM overlay disks, reset to original, offline disk checkpoints/clone | Guest quiesce, snapshot memory/live state |
| Management | Start, pause, resume, ACPI shutdown, stop, reset, logs | Advanced debug, migration |
| Advanced | Validated supported options | Explicit trusted-only raw QEMU args |

Windows guests may need separately obtained guest VirtIO drivers; support a compatible NIC/disk controller option and driver ISO attachment. Firmware and drivers must be redistributable or supplied by user. Do not promise Windows 11 guest compatibility without tested TPM/Secure Boot configuration. Linux guests with DHCP and VirtIO are initial reference VMs. Real VM tests may use a user-provided ISO or pinned redistributable image; never commit huge disks or proprietary guests to Git.

Networking modes: disconnected; basic independent QEMU user NAT (ordinary VM use only); isolated fabric; designed fabric with optional exit. Additional modes such as host-only and physical bridge are capability-gated later; for host-only a documented host virtual port/endpoint is needed. Never attach a fabric NIC to independent QEMU NAT simultaneously. Multiple NICs can connect to multiple networks. VMs that forward traffic, such as overlay relays, are a supported use; show an informational note, not an error.

### 8.2 Runtime lifecycle and process handling

State machine: STOPPED → STARTING → RUNNING ↔ PAUSED → STOPPING → STOPPED; ERROR/UNKNOWN states for launch failure or orphan/lost control. Manager tracks PID plus process creation identity, QMP endpoint, owning workspace, log file, active disks and NIC reservations. No PID-only kill. Start transaction reserves ports/disks, constructs argv, spawns without shell, waits for QMP greeting, negotiates capabilities, matches requests by ID, queries state, handles events and timeout, rolls back on error. Asynchronous job IDs for long actions; show progress and logs. Pause affects execution, not logical link existence; define disconnect separately. For clean shutdown issue ACPI powerdown or optional guest agent request, wait, offer explicit force stop when needed. On unexpected exit release reservations and disconnect NICs. Track external QEMU processes as unmanaged unless safe adoption is explicitly supported.

QMP server and console are local only; use restricted local IPC where possible, avoid TCP without authentication on shared systems, use private ports for trusted local single-user operation with clear limitations. VNC never default to unauthenticated public listener. The QMP manager maps commands/events to typed internal state and capability checks; do not parse human monitor output as primary API. Preserve guest isolation and keep VM console passwords/tokens out of logs/config exports.

### 8.3 VM settings file

Each VM has its own folder, `vms/<name>/`, holding its disk, logs and `vm.conf`:

```ini
[vm]
version=1
name=client
memory=2048
cpus=2
mac=52:54:00:12:34:56
net=nat
accel=whpx
base=ubuntu-server.qcow2
iso=
```

`base` names a file in `images/`. QEMU runs inside the VM's folder and is given relative names, because on Windows it cannot open paths with accented letters. The settings file does not record whether the VM is running; MCFabric asks QEMU through its QMP socket.

Attachment is a separate object mapping VM and NIC IDs to topology host port. Validate exclusive writable disk access before launch. QEMU command builders are backend-specific and testable; structured JSON block/device args preferred where supported; correctly escape commas/paths in legacy option values. Preserve generated argv for diagnostics with secrets redacted.

A folder that is plugged in as a USB drive adds two files: `usb.img`, a raw FAT32 drive with a copy of the folder, and `usb.conf`, which names the folder and has the SHA-256 of every file that was in it. Unplugging compares three versions of each file: on the drive, in the folder, and in `usb.conf`. Only a file that is unchanged in the folder is replaced. A drive whose "in use" mark is set was not unmounted, so then nothing is replaced. MCFabric reads the drive itself, treats everything on it as untrusted, and never mounts it on this computer. QEMU's own folder drive (`vvfat`) is not used, because its writing is unreliable.

Every VM has an empty CD and DVD drive (`ide-cd`, on the second SATA port), so that a disc can be put in while it runs. The installer has its own drive on the first port. `cd.conf` names the ISO file in the drive. Changing it in a running VM uses QMP `eject` and `blockdev-change-medium`. A guest that mounted the disc locks the drive: QEMU passes on the request, as when the button of a real drive is pressed, and MCFabric waits a few seconds before it asks whether to eject it anyway.

### 8.4 Disks, imports and reproducibility

Use qemu-img for image inspection/creation/conversion with explicit source format and safe destination. Import VDI, VMDK, raw and QCOW2 when supported by tested tools. VirtualBox OVF/OVA import later: parse safely, prevent traversal/archive bombs and validate guest hardware differences; no guarantee that every imported VM boots. Do not modify original images; convert to new QCOW2 and verify data. Untrusted disk backing paths and protocols are security risks; allow only validated local files, inspect metadata and reject unexpected chains. MCFabric's own overlay disks on a registered base image are expected; protect base images from modification while overlays depend on them. No mounting untrusted guest filesystems on host by default.

Implement offline checkpoint in MVP: orderly shutdown, create verified copy or managed checkpoint chain, restore with explicit confirmation and backup; distinguish disk state from RAM/CPU state. Live snapshots and QMP block tasks are advanced, with atomic multi-disk consistency, guest-agent quiesce and clear limitations. Experiment restoration includes VM disk checkpoint, fabric configuration, DHCP/NAT/queue reset and seed; starting clean does not reproduce all guest timing. Never revoke an existing working snapshot until replacement verified.

## 9. Public interface contracts

### 9.1 C17 library boundary

Use opaque contexts, fixed-width types, versioned struct sizes, documented ownership and status codes. No GUI allocation or OS handles leak into public ABI. A proposed initial header:

```c
#include <stddef.h>
#include <stdint.h>
typedef struct mcf_engine mcf_engine;
typedef struct mcf_frame mcf_frame;
typedef uint64_t mcf_id;
typedef enum {
    MCF_OK = 0, MCF_EINVAL, MCF_ENOTFOUND, MCF_ESTATE,
    MCF_EBUSY, MCF_EIO, MCF_EUNSUPPORTED, MCF_ENOMEM
} mcf_status;
typedef struct {
    uint32_t struct_size;
    uint64_t rate_bps;       /* 0 = unlimited */
    uint64_t delay_us;
    uint64_t jitter_us;
    double loss_probability;
    uint64_t queue_bytes;
} mcf_link_policy;
typedef struct {
    uint32_t struct_size;
    uint64_t rx_frames, tx_frames, tx_bytes;
    uint64_t loss_drops, queue_drops, link_down_drops;
    uint64_t transport_drops, queued_bytes;
    uint64_t scheduler_late_ns_max;
} mcf_link_stats;
mcf_status mcf_engine_create(mcf_engine **out);
void mcf_engine_destroy(mcf_engine *engine);
mcf_status mcf_engine_load_json(mcf_engine *, const char *, size_t);
mcf_status mcf_engine_start(mcf_engine *);
mcf_status mcf_engine_stop(mcf_engine *);
mcf_status mcf_engine_set_link(mcf_engine *, mcf_id link,
                              unsigned direction, const mcf_link_policy *);
mcf_status mcf_engine_set_link_up(mcf_engine *, mcf_id link, int up);
mcf_status mcf_engine_get_stats(mcf_engine *, mcf_id link,
                              unsigned direction, mcf_link_stats *out);
```

The API is a starting contract, not existing code. Map persisted string IDs to runtime opaque IDs via explicit lookup. direction 0 = A→B, 1 = B→A. JSON null rate maps to 0. All setters validate, marshal to owner event loop and return committed success or job; never race against packet processing. Threading rules: external control calls serialized through command queue, snapshot stats thread-safe, callbacks execute on stated context and must not block. Copy or acquire frame buffers explicitly, release on delivery/drop; use bounds-checked parser, counters large enough to avoid practical wrap. Extended error store includes machine-readable code and redacted message. Use injectable time/RNG/io for tests.

Define internal interfaces early: frame ingress(port, bytes, length, timestamp), frame transmit(port, owned frame), scheduler enqueue(direction, frame, now), routing lookup(router, destination), NAT ingress(exit, frame), NAT outbound callback, capture tap, VM backend launch/control, topology validate/compile/commit. Ownership of byte buffers explicit; no transport callback retaining borrowed buffers. Unit tests use fake port backend without QEMU.

### 9.2 Local service API

Proposed newline-delimited JSON over local IPC; negotiate API major/minor, max message size, authentication/access control, request IDs, revision, timeout, subscriptions and structured errors. Reject unknown commands; read-only status safe. Limit events/backpressure; loss of monitoring events explicitly signaled; query fresh state after reconnect. Examples:

```json
{"id":"r1","method":"fabric.load","params":{"path":"examples/multi-cloud-relay.topology"}}
{"id":"r2","method":"path.update","params":{"fabric_id":"multi-cloud-relay","regions":["aws.ap-south-2","gcp.me-central1"],"direction":"both","expected_revision":5,"policy":{"rate_bps":25000000,"delay_us":100000,"jitter_us":5000,"loss":0.01}}}
{"id":"r2","result":{"revision":6,"effective_at_ns":9180071000}}
{"event":"link.stats","fabric_id":"multi-cloud-relay","link":"source.int1","direction":"ab","tx_bytes":7000}
```

Required operations:
- capabilities/version, workspace/project list/create/open/save, validate
- fabric load/start/stop/status; device/link/backbone CRUD for drafts; assignment CRUD
- routes query, leases query, exits list/select/status, link state and link/path policy update
- VM list/create/import/configure/start/pause/resume/shutdown/reset/force-stop, disk/snapshot jobs
- capture start/stop/status, stats get/subscribe/reset (reset auditable)
- experiment validate/start/cancel/status/export, event stream, jobs query/cancel where safe

Versioned API shared by GUI, CLI, Python; no GUI-only core behavior. Mutation unsupported while running returns explicit error; MVP allows live link policy and state changes, not arbitrary device rewiring, address changes or VM hardware edits. Support revision conflicts and idempotent status/start/stop semantics. Privileged commands require explicit authorization; never implement arbitrary shell remotely.

### 9.3 CLI and Python

Executable names: `mcfabric` (GUI), `mcfabricd` (headless service), `mcfabric-cli`. Windows .exe suffix. CLI should support `--json`, predictable exit codes, stderr diagnostics, noninteractive mode, dry-run where sensible, cancellation, paths with spaces.

```powershell
mcfabricd --workspace "C:\labs\cloud1"
mcfabric-cli validate examples/multi-cloud-relay.topology
mcfabric-cli start examples/multi-cloud-relay.topology
mcfabric-cli vm start vm-linux-1
mcfabric-cli path set multi-cloud-relay aws.ap-south-2 gcp.me-central1 --rtt 200ms --loss 1%
mcfabric-cli link set multi-cloud-relay source.int1 --bandwidth 50mbps
mcfabric-cli capture start multi-cloud-relay source.int1 --output results/source.pcapng
mcfabric-cli experiment run examples/experiments/failover.mcfexp --json
```

Python package `mcfabric` is an IPC client initially (no mandatory C extension/Qt import), installable editable and via package build. Synchronous API with timeouts and context manager; async later. Example desired API:

```python
from mcfabric import Client

with Client(workspace="cloud1") as client:
    lab = client.load_fabric("multi-cloud-relay.topology")
    lab.validate()
    lab.attach("source.int1", "vm-linux-1", "nic0")
    lab.attach("dest.int1", "vm-linux-2", "nic0")
    lab.start()
    try:
        lab.start_vms()
        direct = lab.path("aws.ap-south-2", "gcp.me-central1")
        direct.configure(direction="both", delay_us=100_000, loss=0.01)
        with lab.capture("source.int1", "results/source.pcapng"):
            lab.wait(60)
            direct.disconnect()
            lab.wait(10)
            direct.connect()
    finally:
        lab.stop_vms(graceful=True)
        lab.stop()
```

All examples here are target APIs; agents implement and test them rather than assuming they exist. Define signature for cleanup if VM shutdown fails (report and avoid automatic unsafe force stop unless explicitly configured). Python controls topology and runtime without elevated permissions for isolated networks.

## 10. Experiments, captures and telemetry

Experiment runner loads immutable manifest, validates VM availability, optionally restores offline checkpoints, starts fabric, attaches/starts VMs, waits for explicit readiness (guest agent/SSH probe or user-defined guest probe; bounded timeout), starts capture and a monotonic timeline epoch. Run schedules by relative offsets in integer milliseconds with deterministic ordering, log planned and actual execution time, revision, success and errors. Pause/cancel semantics explicit; cancel capture, stop only owned resources, export partial logs. Cleanup on error; preserve original artifacts. No transparent checkpoint restoration without confirmation on interactive or declared policy on headless run.

```json
{
  "schema_version": 1,
  "id": "failover",
  "fabric": "multi-cloud-relay.topology",
  "seed": 20261217,
  "repetitions": 3,
  "capture": [{"link":"source.int1","directions":"both","stage":"delivery"}],
  "events": [
    {"at_ms":0,"action":"path.update","regions":["aws.ap-south-2","gcp.me-central1"],"direction":"both","policy":{"rate_bps":50000000,"delay_us":75000,"loss":0.01}},
    {"at_ms":60000,"action":"path.down","regions":["aws.ap-south-2","gcp.me-central1"]},
    {"at_ms":70000,"action":"path.up","regions":["aws.ap-south-2","gcp.me-central1"]}
  ],
  "duration_ms":120000,
  "cleanup":"graceful"
}
```

Add explicit assignment/checkpoint references to production experiment schema; example abbreviated. Support parameter sweeps with deterministic expansion, separate output directories and configurable resource/concurrency cap. Avoid CPU overcommit when measuring fidelity; record host load. Allow scheduled impairments, exit failure simulation, traffic generation via supplied guest tooling, replay of measured impairment traces (future). No claim that a fixed seed ensures identical runs of real guests.

### 10.1 Capture

PCAPNG preferred for multiple interfaces/directions and metadata; classic PCAP optional. Capture per link direction at ingress (before impairment), after delivery, or both with distinct interface IDs; never mislabel duplicate observations as distinct network packets. Optionally instrument drop events as metadata/counters separate from actual delivered PCAP. Ethernet link type, snaplen, timestamp resolution; capture clock wall-clock anchor + monotonic elapsed and documented accuracy. Bounded nonblocking writer queue and disk cap/rotation, count capture drops separately, stop with clear error on disk full. Validate in Wireshark/tshark. Capture off by default, guest traffic may contain sensitive data; users own capture permissions and retention. No capture of unrelated host traffic.

### 10.2 Metrics and export

Per direction: ingress/egress packets/bytes, offered/forwarded rate, queue occupancy and peak, artificial loss, queue loss, link-down loss, malformed/transport drops, schedule lateness, capture drops. Router: forwarded/unreachable/TTL/ARP events, route changes. VM: runtime state, reported resource data, adapter connect/drop. NAT: active flows and adapter failures. GUI rate sampling (proposed 1 s) uses deltas and monotonic interval, not total count as instantaneous rate.

Export each run with source manifests, config hash and schema/API/build versions, QEMU version and options (redacted), guest image checksums or snapshot IDs, OS/hardware/scheduler/accelerator, seed and RNG version, start/stop times, event timing, route history, impairment/counter CSV, PCAPNG, stdout/stderr, test metadata, results/errors. Use a manifest of outputs and SHA-256 hashes. No recording of passwords, private paths or secrets in shared exports by default.

## 11. Repository layout and build instructions

Start with one repository (monorepo). Do not store generated disks, captures, installers, binaries, credentials or build outputs in Git. Keep sample topologies and small fixture packets versioned.

```text
multicloudfabric/
  README.md
  LICENSE                         # GPL-3.0-or-later
  THIRD_PARTY_NOTICES.md
  AGENTS.md
  CMakeLists.txt
  CMakePresets.json
  .gitignore
  docs/
    development_guide.md
    architecture.md
    adr/                          # architectural decision records
    protocol.md
    mvp.md
    topology_format.md
    examples/                     # sample .topology, .metrics and .egress files
    validation.md
    user_guide.md
  schemas/                        # versioned JSON schemas
  include/mcfabric/
  source/
    common/                       # errors/log/frame/clock/prng
    platform/windows/
    platform/linux/
    topology/                     # persistence/graph/validation/compiler
    network/
      transport/                  # QEMU framed Ethernet, fake ports
      ethernet/
      switching/
      routing/
      dhcp/
      nat/
      impairment/
      capture/
    virtualization/
      qemu/
      qmp/
      storage/
      snapshots/
    core/                         # orchestration/service API
    experiments/
    gui/
    cli/
    daemon/
  bindings/python/                # pyproject.toml, src/mcfabric, tests
  assets/icons/
  assets/templates/
  examples/experiments/
  tests/
    unit/
    integration/
    fixtures/
    vm/
    performance/
    validation/
  scripts/windows/
  scripts/linux/
  packaging/windows/
  packaging/linux/
  .github/workflows/              # or equivalent GitLab CI
  build/                          # ignored
```

Windows-first bootstrap (proposed presets; create in phase 0): MSYS2 UCRT64 GCC, Git, CMake, Ninja, Python 3 and tested QEMU; Qt 6 from MSYS2 when GUI work starts. Take dependencies from MSYS2 packages with recorded versions, or build pinned sources; avoid requiring administrator for normal build. Do not install packages or enable Windows features without owner approval; document steps and capability reporting. CMake presets must name the compiler by full path, since other GCC installations may come first on PATH:

```powershell
cmake --preset windows-dev
cmake --build --preset windows-dev
ctest --preset windows-dev --output-on-failure
```

Linux equivalents `linux-dev` preset with GCC/Clang and Qt installed via distribution or pinned dependencies. Separate headless preset `MCF_BUILD_GUI=OFF` on both OSs; tests must not depend on display. Use CI Windows x64 / Linux x64 debug and release; headless build, static analysis, unit/integration, sanitizer where supported (ASan/UBSan Linux; Windows ASan as available), Python package tests. QEMU/TC live tests separately labeled with prerequisites; skip only with explicit reason, never count unavailable tests as passed. Hardware acceleration may not be available on hosted CI; run TCG smoke + real Windows WHPX and Linux KVM testing on suitable machines.

License audit Qt modules and distribution provisions, QEMU GPL, bundled firmware, libslirp, libuv, JSON library, icons, installers. Include source/license notices and applicable redistribution compliance; do not fetch unapproved proprietary components. Pin supported versions and maintain security update process.

## 12. Security, robustness and operations

Threat model: untrusted guests and malformed frames, imported projects/images and local user mistakes. Initial trusted single-user desktop, not hardened multi-tenant hosting. Do not claim protection from hostile software with equal local OS privileges. No externally listening management/transport/console by default. For any later remote access require authentication, TLS or secure transport and explicit opt-in. Run processes without elevated permissions where possible. Never auto-enable physical bridge, promiscuous capture, host firewall changes, or external NAT. Prompt on user-visible privileged operations; document Linux capabilities or Windows setup only for optional backends.

- Validate all JSON and packet lengths, endian conversions, checksums, integer arithmetic and limits; no unchecked pointer casts, unsafe allocation sizes or recursion driven by packets.
- Limit ports, routers, hosts, link queues, frame sizes, sockets, NAT state, timers, capture disk usage and total memory; counters/reporting for resource exhaustion. Drop safely or fail start if resources insufficient.
- Fuzz Ethernet/ARP/IP/ICMP/DHCP, framed stream parser, IPC, JSON import, image metadata and project path handling.
- Deny unexpected external URLs/protocols, archive traversal, symlink/reparse-point escapes where applicable, command injection and overwritten paths. Never follow arbitrary imported raw QEMU arguments; expose advanced raw flags only in explicit native trusted configuration and disallow in unattended imported experiments.
- Strong ownership of process, disk and port resources; crash recovery must reconcile process identity; do not kill unrelated processes or remove arbitrary files. Atomic saves; avoid destructive restore/convert without backup.
- Disable unsupported external IPv6 traffic rather than leaking through separate networking path. No hidden host NIC fallback. Treat route/VPN/interface changes as policy revalidation.
- Separate lab networks; test overlapping guest source addresses, spoofing and boundary egress controls. Spoof protection inside lab is optional because researchers may intentionally test it; isolation from host/other fabrics mandatory with documented trust limits.
- Restrict credentials/console/IPC secrets to user OS storage/access controls. Redact exports and diagnostics; captures are sensitive. Rotate logs.
- Maintain security issue reporting, pinned dependency inventory/SBOM, CVE patch cadence, update provenance and signed distributions when feasible.

## 13. Validation strategy (most important research deliverable)

### 13.1 Automated tests

Deterministic virtual-clock unit tests verify exact timestamps, queue admission, ordering and bounds, PRNG sequence and loss, zero/maximum values, update semantics, bidirectional independence, concurrent traffic aggregation, link failure. Test switch MAC aging/broadcast isolation, ARP timeout, IPv4 TTL and checksum, route selection and equal-cost tie, unreachable internal subnet guard, DHCP pools/reservations/renewals, NAT error handling, malformed network input. Validate JSON fixtures and round-trip, migration, broken references and graph rules. Mock QMP greeting, async responses, errors and disconnects; validate platform argv quoting and child cleanup. Integration fake ports send frames through real compiled fabric; assert delivery counters and captures.

### 13.2 Real VM smoke matrix

| Test | Expected result |
|---|---|
| Same subnet H1–S–H2, no router | ARP and ping succeed; DHCP optional |
| Two subnets through two routers | DHCP and TCP/UDP/ICMP work; guest source IP preserved |
| Isolated subnets with no route | No cross-subnet or external connectivity |
| Router diamond failover | Route switches after configured convergence; traceroute reflects hops |
| Link-down vs 100% loss | Link-down recomputes routes; pure loss does not |
| Asymmetric 20/80 ms delay | Configured ~100 ms RTT plus baseline/queueing |
| Two same-direction streams | Aggregate rate respects shared bottleneck |
| Different LANs with DHCP | Independent leases; no broadcast leakage |
| Backbone regions | Ping between any two regions matches the metrics file plus baseline; traffic never relays through a third region |
| Overlay through a relay VM | GRE and WireGuard tunnels work; latency is the sum of the two legs plus measured overhead |
| Region NAT | Only regions with `nat` reach the internet; traffic between regions is never translated |
| NAT selected adapter A/B (after MVP) | Verified TCP/UDP egress only through selected interface; no fallback on removal |
| Windows WHPX / Linux KVM | VM lifecycle + traffic, no mandatory auxiliary Linux guest |
| Crash/restart/invalid imports | No orphan resources or destructive side effects |

Test real Ubuntu guests first; Windows and other guests after core interoperability; document driver requirements. Use ping, iperf3 (TCP and paced UDP, parallel streams), traceroute and Wireshark; build small deterministic UDP sequenced traffic tool for loss, duplicates and timestamps. Measure payload vs frame rate separately.

### 13.3 Comparison against Linux Traffic Control

Run a controlled baseline on Linux (namespaces + veth pairs or controlled Linux VMs; dedicated test interfaces only) with traffic generator identical to MCFabric guest workloads. Never apply TC to production host interface. Configure each direction separately on veth egress; netem supports delay/jitter/loss/rate but ordering, queue behavior, loss sampling and timer granularity may differ from MCFabric. Example manual *test-lab* commands (create namespaces/veth first, require explicit privileges; scripts must validate interface names and trap cleanup):

```sh
# On a dedicated, disposable lab veth interface only:
tc qdisc replace dev veth-lab-a root netem limit 1000 delay 80ms 10ms loss 1% rate 50mbit
tc -s qdisc show dev veth-lab-a
tc qdisc del dev veth-lab-a root
```

Mirror settings on reverse interface as appropriate; align accounted bytes, MTU, qdisc limit in packets vs MCFabric bytes, jitter distribution, queue behavior and offloads. For precise rate tests consider reference shaping with TBF and netem ordering explicitly documented. TC seed option availability depends on installed iproute2. Record kernel/iproute2 versions and actual qdisc configuration. Compare statistical outcomes, not identical random draws. No direct claim of equivalence when models differ; report differences.

Run MCFabric under Linux and native Windows. Start with 0/10/50/80/150/300 ms one-way delay, rates 1/10/50/100 Mbps, 0/1/5/10% loss, 0/5/20 ms jitter (select valid combinations), packet sizes 64/256/1500 bytes and simultaneous flows. Add higher-rate stress tests after baseline. Use idle plus controlled CPU load, repeat >= 5 runs per chosen condition after warmup, >= 60 s steady rate per run; for rare loss collect enough packets for confidence intervals (e.g. 10,000 or more). Compare baseline-corrected mean/median/p95/p99 delay, jitter empirical distribution, loss proportions with confidence intervals, goodput/frame rate, queue drops, CPU/memory, and scheduler lateness. Use same-clock timing for one-way path via engine taps; avoid assuming synchronized guest clocks. RTT measurements without cross-clock assumptions. Define timestamp locations and whether queueing included.

### 13.4 Provisional engineering gates (not achieved results)

Start with a documented hardware baseline and offered traffic below CPU/socket saturation. These are proposed targets, refine based on measured platform baseline; do not relax silently.

- No intentional loss or packet corruption in unimpeded, below-capacity synthetic tests; any transport/system drop reported.
- At steady low load, added median one-way delay within max(2 ms, 5% of setting) of target and p95 schedule lateness <= 5 ms for supported conditions; report baseline and jitter separately.
- Rate test saturated at 10–100 Mbps: accounted frame delivery rate within ±5% of configured rate over stable 60 s measurement, provided sender can saturate and receiver/host not limiting. Compare wire accounting separately from TCP payload throughput.
- Loss estimate compatible with binomial confidence bounds at 1/5/10% (or distribution-specific model); no unexpected systematic bias, counts reconcile. At 0 and 100% deterministic synthetic outcomes exact.
- Same topology on Windows/Linux routes identically and strict deterministic fake-clock tests match; live performance is measured separately.
- At queue saturation memory stays within configured bounds; metrics reconcile drops (offered = delivered + queued/in-flight + dropped by defined accounting).
- All serious security/crash defects resolved before release; no unsupported fidelity claim.

Deliver CSV, plots, raw captures, analysis Python notebooks/scripts, machine-readable machine/OS metadata and reproducible procedure. Label unavailable WHPX/KVM/TC tests, unsupported protocol, environment saturation and measurement uncertainty. This comparison itself can support future research; no research results have been generated by this specification.

## 14. Parallel AI-agent development plan

Project owner is technical lead. Before implementation, establish schemas, public headers, lifecycle/event semantics and shared ADRs. Lead agent coordinates branches/worktrees and integration; each agent works in a named branch or separate worktree, no concurrent edits to the same source. Agents may spawn Codex/Claude workers for independent packages as authorized by the owner. Do not assume all agents have identical environment or privileges. No proprietary device code or interface copying; reference documented functionality.

| Package | Owner boundary | Dependencies | Acceptance |
|---|---|---|---|
| A0 Foundation | CMake, presets, docs/ADR, schemas, CI | none | Native Windows/Linux headless builds + test stubs and API contracts |
| A1 Platform/common | platform/, common/ | A0 | Fake/real clock, sockets, subprocess, file paths, error/logging tests |
| A2 Topology/control | topology/ | A0, A1 contracts | Text format loader with line-numbered errors, metrics files, backbones, graph, Dijkstra, revision and route tests |
| A3 Impairment | network/impairment | A1/frame contract | Virtual clock exact scheduling, RNG, bounded shared queues |
| A4 Ethernet/transport | network/transport, ethernet, switching | A1, A3 contract | Frame parser, two QEMU VMs on same LAN, MAC learning |
| A5 Routing/DHCP | network/routing, dhcp | A2/A4 | Multi-subnet ping/DHCP, TTL/ARP/ICMP, no leak |
| A6 NAT exits | network/nat, interface adapter contract | A1/A5 | Early backend spike, proven selected-interface egress and return, fail closed |
| A7 VM manager | virtualization/ | A0/A1, attachment contract | QEMU probe, launch/QMP, graceful stop, disk creation, test on WHPX/KVM |
| A8 Service/API | core/, daemon/, cli/, bindings/python | A2/A7 contracts | Versioned IPC, headless lifecycle, Python smoke and validation, errors |
| A9 GUI | gui/, icons/templates | A0/API mock then A8 | Drag/drop topology, VM assignment, inspector, reachable keyboard flow |
| A10 Experiments/monitor | experiments/, capture/; UI through A9 | A3/A8 | Scheduled live link variation, metrics/export, PCAPNG correctness |
| A11 QA/packaging | tests/validation, packaging, scripts | progressively all | Windows/Linux installers, TC comparison, security audit, reproducible tests |

A6 and A7 start independent feasibility spikes alongside A0/A1; A3 can run on fake clock without QEMU; A9 can use mock service with frozen schemas; A2/A7 can progress concurrently. A8 integrates only once contracts agreed. A11 writes test harness early and never trusts another agent's unsupported "passed" claims.

### 14.1 Agent instructions to include in repository AGENTS.md

- Read this guide, assigned work package, public contracts and ADRs first. Confirm branch/task and assumptions.
- Implement smallest end-to-end increment. Start with tests for expected behavior; no placeholders presented as working product.
- Build with Windows GCC (MSYS2 UCRT64) and Linux GCC/Clang, and avoid compiler-specific code; no Linux-only runtime dependencies in portable components. Validate both or explicitly state missing test environment. Windows development paths and tools first in docs.
- Ownership: change only assigned modules, propose contract edits to lead via ADR before modifying shared headers/schemas. No hard-reset, destructive clean, arbitrary permission changes, unreviewed dependency/license additions, secrets or large generated files.
- Compile warnings at high levels, memory ownership explicit, handle failures; fuzz and negative tests for input boundaries. Do not enable host network features or create remote listeners during standard tests. Integration test privileges and external network access opt-in.
- Each task yields source, tests, docs, commands run, actual outcomes, remaining limitations, reproducible evidence and a concise commit/PR summary. If a blocker requires owner decision or unavailable hardware, provide fallback mock and mark live test pending.
- Integration lead reviews diffs, runs Windows/Linux CI, checks API compatibility, records decisions and merges sequentially. Resolve conflicting assumptions rather than layering duplicate implementations.

## 15. Implementation milestones and release gates

Do not pursue full feature parity before proving the networking premise. Estimates are planning ranges for part-time human coordination with AI and depend heavily on environment/testing; not promises.

| Milestone | Deliverable and exit criteria |
|---|---|
| M0 Bootstrap | Build/CI presets, dependencies pinned, C ABI and IPC drafted; QEMU capability and default-connection NAT spikes started |
| M1 Transport proof | Native Windows QEMU WHPX (where available), two Linux VMs connected through engine; fake port and real LAN tests; reproduce on Linux |
| M2 VM management | Base images and overlay disks, clone, lifecycle, reset, consoles, setup check, background service and CLI |
| M3 Small LAN | Topology loader, switches, router interfaces, DHCP and reservations, DNS, basic NAT; `mvp.md` scenario 1 passes |
| M4 Multi-cloud (**MVP complete**) | Directional impairment, live updates, backbones, metrics files, region NAT, capture; `mvp.md` scenario 2 passes |
| M5 Classroom release | Qt visual topology designer and VM library, lab packaging, multi-router automatic routing, installers for student laptops |
| M6 Research tools | Python API, experiment runner, statistics and exports, seed/version metadata, NAT interface selection with dual-adapter proof |
| M7 Research beta | TC reference test suite, Windows+Linux results and documented limits |
| M8 Release | Security review, packaging, migration docs, compatibility list, licenses, upgrade/safe rollback and user guide |

M1 target is the smallest meaningful demo. A usable prototype may take a few months; a credible research release requires sustained validation and maintenance. Allow iteration across milestones rather than fixed calendar promises. Track every acceptance criterion as pass/fail/blocked with logs.

### 15.1 Initial development ticket sequence

1. Initialize repo directories, AGENTS.md, presets, .gitignore and basic README; select dependency versions.
2. Build empty engine and CLI on Windows and Linux, add CI.
3. Probe QEMU available accelerators and exact socket framing; implement logical port tester and frame echo. Run the NAT spike in parallel.
4. Launch two Linux guests with fixed IP on isolated fabric, no QEMU defaults, capture and confirm connectivity.
5. Build VM management: base images, overlays, clone, lifecycle, reset, console, setup check, service and CLI.
6. Implement the topology loader, switch learning, router interfaces, DHCP, DNS and NAT; pass scenario 1.
7. Implement virtual-clock directional scheduler and impairments, backbones and metrics files; pass scenario 2.
8. Build the Qt designer against the same API, then lab packaging and multi-router routing.
9. Add the Python API, experiment runner and NAT interface selection; run the TC reference matrix.
10. Prepare packaging and review research reproducibility, source licensing and security.

## 16. Open decisions / risk register

| Risk or decision | Mitigation / owner review |
|---|---|
| NAT binds source but not selected interface, or library cannot return multi-subnet frames | Early Windows and Linux prototype; prove with external captures; unsupported fails closed |
| QEMU network stream framing/build variations and head-of-line blocking | Pin build and probe, integration tests, bounded buffers and baseline measurements |
| Windows scheduling/timer jitter, suspend and CPU contention | Deadline statistics, virtual clock tests, measured platform envelope; avoid hard-real-time claims |
| Logical router protocol details underestimated | IPv4 first, conformance fixtures and guest interoperability; document unsupported fragmentation/options |
| Multiple routers on same LAN, switch loops | Single router/LAN, no L2 loops MVP; extend explicitly |
| VM snapshots and disk imports not consistent or secure | Offline first, backup, validate formats/paths; no destructive operations by default |
| Multi-user threat, QMP/local raw port exposure | User-local trust boundary, restrictive IPC, no external bindings; harden before multi-tenant use |
| Project name availability | Owner review before public release; dependency notices |
| External VM/guest integration support differs by QEMU build | Capability controls with honest feature matrix |
| Fidelity vs throughput | Report CPU/memory, queue and lateness, test a supported operating envelope |
| MultiCloudSim interoperability | Later map current topology/experiment format after source/API review; no unverified assumptions about existing implementation |

## 17. Reference material

Use official documentation for the exact versions selected by the development team; these references inform the design, not proof that an unimplemented feature works.

- MultiCloudSim project (owner-provided): https://gitlab.com/onrg/multicloudsim
- Associated paper (owner-provided): https://ieeexplore.ieee.org/document/11283383/
- QEMU invocation / networking backends: https://www.qemu.org/docs/master/system/invocation.html
- QEMU network devices: https://www.qemu.org/docs/master/system/devices/net.html
- QEMU WHPX: https://www.qemu.org/docs/master/system/whpx.html
- QMP protocol: https://www.qemu.org/docs/master/interop/qmp-spec.html
- QMP reference: https://www.qemu.org/docs/master/interop/qemu-qmp-ref.html
- QEMU storage operation guidance: https://www.qemu.org/docs/master/interop/live-block-operations.html
- libslirp project: https://gitlab.freedesktop.org/slirp/libslirp (outbound address support documented in changelog; interface policy requires verification)
- Linux iproute2 netem manual: https://github.com/iproute2/iproute2/blob/main/man/man8/tc-netem.8
- RFC 791 IPv4, RFC 792 ICMP, RFC 826 ARP, RFC 2131 DHCP, RFC 2132 DHCP options, RFC 1812 IPv4 router requirements (use relevant updates/errata).
- Qt 6 documentation: https://doc.qt.io/qt-6/
- libuv documentation: https://docs.libuv.org/
- Wireshark: https://www.wireshark.org/

The MultiCloudSim source and paper were not fully accessible during earlier discussion; this guide does not claim to have analyzed their implementation or results. The architecture is an original proposal based on the owner's stated project experience and requirements. Official QEMU and netem references were checked for the relevant networking, acceleration, control and rate/delay capabilities; backend behavior must be tested on pinned binaries. Example configurations, interfaces, build presets and commands are target specifications, not already built functionality.

## 18. Definition of success

A Windows user can install MCFabric, configure QEMU VMs, construct a graphical multi-subnet topology with logical switches and routers, attach guests, optionally give them internet access, and configure individual links. A student can practise configuring Linux clients and servers on it, and a researcher can emulate cloud regions from measured metrics and test an overlay across them. The exact same project can be loaded on Linux after resolving host-specific resources. It runs without its GUI, can be orchestrated with Python and CLI, measures real packet behavior and produces reproducible experiment artifacts. The project makes its limitations visible and supports open-source community contribution.

First objective: **two native-Windows QEMU VMs communicating through a reusable C17 virtual link engine, with measured impairment and an equivalent Linux test.**
