# Topology file format

**Status:** draft, version 1. Examples: [`small-lan.topology`](examples/small-lan.topology), [`small-network.topology`](examples/small-network.topology), [`three-routers.topology`](examples/three-routers.topology), [`multi-cloud-relay.topology`](examples/multi-cloud-relay.topology)

A topology file describes devices and how they are connected. It is plain text, meant to be read and edited by hand. It does not say which VM is attached to which host, so one topology can be reused with different VMs.

## General rules

- Files are UTF-8 text. Windows and Linux line endings both work.
- `[section]` starts a section. Blank lines are ignored.
- `#` starts a comment that runs to the end of the line.
- Fields are separated by `|`. Spaces around a field are ignored.
- A line starting with `-` adds detail to the device above it.
- An interface is written `device.interface`, split at the **last** dot. Device names may contain dots (`azure.ukwest.int1`); interface names may not.
- Device names must be unique across the whole file.
- Unknown sections, settings and names are errors, reported with the line number.

## Sections

### `[global]`

| Setting | Meaning |
|---|---|
| `version=1` | Format version. Required. |
| `name=` | Display name. |
| `routing=hops`, `routing=latency` or `routing=throughput` | How connected routers choose the way, for the whole network. Default: `hops`. See [Routing](#routing). |
| `routing=manual` | Routers know only their own networks and the routes in the file. See [Manual routes](#manual-routes). |
| `reroute=5s` or `reroute=off` | How long routers take to notice that a link or device failed, or works again. Default: `1s`. At most 600 seconds. See [Failures](#failures). |
| `mtu=1400` | The MTU of every link and backbone path that does not set its own, from 576 to 9000. Default: 1500. See [MTU](#mtu). |

### `[routers]`, `[switches]`, `[hosts]`

Each device is `name|Description`, followed by its interfaces: `-iface|name|settings...`

Router interface settings:

| Setting | Meaning |
|---|---|
| `address=192.168.0.1/24` | The interface address, which also defines the LAN's subnet. |
| `address6=fd00:1::1/64` | An IPv6 address beside the other one. See [IPv6](#ipv6). Default: none. |
| `dhcp=server` or `dhcp=off` | Whether the router runs DHCP on this LAN. Default: `off`. |
| `range=first-last` | Addresses DHCP may hand out. Default: the upper half of the subnet. |
| `nat` | Internet access through the computer's own connection. Not linked to another device. |
| `mac=` | Sets the MAC address. Normally omitted; see below. |

Routers also accept reservations: `-reserve|host.interface|address`. The address must be in the subnet of one of the router's DHCP interfaces, and outside its `range`.

A router running DHCP gives out its own address as the gateway. If it also has a `nat` interface, it gives out its own address as the DNS server and forwards the queries.

On a switch, `intX` means "as many ports as needed". Each use in `[links]` creates the next unused number, in file order. In `small-lan.topology`, `client`, `server` and `other` get `s1.int2`, `s1.int3` and `s1.int4`. These names appear in captures and statistics.

A router interface such as `int1.10` is VLAN 10 on the cable of `int1`. See [VLANs](#vlans).

Hosts have no address settings, because addressing is configured inside the VM's operating system.

### IPv6

IPv6 is off unless a router interface, a region of a cloud or a test host has `address6=`. Then it works beside IPv4, for traffic inside the network:

```text
[routers]
r1|Router 1
-iface|int1|address=10.0.1.1/24|address6=fd00:1::1/64|dhcp=server
-iface|int2|address=10.0.12.1/30|address6=fd00:12::1/64
```

- Virtual machines make their own IPv6 addresses from the prefix that the router announces (SLAAC). This needs a prefix of 64 bits and no other setting, also without DHCP. With another prefix, from 16 to 126 bits, set the addresses in the VMs by hand.
- Use addresses that begin with `fd`, which are private, unless you have a reason to use others. Public ones, such as `2001:db8::`, also work.
- Every router on a network needs the same prefix there, and every network its own.
- Routers find the ways to IPv6 networks as they do for IPv4, by the same `routing=`, and take others when something fails. Only interfaces with an IPv6 address count, so both ends of a link between routers need one.
- With `routing=manual`, `-route|fd00:2::/64|fd00:12::2` is a route to an IPv6 network, and `::/0` is all others. `default` means the same if the next router is written as an IPv6 address. See [Manual routes](#manual-routes).
- Test hosts and routers can ping, trace and TCP ping IPv6 addresses. `-6` chooses the one of a device, as in `net ping my-network test1 server -6`. That of a VM is known once it has used it.
- [Streams of test hosts](#test-hosts) use IPv6 with `ip=6`, or if they go to an IPv6 address. Their listeners and forwarded ports take both kinds.
- [Firewall rules](#firewalls) are for IPv6 too.
- Regions of clouds take `address6=` like a router interface. Traffic between two of them uses the same path as IPv4, with its delay, bandwidth and MTU, and nothing leads from a region with IPv6 to one without it.
- [Egress costs](#egress) count IPv6 traffic too, also those between regions.
- Links and paths between regions need an MTU of at least 1280. Routers do not split IPv6 packets. They tell the sender what fits.

Not possible yet:

- The internet over IPv6. A VM that tries gets "no route" at once, and then uses IPv4.

A switch passes on IPv6 in any case, so VMs on the same switch can always reach each other with their link-local addresses.

### `[test-hosts]`

A test host is a simulated machine for testing the network, which needs no virtual machine. It answers ping and traceroute, and can send them with `mcfabric-cli net ping`, `net tcpping` and `net trace`, or a click on the map in the graphical program. Routers can send them in the same way. A test host can also send and count bulk traffic, to load a network, to see how other traffic fares beside it, or to test a firewall.

It is written like a host, with one interface that has its address, followed by what it sends and where it listens, if it does:

```text
[test-hosts]
video|Video
-iface|int1|address=10.0.1.20/24
-send|film|sink|udp|rate=5mbps|port=5001
-send|pings|server|icmp|rate=100kbps|total=10mb
sink|Consumer
-iface|int1|address=10.0.2.20/24
-listen|udp|5001
```

| Setting of `-iface` | Meaning |
|---|---|
| `address=10.0.1.10/24` | Its address. Required. It must be in the subnet of the router on its network, and outside any DHCP range. |
| `gateway=10.0.1.1` | Where it sends packets for other networks. Default: the router on its network. |
| `address6=fd00:1::10/64`, `gateway6=fd00:1::1` | The same for [IPv6](#ipv6). It does not make an address by itself, as a VM does. Default: none. |

It answers traceroute in its ICMP, UDP and TCP modes. To UDP and TCP it answers "port unreachable" unless it listens at that port, as a computer does when nothing is listening.

Before, there were echo hosts and traffic hosts. Files with `[echo-hosts]` and `[traffic-hosts]` can still be read, and mean the same.

`-send|name|destination|type|settings...` describes a stream. The destination is a device, an interface such as `client.int1`, or an address in this network. Traffic is never sent to the internet. The type is `udp`; `tcp`; or `icmp`, which sends pings, so that the same amount comes back.

| Setting | Meaning |
|---|---|
| `rate=5mbps` | Its speed, from `1kbps` to `10gbps`. Default: `1mbps`, or with TCP as fast as it can. All headers count, as in a link's `bandwidth`. |
| `total=100mb` | Stops after this much, in `kb`, `mb`, `gb` or `tb`. With TCP, headers do not count, so this is the size of a file. Default: goes on until it is stopped. |
| `ip=6` | Sends to the [IPv6](#ipv6) address of the destination. Both need one, or the stream waits and says so. Default: `ip=4`, unless the destination is written as an IPv6 address. |
| `size=1000` | The size of each packet, from 64 to 9000 bytes, as an MTU counts it. With IPv6, from 84, as its header has 20 bytes more. Default: as large as fits. If a packet is too large for a link on the way, the next ones are smaller. |
| `cc=cubic` | With TCP, how it avoids congestion: `cubic`, `reno` or `tahoe`. See below. Default: `cubic`. |
| `port=5001` | With UDP and TCP, the port that it goes to. Default: 5001. |
| `from-port=6000` | With UDP and TCP, the port that it comes from. Default: one for each stream, from 30000. |
| `start=auto` | Starts together with the network. Otherwise it waits until it is started. |

`-listen|udp|port` or `-listen|tcp|port` takes and counts what comes to a port, also from virtual machines, and can have `start=auto` too. It takes both IPv4 and IPv6. To other ports, and while it is stopped, the answer is "port unreachable".

TCP begins with slow start: each packet that arrives lets it send two more, until one is lost. The ways to avoid congestion differ in what they do then:

| `cc=` | After a loss | Until the next one |
|---|---|---|
| `tahoe` | Begins anew with a window of one packet, and slow start until half of the former window. | One packet more for each round trip. |
| `reno` | Halves the window. | The same. |
| `cubic` | Lowers the window to 70%. | Quickly back to near where the loss was, slowly past that, and then faster and faster. This is what Linux, Windows and macOS use. |

Reno and CUBIC use selective acknowledgments, as in Linux, and begin with a window of 10 packets. Tahoe has none and begins with one, as in 1988. If a retransmission is lost too and no later packet shows that, they wait for a timeout and begin anew with one packet. They are written for MCFabric and have been compared with those of Linux, but do not have all of its refinements, such as leaving slow start before the first loss.

When two streams share a link, keep in mind:

- **The first one keeps more for a while.** With CUBIC, 20 Mbps and a round trip of 40 ms, the first had nearly twice as much as the second at the beginning, and it took one to two minutes until both had the same. Two connections of Linux do that too. So let streams run for some minutes, or measure both orders.
- **When a queue is full, tiny differences in time decide whose packets are lost.** Test hosts answer at once, and a virtual machine a little later and less evenly. With a round trip of 4 ms and `queue=20ms`, Linux had about a quarter more than a test host, and a test host that was made to answer 1 ms later had four times as much as Linux. This is known from simulators as phase effects. With a round trip of 40 ms and the default queue, both had the same in the end.

For measurements to publish, use virtual machines.

`-forward|tcp|8080|server|80` sends what comes to a port of the test host on to a port of another device, for `tcp` or `udp`, and the answers back the same way. This makes a relay without a virtual machine. It works from the start of the network, and can be stopped to see what happens then.

- It passes on the packets themselves with other addresses, like port forwarding in Linux (`iptables` with DNAT and masquerading). The destination sees the test host as the sender. A TCP connection goes from end to end, so its speed depends on the whole way, while a relay such as `socat` would make two connections, one for each part.
- What comes by IPv4 goes on to the IPv4 address of the other device, and what comes by IPv6 to its IPv6 address. If that has none, or the destination is written as an address of the other kind, the port is closed for it.
- The relay pays the [egress cost](#egress) of what it sends on, by where that goes.
- It does not send anything out of the network, and drops UDP packets that were split.

A test host knows what arrives of a UDP stream only if that goes to another test host. Of a TCP stream, it knows this from the acknowledgments. A UDP or ICMP stream begins with one ping, so that the devices on the way know each other's MAC addresses; if nobody answers that, it begins after a second.

### `[backbones]` or `[clouds]`

Both names mean the same. The graphical program calls it a cloud, draws it as one device, and fills in what is known about the regions of AWS, Azure and Google.

A backbone emulates the network between cloud regions. Each region acts as a small LAN with its own gateway. The backbone connects every listed region directly to every other, so a VM in one region can reach any other region with that pair's latency.

A backbone is `name|Description`, followed by:

| Line | Meaning |
|---|---|
| `-metrics\|file\|delay=rtt-ms\|bandwidth=kbps` | Metrics file for region pairs, and the units it uses. The path is relative to the topology file. |
| `-egress\|aws.egress` | Egress file with the prices of one cloud. Several can be given. See [Prices](#prices-of-a-cloud). |
| `-region\|name\|address=10.1.0.1/24\|dhcp=server` | Adds a region. Takes the same `address`, [`address6`](#ipv6), `dhcp`, `range` and `mac` settings as a router interface, plus `nat` (below). |
| `-reserve\|host.interface\|address` | DHCP reservation, as on a router. |
| `-oneway\|region\|region\|settings...` | The same as `-path`, but only from the first region to the second. |
| `-path\|region\|region\|settings...` | Replaces metrics for one pair, in both directions. Takes the same settings as a link; any not given still come from the metrics file. |

Units for `delay` are `rtt-ms` or `oneway-ms`; units for `bandwidth` are `kbps`, `mbps` or `gbps`.

**Connecting hosts.** Region names are device names, and must match the metrics file exactly. Every region has an `intX`, so `source.int1|aws.ap-south-2.intX` in `[links]` places a host in that region.

**Metrics.**

- The metrics file is directional: `A|B` applies to traffic from A to B. With `rtt-ms`, each direction uses half of its own entry, so a ping measures the average of the two entries.
- Every pair of listed regions needs an entry in both directions. A missing entry is an error unless a `-path` line sets both delay and bandwidth for that pair.
- With no `-metrics` line, pairs without a `-path` line have no impairment.
- `cost` is informational and does not affect forwarding. What traffic costs is worked out from the egress files.
- The file's `[metrics]` rules for combining paths, such as `ADD+1`, are not applied. The delay of a relay comes from the real relay VM.

**Forwarding.**

- Traffic between two regions always takes their direct path. The backbone never relays through a third region, even when that would be faster or cheaper.
- A region's gateway address is located in that region: pinging it from another region shows the full latency between them.
- Traffic between hosts in the same region does not cross the backbone, so its metrics do not apply.
- Each pair of regions has its own bandwidth limit in each direction, shared by all traffic between them.

#### Measurements for a replay

`mcfabric-cli replay load` and **Replay** in the graphical program read a folder of metrics files, to repeat how the delays between regions changed. This is not part of the topology file.

- There is one file for each time, usually each hour, with the time in its name: `summary-20250202-0500.metrics`. Names can also end in `.data`. If both are there for the same time, `.metrics` counts. Other files are ignored.
- They have the format of a metrics file. In `[edges]`, only `delay=` counts, which is a round trip in milliseconds: `aws.us-east-1|gcp.us-east1|delay=17.90`. Each direction gets half of its own entry. Other values, such as `bandwidth=`, can be there, but are not used.
- Only pairs of regions of the same cloud in the network count. A pair that is in no file keeps its delay.
- A value that is missing or 0 leaves the one before it. If hours are missing, the last one before the gap lasts until the gap ends.
- All paths change at once when an hour begins. Nothing is made up for the time in between.
- MCFabric keeps the delays that it needs in the network's own folder. Load the folder again after adding regions to the network.
- The delays from the replay replace those set by hand or by timed events when the next hour begins.

#### Prices of a cloud

An egress file says what one cloud charges, such as [aws.egress](examples/aws.egress). `cloud=aws` in its `[global]` section means the regions whose names begin with `aws.`. Prices are for each `datasize`, such as `1000G`.

```text
[global]
cloud=aws
datasize=1000G
currency=USD

[area|africa]
af-south-1

[region|us-east-1]
internet|90
intra-region|20
inter-region|20
area|africa|50
region|us-east-2|10
```

For traffic from a region, the most special price counts:

1. To another cloud, or to the internet: `internet`. Every region needs this one.
2. Between hosts in the same region: `intra-region`, or else `inter-region`.
3. To another region of the same cloud: a `region` line for it; or else an `area` line for an area that it is in; or else `inter-region`; or else `internet`. If it is in several areas with a price, the area that comes last in the file counts.

- Prices that depend on the amount, and free amounts, are not supported yet, and such a file is refused.
- `[egress]` in the topology file can replace single prices, for each GB: `aws.us-east-1|gcp.us-east1|0.05`, or `internet` instead of the second region. This works without an egress file too.
- `mcfabric-cli egress show` lists what was sent so far and what it cost.

**Internet access.** Adding `nat` to a `-region` line gives hosts in that region internet access through the computer's own connection, for example to install software. It is off by default, so tests stay isolated.

- Each region has its own setting. A region without `nat` cannot reach the internet through another region.
- Internet traffic does not cross the backbone, so no metrics apply to it.
- Traffic to any other region still uses the backbone and is never translated.
- As on a router, a region with `nat` gives out its own address as the DNS server and forwards the queries.

**Overlays.** MCFabric does not know about overlays or tunnels, which are built inside the VMs. The backbone therefore forwards every IPv4 protocol, including GRE and IPsec, and handles MTU limits correctly. Tunnel traffic is treated like any other traffic.

### `[links]`

Each link is `interface|interface|settings...`. An interface can be used in only one link, except `intX`. With no settings, no impairment is added.

| Setting | Meaning |
|---|---|
| `delay=5ms` | One-way delay, applied in each direction. |
| `rtt=10ms` | Round-trip delay; half is applied in each direction. Cannot be combined with `delay`. |
| `jitter=1ms` | Variation in the one-way delay. |
| `loss=1%` | Packet loss, applied in each direction. |
| `bandwidth=50mbps` | Rate limit in each direction. Units: `kbps`, `mbps`, `gbps`, or `bandwidth=unlimited`. |
| `queue=400ms` | The longest a packet may wait for its turn at the rate limit, in each direction. The default is 100 ms. |
| `mtu=1400` | The largest IP packet, in bytes, in each direction. See [MTU](#mtu). |
| `vlan=10`, `trunk=all` or `trunk=10,20` | Which VLANs it carries, for a link to a switch. See [VLANs](#vlans). |

- With `delay=50ms jitter=20ms`, the delay wanders between 30 and 70 ms, and is 50 ms on average. Every delay between them is as likely.
- Jitter never puts packets out of order, so packets that follow each other closely have similar delays. Tools that compare each packet with the one before it, as `iperf3` does, report less jitter than was set.
- Set no more jitter than delay. A delay cannot be less than zero, so more jitter makes the average delay longer.
- The rate counts whole Ethernet frames, so a download measures slightly less than the limit.
- `queue` is the size of the buffer in front of a rate limit, given as time. A packet that would wait longer is dropped. It has no effect without `bandwidth`.
- `queue` is separate from `delay`. A packet waits its turn first, then travels for the full delay, however long that is. On an idle link there is no wait.
- With a longer queue, a single TCP download over a long path can stay closer to the rate limit, but a busy link adds more delay. For a queue as long as the round trip, use `queue=400ms` on a path of about 400 ms.
- The default allows at least 32 full-size frames, which is longer than 100 ms below about 4 Mbps. A `queue` setting is used exactly as given.
- Packets waiting and travelling in one direction can use at most 64 MB in total. This only matters for combinations such as 1 Gbps with more than half a second of delay and queue.

Routers and region gateways appear in `traceroute`, in its UDP, ICMP and TCP modes. For an internet address, the lab's router is the first hop, but the internet's own routers do not appear, because MCFabric reaches the internet as an ordinary program. Use `traceroute -I` or `-T` there: the default UDP mode does not reach the destination.

A running network can be changed with `mcfabric-cli link set` and `path set`, using the same settings. That does not change the file.

### VLANs

VLANs split a switch into separate networks. Which VLAN a device is in depends on its link to the switch. In this network, `staff1` and `guest1` share a switch, and a router joins the two VLANs:

```text
[routers]
r1|Office Router
-iface|int1
-iface|int1.10|address=10.0.10.1/24|dhcp=server
-iface|int1.20|address=10.0.20.1/24|dhcp=server

[links]
r1.int1|s1.intX|trunk=all
s1.intX|s2.intX|trunk=10,20
staff1.int1|s1.intX|vlan=10
guest1.int1|s1.intX|vlan=20
```

- `vlan=10` puts the link in one VLAN, from 1 to 4094. This is called an access port. Without it, a link is in VLAN 1.
- `trunk=all` carries all VLANs, and `trunk=10,20` only those. Use it between switches, and to a router that joins VLANs. Frames on a trunk have an 802.1Q tag with the number of their VLAN, which can be seen in a recording. Those of VLAN 1 have none.
- `int1.10` on a router is VLAN 10 on the cable of `int1`, which must come before it. It has the settings of other interfaces, except `nat`. `int1` itself is VLAN 1, and can go without an address. In links, only `int1` is named.
- Without a trunk that carries its VLAN, `int1.10` is not connected to anything. This is allowed, as it is on real equipment.
- A virtual machine can use a trunk too. It gets the frames with their tags, so its operating system must be set up for that, for example with `sudo ip link add link eth0 name eth0.10 type vlan id 10` in Linux. MCFabric shows only its address in VLAN 1.
- A device whose link is in one VLAN cannot get into another by sending frames with tags. The switch drops them.
- Two links between the same switches are allowed if no VLAN uses both.
- A trunk needs no larger MTU: tags do not count.
- Firewall rules and costs use a VLAN's interface like any other, such as `r1.int1.10` in `[egress]`.
- `net macs` lists the VLAN of each MAC address.
- Test hosts and regions of clouds belong to one VLAN. Links that do not lead to a switch have none, except a trunk between two routers.
- Switches where no link has these settings pass on every frame as it is, also with tags.
- At most 64 different VLANs can be named in a file. They cannot be changed while the network runs.

### MTU

The MTU is the size of the largest IP packet that fits through a link. On real equipment it is a setting of the interfaces at both ends, so set it once for a whole network, with `mtu=` in `[global]`, or for a link between routers.

- **Routers** split a packet that is too big for the next link. If its sender forbids that, as TCP normally does, they answer "fragmentation needed" with the size that fits, and the sender uses smaller packets. Backbones do the same, for the smaller of the path's MTU and the MTU at the region it goes to.
- **Switches and VMs' own links** drop a packet that is too big without telling anybody, as real ones do. Small packets such as pings then work, while downloads stop. `link show` counts these as dropped.
- **DHCP** tells VMs the smallest MTU on their network, and Ubuntu uses it. A VM with a fixed address must be told by hand, for example with `sudo ip link set DEVICE mtu 1400`.
- When a link is changed while the network runs, VMs learn a new MTU only when they renew their address, after up to half an hour, or restart. Routers use the new value at once.
- Packets from the internet are always split when they are too big, because MCFabric cannot tell the sender.
- **Jumbo frames** are larger than 1500 bytes. Set `mtu=9000` in `[global]` to use them in the whole network. A VM uses them only if every link of its own network allows them, including those of other hosts on the same switch. The internet takes packets of at most 1500 bytes, so routers split larger ones or tell their sender. Pings to the internet get no answer above about 1400 bytes, whatever the MTU.

To see it work: `tracepath -n ADDRESS` finds the MTU of a path, and `ping -M do -s 1372 ADDRESS` sends 1400-byte packets that must not be split.

### `[egress]`

What traffic costs, as clouds charge for it. Each line is `interface|destination|price`, where the price is for each GB (10^9 bytes) that leaves at that interface:

```text
[egress]
app.int1|near|0.01
app.int1|10.0.2.0/24|0.02
app.int1|default|0.09
```

- This works like the rules of a firewall: the first line that fits counts, so put special destinations first. `default` fits everything that is left, and must be the last line of its interface. What fits none is free.
- A destination is a device, an interface such as `server.int1`, an address, or a subnet. The address of a virtual machine is found out while it runs. A device means all of its addresses, also those of [IPv6](#ipv6), of which a virtual machine can have up to 8. **An address or a subnet is only for its own kind:** `10.0.2.0/24` does not fit what goes to the same devices by IPv6, so add a line for `fd00:2::/64`. `default` fits both.
- Hosts, test hosts and routers can have costs. A switch has none: use the other end of the link. For traffic to the internet, use the router's `nat` interface.
- Whole IP packets count, with their headers. That of IPv6 has 20 bytes more, so the same data costs slightly more. Messages with which neighbors and routers find each other are free, like ARP. A packet that is lost on the way was sent, so it costs too, but not one that the link itself had no room for.
- Only the destination of the packet matters. For a relay that is the relay itself, which then pays for what it sends on.
- `currency=USD` in `[global]` is only a name. Default: `USD`.
- There are no steps for large amounts yet, such as a free first 100 GB.

`mcfabric-cli egress show` prints the costs so far. The prices can be changed while the network runs, for what is sent from then on.

### `[events]`

What happens at set times, to repeat a test in the same way:

```
[events]
0s|traffic|start|client
10s|link|r1.int2|down
20s|link|r1.int2|up
35s|link|r1.int2|delay=100ms|loss=1%
40s|power|r3|off
50s|path|aws.us-east-1|gcp.us-east1|delay=80ms
```

- The time is in `ms`, `s` or `min`, counted from when the events are started: with **Timed events** in the graphical program, or `mcfabric-cli events start`. With `events=auto` in `[global]`, they start together with the network, when virtual machines are not running yet.
- `link` names either end of a link, and `path` two regions of a cloud; `oneway` is the same only from the first to the second. After that come `down`, `up`, `reset`, or settings as in `[links]`. Settings that are not named stay as they are.
- `power` turns a device `off` or `on`. See [Failures](#failures).
- `traffic` starts or stops all traffic of the network, that of one test host, or one stream or listener, such as `traffic|start|client|web` or `traffic|stop|server|udp/5001`.
- Lines can be in any order. Events of the same time happen in the order of the file. There can be 256.
- The network stays as it is after the last event. Stopping the events, or starting them again, first puts back every link, path and device that they changed, and stops the streams that they started. Starting them twice gives the same conditions, but not exactly the same packets: which ones are lost is random.

### `[layout]`

Where the graphical program draws each device, as `name|x|y`: the middle of the device, in pixels from the top left. The editor writes this section, and it has no effect on the network. If any device is missing from it, all of them are arranged automatically.

### Routing

Routers can be linked to each other, directly or through a switch. Each end needs an address in the same subnet, usually a small one such as `10.0.12.1/30` and `10.0.12.2/30`. Every router then knows the way to every network, without any configuration.

- With `routing=hops`, packets take the way with the fewest routers.
- With `routing=latency`, they take the way with the least total `delay`. Jitter, bandwidth and loss do not count. Between ways with equal delay, the one with the fewest routers is used.
- With `routing=throughput`, they take the way whose slowest link has the most `bandwidth`. A link without a bandwidth limit is faster than any with one. Delay, jitter and loss do not count, and neither does how busy a link is. Between equals, the one with the fewest routers is used.
- If ways are equal in every respect, one is chosen, and always the same one.
- The routes are worked out when the network starts, and again when something [fails](#failures) or is repaired. Changing a link's delay or bandwidth while the network runs does not change them.
- If several routers have `nat`, each uses its own, and other routers use the nearest one, by the same rule.
- A router that can reach the internet through another one also gives out its own address as the DNS server. The queries it forwards do not cross the lab's links, so their delays do not apply to DNS.

#### Manual routes

With `routing=manual`, each router knows only the networks that it is linked to. All others need a `-route` line below the router, with the network and the address of the next router:

```text
[global]
version=1
routing=manual

[routers]
r1|Router 1
-iface|int1|address=10.0.1.1/24
-iface|int2|address=10.0.12.1/30
-route|10.0.2.0/24|10.0.12.2
-route|default|10.0.12.2
```

- `default` is for every network that no other route fits. If several routes fit, the one to the smallest network counts.
- For IPv6, write both with IPv6 addresses: `-route|fd00:2::/64|fd00:12::2`, or `-route|::/0|fd00:12::2` for all others. IPv4 and IPv6 need routes of their own.
- The next router's address must be on one of the router's own networks. It can also be a virtual machine that passes on packets.
- Answers need a way back. If a router on the way does not know the network that a ping came from, the ping gets no answer.
- Wrong routes are allowed. If routers send a packet in a circle, it is dropped after 64 routers at most, and `net trace` shows the circle.
- A router with `nat` uses the internet for everything that it has no route for, like a home router. Other routers need a default route that leads to it.
- Routers do not look for another way when something [fails](#failures). But if a router's own cable is out, it does not use the routes through that, and a route to a larger network can take their place.
- With other settings of `routing=`, the `-route` lines are kept but not used.

While the network runs, routes can be changed at once. The graphical program keeps the changes in its copy of the file, and `net keep` does so from scripts:

```text
mcfabric-cli route add missing-route r3 10.0.1.0/24 10.0.23.1
mcfabric-cli route remove missing-route r3 10.0.1.0/24
mcfabric-cli net keep missing-route
mcfabric-cli net routes missing-route r3
```

#### Limits

Version 1 has these limits, and reports an error when a file breaks one:

- A backbone cannot be connected to a router.
- A LAN has at most one DHCP server among its routers.
- Links must not form a loop. With VLANs, this is for each VLAN by itself.
- Subnets of different networks must not overlap.
- A router has at most one `nat` interface.

### Firewalls

A router can have a list of rules for the packets that come to it. Write them below the router:

```text
[routers]
r1|Company Router
-iface|office|address=10.0.1.1/24
-iface|servers|address=10.0.2.1/24
-rule|allow|any|web|tcp/80
-rule|reject|10.0.1.0/24|internet|tcp/25
-rule|allow|10.0.1.0/24|any|any
-otherwise|block
```

A rule is `-rule|action|from|to|what`:

| Field | Choices |
|---|---|
| Action | `allow`; `block`, which drops the packet silently; or `reject`, which also tells the sender |
| From, to | `any`, `internet`, a device, an interface such as `client.int1`, an address, or a subnet. Both can be of IPv6, such as `fd00:1::/64` |
| What | `any`, `icmp`, `tcp`, `udp`, a port such as `tcp/80`, or ports such as `udp/5000-5010` |

- The first rule that fits counts. `-otherwise|block` or `-otherwise|reject` is for packets that fit none. Without it, they are allowed.
- A port is the one that a packet goes to.
- `internet` is every address that is not on a network of the lab.
- The firewall remembers what it let through. Answers to that pass, and so do error messages about it, as `traceroute` needs them. It forgets a TCP connection an hour after its last packet or 30 seconds after it was closed, and everything else after two minutes.
- If answers take another way, past the firewall, it does not see the connection begin. It then judges the next packets like new ones.
- Rules are for packets to other networks and for those to the router itself, such as pings and DNS queries. DHCP always works, and so do pings from the router itself.
- Virtual machines ask their router for the addresses of names. If everything else is blocked, allow that with a rule such as `-rule|allow|any|r1|udp/53`, or the internet seems not to work.
- Packets between devices on the same network do not pass a router, so its rules do not apply to them.
- A host's name means the address that its virtual machine has now. Until that is known, the rule fits nothing.
- With [IPv6](#ipv6), rules with `any`, `internet` or the name of a device are for both IPv4 and IPv6, and `icmp` is also ICMPv6. **An address or a subnet is only for its own kind.** If `10.0.1.0/24` is blocked, its devices still get through by IPv6, until `fd00:1::/64` is blocked as well. `0.0.0.0/0` is all of IPv4, and `::/0` all of IPv6.
- A virtual machine can have several IPv6 addresses. Its name means all that it uses now, up to 8. The messages with which neighbors and routers find each other always work, like DHCP.
- An IPv6 packet whose ports cannot be found, since they are missing from its first piece, passes only a router without rules.
- Clouds have no firewall yet.

While the network runs, rules can be changed at once, also for connections that are open. The graphical program keeps the changes. From scripts:

```text
mcfabric-cli firewall show firewall r1
mcfabric-cli firewall add firewall r1 allow visitor web icmp        # or with a number at the end, for its place
mcfabric-cli firewall remove firewall r1 3
mcfabric-cli firewall otherwise firewall r1 reject
mcfabric-cli net keep firewall
```

### Failures

While a network runs, a link can be taken down, and a router, switch, test host, cloud or region can be turned off:

```
mcfabric-cli link set three-routers r1.int2 down
mcfabric-cli net power three-routers r2 off
```

- Until the time in `reroute=` has passed, routers do not know about it, and packets that go there are lost. Then all of them change to the best ways that are left. A repair takes as long to be noticed. After several changes, each is noticed at its own time. Real routers need from much less than a second to a minute, depending on their routing protocol and its settings. This one time stands for all of that.
- With `reroute=off`, routers never change their ways.
- If no way is left, routers answer that the network cannot be reached.
- The network between two routers whose link is down cannot be reached at all, and neither can the addresses that they have there.
- A device that was turned off has forgotten its ARP or MAC address table when it is turned on again.
- If a region is turned off, everything linked to it is cut off, also from each other. Other regions go on. A cloud does not send traffic between two regions through a third one.
- A host cannot be turned off here, because it is a virtual machine. Take its link down, or stop the virtual machine.
- Failures last until they are repaired or the network stops. They are not kept in the file.

## MAC addresses

MCFabric uses *locally administered* unicast addresses, which are set aside for private use and never assigned to a hardware vendor. Their first byte ends in `2`, `6`, `A` or `E` in hexadecimal.

| Used by | Address | How it is chosen |
|---|---|---|
| Routers, test hosts and region gateways | `02:4D:43:xx:xx:xx` | First three bytes of the SHA-256 hash of `device.interface`, e.g. `r1.int2`, or of the region name |
| VMs | `52:54:00:xx:xx:xx` (QEMU's usual prefix) | Random when the VM is created, then saved with the VM |

- A router keeps the same MAC address on every run, on every computer, unless it is renamed. This keeps captures comparable.
- Two topologies may contain the same router MAC address. This is safe because running topologies are isolated from each other.
- Duplicate addresses within one topology are an error. `mac=` can resolve a clash.
- Cloning a VM must give the clone new MAC addresses.
- Switches need no MAC address, because they only forward frames.

A reservation names a host interface, not a MAC address. MCFabric looks up the MAC address of whichever VM is attached there, so replacing the VM does not require editing the file.

DHCP leases are tracked by MAC address, not by the client ID the guest sends. Cloned Linux VMs can send identical client IDs, which would otherwise give them the same address.

## Not in version 1

- Firewalls of clouds.
- Vegas and BBR for the TCP streams of test hosts.

## Still to be designed

- Different settings for each direction of a link.
