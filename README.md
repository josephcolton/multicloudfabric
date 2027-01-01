# multicloudfabric
Multi-Cloud Fabric for connecting virtual machines.


Licensed under the GNU GPL, version 3 or later.

**Status:** early development. `mcfabric` is a graphical program for creating, installing and running virtual machines, and connecting them through a network described in a text file. `mcfabric-cli` does the same from scripts, and can also change links while they are in use. See [docs/mvp.md](docs/mvp.md) for the plan.

![A network with two routers, two switches and five hosts, drawn as a map in MCFabric](docs/images/network.png)

| How busy a link is | Delays and costs between clouds |
|---|---|
| ![Graphs of the traffic, saturation, latency and loss of a link that is full](docs/images/link-statistics.png) | ![A table of the delay, bandwidth, price, traffic and cost between regions of three clouds](docs/images/cloud-regions.png) |

These are the examples [cross-traffic.topology](docs/examples/cross-traffic.topology) and [three-clouds.topology](docs/examples/three-clouds.topology).

## Install MCFabric on Windows

It needs Windows 11, or Windows 10 version 1809 or later, on an Intel or AMD computer. Administrator rights are needed only for steps 3 and 4.

1. Download `MCFabric-VERSION-setup.exe` from the [releases page](https://github.com/josephcolton/multicloudfabric/releases), and run it. If no release is listed there yet, [make it](#make-the-windows-installer) from a build.
2. The installer is not signed, so Windows may say that it protected your PC. Press **More info**, then **Run anyway**. If Windows says that **Smart App Control** blocked it, there is no such button: it runs only after Smart App Control is turned off in Windows Security, which lowers the computer's protection.
3. If QEMU is missing, the last page opens its download page. Install it in the folder it suggests.
4. Start MCFabric from the Start menu, or from the desktop if you kept **Put an icon on the desktop** on the last page. If Windows Hypervisor Platform or the processor's virtualization is off, it says how to turn it on.
5. To keep MCFabric on the taskbar, right-click its icon there while it runs, and choose **Pin to taskbar**. Windows does not let an installer do that.

Example networks are put in the `MCFabric` folder in your documents. Installing a newer version keeps them as they are, along with your virtual machines. Removing MCFabric, in Windows **Settings > Apps**, also keeps both. Virtual machines are in `%LOCALAPPDATA%\MCFabric` unless you chose another folder, whose full name can have up to 147 characters. They can be deleted in MCFabric before removing it.

## Install Ubuntu in a virtual machine

1. Download an installer (ISO file) from ubuntu.com.
2. Start MCFabric. A build puts it in `build\mingw\mcfabric.exe`. If the computer is not ready to run virtual machines, it says what to do.
3. Press **New**, choose a name and the ISO file, and press **Create**. Ubuntu Desktop needs about 4 GB of memory and Ubuntu Server about 2 GB. **Network** can put it in one of your networks from the beginning.
4. Follow the installer in the window that opens. The host name, user and password are chosen there.
5. When it asks to restart, let it, and press Enter if it says to remove the installation medium. After it has started again, shut it down and press **The installation is finished**.

**File > Keep virtual machines in another folder** chooses where they are kept, such as a bigger disk, and can move everything there. Turn all virtual machines and networks off first. The old files are deleted only after everything was copied and checked, so it can be canceled until then. If the disk is almost full, MCFabric warns you. `MCFABRIC_HOME` or `mcfabric --home FOLDER` does the same, and `mcfabric-cli` uses only `MCFABRIC_HOME` or its own `--home`. `mcfabric-cli move FOLDER` moves everything too.

### Keep a virtual machine on another drive

When you create a virtual machine, **Store it in** offers the folder of all virtual machines, and **Another folder**. Its disks then go in a new folder there, with its name. Folders that you used before stay in the list.

To move one that exists, shut it down and choose **Machine > Move to another folder**. The old files are deleted only after the copy was checked. In the same way you can move it back.

- The drive must be connected when you use that virtual machine. It must allow big files, as NTFS and exFAT do, but FAT32 does not.
- Do not unplug the drive while the virtual machine is on. Nothing is saved from then on, and MCFabric warns you. Plug it back in, then use **Power off** and **Start**.
- Old USB drives are very slow for this. Use a fast one, or move the virtual machine to the disk of your computer to run it.
- Its settings stay with the others, and so does its image. If you move everything to another folder later, these disks stay where they are.
- Do not move or rename the folder yourself. **Delete** also deletes the disks there. If the drive is not connected then, they stay on it.
- On Windows, the name of the folder cannot have accented letters.

### Add a disk

To practice partitions and file systems, give a virtual machine more disks, up to four:

1. Shut it down. Choose it, and press **Settings**.
2. Choose a size, press **Add a disk**, and then **OK**. The list shows what Linux will call it, such as `/dev/sdb`.
3. Start it. The new disk is empty, so partition it, format it and mount it.

- The first disk is `/dev/sda` in virtual machines installed from an ISO, as in most instructions. In those made from a cloud image or by MCFabric 0.1, it is `/dev/vda`, and the next is `/dev/vdb`.
- Before removing a disk, delete its line from `/etc/fstab`, or the virtual machine may not start.
- An image is made only from the disk that holds the system.

### Use a folder as a USB drive

A folder of your computer can work as a USB drive in a virtual machine, to bring files in and out without a network, or to practice mounting:

1. Choose the virtual machine, and press **Plug in a USB drive**. Choose a folder, and press **Plug in**. This works while the virtual machine is on or off. The window says how many files the folder has. A big one can take several minutes, and MCFabric shows how much is copied. **Cancel** stops it.
2. Ubuntu Desktop shows the drive in the dock and in Files, as **MCFABRIC**. Click it to see your files. In a terminal, they are in `/run/media/USER/MCFABRIC`, or `/media/USER/MCFABRIC` in older versions. On a server, `lsblk` shows its name, such as `/dev/sdb1`. Mount it with `sudo mount /dev/sdb1 /mnt`.
3. When you are done, eject the drive in Ubuntu, or type `sudo umount /mnt`. Then press **Unplug the USB drive** in MCFabric. New and changed files are now in your folder.

- The drive has a copy of the folder, so neither side sees new changes of the other until you unplug the drive and plug it in again.
- Several virtual machines can have the same folder at the same time. Each gets its own drive, and what was changed on it is added to the folder when you unplug it.
- No change is lost. If a file was changed on the drive and in the folder, both are kept. The one from the drive gets a new name, such as `report (from server1).txt`.
- If files were deleted on the drive, MCFabric asks whether to delete them in the folder too.
- The drive stays plugged in when the virtual machine is off. Unplug it then to copy the files back.
- If the virtual machine still uses the drive, MCFabric warns you, because files may not be complete. If you unplug it anyway, no file in the folder is replaced.
- As on most real USB drives, the files have no Linux owners or permissions, and a file must be smaller than 4 GB. The folder can hold up to 16 GB.

### Insert a CD or DVD

Every virtual machine has a CD and DVD drive. It reads ISO files, which are copies of discs:

1. Choose the virtual machine, and then **Machine > CD or DVD**. Choose the file, and press **Insert**. This works while the virtual machine is on or off.
2. Ubuntu Desktop shows the disc in the dock and in Files. On a server, mount it with `sudo mount /dev/sr0 /mnt`.
3. To take it out, choose **CD or DVD** again, and press **Eject**. To change discs, just insert the next one.

- The file stays where it is and is never changed. Several virtual machines can use the same one at the same time.
- The disc stays in the drive when the virtual machine is off, and its file must be there when you start it again.
- While an installer is in, it has a drive of its own, so the other one is `/dev/sr1`.
- Copies in BIN and CUE files do not work. Convert them to ISO first, which leaves out music tracks.
- On Windows, the path of the file cannot have accented letters.
- A virtual machine that was started by MCFabric 0.2.0 or older gets the drive when you turn it off and on.

### Go back when something breaks

A snapshot remembers everything on the disks of a virtual machine. Take one before you try something risky:

1. Shut the virtual machine down. Choose it, and press **Snapshots**.
2. Write a name, such as "Before the firewall lab", and press **Take a snapshot**. This takes a moment and hardly any space.
3. If something breaks, open **Snapshots** again, choose the snapshot, and press **Go back to it**. Everything done since then is erased. If the virtual machine is on, it is started again by itself.

- You can go back to the same snapshot any number of times, and to an older or newer one.
- A snapshot is only of the disks, not of running programs. Memory, processors and the network stay as they are set now.
- The disk's file grows as you change things after a snapshot. Deleting a snapshot makes room inside that file, but does not make the file smaller.
- A disk that was added after a snapshot stays as it is when you go back.
- Snapshots are inside the virtual machine's disks, so they are no backup if those are lost. **Go back to the image** and **Delete** erase them too, and everything on the other disks.

## Connect virtual machines to a network

1. In `mcfabric`, choose the **Networks** tab. Press **New network** to make a small network or to [draw one](#draw-a-network), or **Open topology** to use a topology file, such as [small-lan.topology](docs/examples/small-lan.topology).
2. Click a host on the map. In its window, choose a virtual machine for it, or press **Create a virtual machine**. The network can be on or off.
3. Press **Start** to turn the network on, then **Start** in the host's window to turn on its virtual machine. The map shows its address once it has been seen on the network.

The window of a host does all that the **Virtual machines** tab does: start, shut down, power off and settings, and under **More** snapshots, the installer, images and deleting. A virtual machine must be off to change its settings or to put another one at its host.

Every network you make or open stays on the **Networks** tab, also after closing MCFabric, so there is no need to open it again. **Open recent**, in the **File** menu, brings back one you used lately. The networks are kept in `%LOCALAPPDATA%\MCFabric\networks` on Windows and `~/.local/share/mcfabric/networks` on Linux, or in the folder chosen above. Topology files are first looked for and saved in `MCFabric` in your documents folder, and after that in the folder you used last.

MCFabric keeps its own copy of a topology file. After changing the file in a text editor, stop the network and open the file again. To try other link settings, no file is needed: see [Change links](#change-links-while-the-network-is-on).

**Start VMs** turns on all virtual machines of the network that are off, at the same time. Starting the network does not start them.

## Change links while the network is on

Click a link on the map, set its delay, jitter, loss, bandwidth or [MTU](docs/topology_format.md#mtu), and press **Use these settings**. The change works at once, and the virtual machines and their programs keep running. **Unplug the cable** cuts the link, and **Back to normal** returns to the settings that the network was saved with.

The **Statistics** tab of that window shows how busy the link is, in [graphs](#see-how-busy-the-links-are). **Record traffic** saves every frame on the link, and **Open in Wireshark** shows them, also while it records. Wireshark is free, from [wireshark.org](https://www.wireshark.org). Recordings are in `MCFabric/Recordings` in your documents. One stops by itself at 500 MB, or when the window closes. At a host's link, it shows what the virtual machine sends and receives.

The changes last until the network is turned off. Routers do not take another way when a link gets slower, only when it [fails](#see-what-happens-when-something-fails). To repeat a test under many conditions, use a script: see [Run experiments](#run-experiments).

### See how busy the links are

The **Statistics** tab shows the traffic, saturation, latency and lost frames of each link, once a second. Choose a link to see its graphs, with the present, average and highest values of each direction.

- Saturation is how much of the link's bandwidth is used, so only links with a bandwidth limit have one.
- Latency is the time that frames spend on the link, one way: its delay, and the wait for their turn when it is full. It is not known while nothing passes.
- It starts to measure when you open the tab, here or in the window of a link, and goes on while you do other things, so that you can change a link and see the effect. **Pause** stops it. Nothing is kept when MCFabric closes.

For scripts, `link show` has the frame counts, and [link_sweep.py](docs/examples/link_sweep.py) saves the results of tests.

### See what happens when something fails

While a network is on, you can make a part of it fail:

- **A link:** right-click it on the map and choose **Unplug the cable**.
- **A router, switch, test host or cloud:** right-click it and choose **Turn off**, or use the button in its window. A cloud can also lose a single region.

The map shows in red what has failed. After one second, routers notice it and send packets another way, if there is one. In [three-routers.topology](docs/examples/three-routers.topology), unplug the cable between Router 1 and Router 2, and use **Traceroute** from Test Host 1 to Test Host 2 before and after.

In the editor, **Failures noticed after** sets how long routers take. See [Failures](docs/topology_format.md#failures). From scripts, use `mcfabric-cli link set three-routers r1.int2 down` and `mcfabric-cli net power three-routers r2 off`.

### Let things happen at set times

**Timed events** can unplug cables, turn devices off, change links, and start traffic, each at its own second. This repeats a test in the same way every time, so that you can compare results.

1. Click an empty place in the editor, and press **Timed events**. Add what should happen, and when. You can also add events while the network is on. Those last until it is turned off.
2. Start the network. On the **Networks** tab, press **Timed events**, and then **Start**.
3. Look at the map, or at the graphs on the **Statistics** tab.

**Start again** first puts everything back that the events changed. In [failures.topology](docs/examples/failures.topology), a download and a video lose their link, move to another way, and return.

From scripts:

```text
mcfabric-cli net start failures.topology
mcfabric-cli events start failures --wait             # prints each event, and ends after the last
mcfabric-cli traffic show failures
mcfabric-cli events add failures 25s link r2.int3 down
mcfabric-cli events stop failures                     # and puts everything back
```

### Use clouds

A **Cloud** is one device with regions of AWS, Azure, Google, or your own. Hosts, test hosts and switches are linked to a region, and traffic between regions meets a measured delay and bandwidth, and costs what the cloud charges. [three-clouds.topology](docs/examples/three-clouds.topology) has one region of each.

1. In the editor, drag **Cloud** to the drawing. Under **Regions**, type a name or place such as `Virginia`, choose it, and press **Add**.
2. Link hosts to the cloud, and choose the region that each is in.
3. **Between regions** shows the delay, the bandwidth and the price from each region to each other, inside it, and to the internet. Double-click a line to change it.

While the network is on, click the cloud to see how much went where and what it cost so far. The delays, bandwidths and prices can be changed there too, until the network is turned off.

The delays were measured in February 2025 and the prices are list prices from April 2025. Prices that fall with the amount and free amounts are not included. To use other data, write a topology file with your own [metrics and egress files](docs/topology_format.md#prices-of-a-cloud), and open it.

### Replay measured delays

The delays between regions of real clouds change from hour to hour. If you have measured them, a running network can repeat that, to see how a relay or an overlay reacts.

1. Start the network, click the cloud, and choose **Replay**.
2. Press **Choose measurements**, and choose a folder with a file for each hour, such as `summary-20250202-0500.metrics`. To try it, choose [made-up-day](docs/examples/made-up-day), which goes with [three-clouds.topology](docs/examples/three-clouds.topology). Its numbers are not real.
3. Set the first and last hour, and how long a measured hour lasts, and press **Start**.

**Pause** stays at an hour, and the slider goes to another one. **Stop** gives the paths the delays from before.

- Only the delays change. Bandwidth, loss and prices stay as they are in the network.
- Going faster than real time shortens only the measured hours. TCP, and programs that check their paths every few minutes, react as slowly as always. For those, let an hour last longer.

From scripts:

```text
mcfabric-cli replay load three-clouds made-up-day
mcfabric-cli replay start three-clouds from=20250101-0800 to=20250101-1300 hour=60s --wait    # prints when each hour begins
mcfabric-cli replay jump three-clouds 20250101-1000
mcfabric-cli replay stop three-clouds
```

See [the format of the files](docs/topology_format.md#measurements-for-a-replay).

### See what traffic costs

Clouds charge for data that leaves. To model that, click a link and open **Egress cost**, or set it for the link in the editor. **Add** a price per GB for each destination, and one for **Everywhere else**. As in a firewall, the first line that fits counts.

The list shows how much went to each destination and what it cost so far. **Egress costs** on the **Statistics** tab shows the whole network. **Count from 0** begins a new test. [egress-costs.topology](docs/examples/egress-costs.topology) needs only one switch: press **Start all** in the window of **App**, and compare.

From scripts:

```text
mcfabric-cli egress show egress-costs
mcfabric-cli egress set egress-costs app.int1 user 0.05       # or an address, a subnet, or default
mcfabric-cli egress clear egress-costs
```

See [`[egress]`](docs/topology_format.md#egress) for what counts.

## Draw a network

Press **New network** and choose **An empty drawing**, or choose a network and press **Edit**. Editing a network that is on turns it off first.

1. Drag routers, switches, hosts and test hosts to the drawing. A host is a place for a virtual machine.
2. Press **Link**, then drag from one device to another. Press **Link** again when you are done.
3. Click a device or link to change its settings, such as a router's internet access, or a link's delay. Click an empty place for the network's own settings, such as **Routing**: whether routers prefer the lowest hop count, the lowest latency or the highest throughput, or have [routes that you set](#set-routes-by-hand).
4. Press **Save and start**. If the drawing has test hosts, this button is **Save, start and test**, and opens the window for [pinging from one](#test-a-network-without-virtual-machines).

To remove a link, right-click it, or click it and press **Delete**. The panel on the right also lists the links of a device, each in a box that opens.

Devices get addresses as they are linked. Changing a router's address moves everything on that network along. **Undo** takes back any change.

**Save** changes the network in MCFabric, but not the topology file it was opened from. To share a network or hand it in, use **File > Export topology**. To delete a network, right-click it in the list and choose **Delete**. It must be off. Comments in a topology file are not kept once the network has been edited.

## Test a network without virtual machines

A **test host** is a simulated machine that answers ping and traceroute. [three-routers.topology](docs/examples/three-routers.topology) has three routers, each linked to the other two, with a switch and a test host on each. The installer puts it in the `MCFabric` folder in your documents.

1. Open it on the **Networks** tab and press **Start**.
2. Click a device on the map to open its window. While the network is off, double-click a device to turn the network on first. The right mouse button shows the same choices in a menu.
3. Choose what to do with the icons at the top:

| Icon | On | Shows |
| --- | --- | --- |
| **Ping**, **Traceroute** | Routers, test hosts | Whether another device answers, and the routers on the way to it |
| **TCP ping** | Routers, test hosts | How long a TCP port of a virtual machine or a server on the internet takes to answer, such as 22 for SSH, and whether it is open or closed |
| **Routing table** | Routers, test hosts | Where it sends packets for each network |
| **Firewall** | Routers | Which packets it lets through, and how many fitted each rule |
| **ARP table** | Routers, test hosts | The MAC address it knows for each IP address nearby |
| **MAC address table** | Switches | Which MAC addresses are at each port |

The ARP and MAC address tables fill as traffic passes, and the window keeps them up to date. **Clear** empties one, to watch it fill again. A virtual machine keeps its own tables: use `ip route` and `ip neigh` in Ubuntu.

Routers find the way to every network themselves. `routing=` in the topology file chooses the way with the fewest routers (`hops`, the default), the least delay (`latency`) or the most bandwidth on its slowest link (`throughput`). In the editor this is **Routing**. See [Routing](docs/topology_format.md#routing).

From scripts:

```text
mcfabric-cli net start three-routers.topology
mcfabric-cli net ping three-routers test1 test3
mcfabric-cli net trace three-routers test1 10.0.2.10
mcfabric-cli net routes three-routers r1
mcfabric-cli net arp three-routers r1
mcfabric-cli net macs three-routers s1
mcfabric-cli net clear three-routers s1
```

### Set routes by hand

Normally, routers find every way themselves. To practice routing, let them know only what you tell them:

1. In the editor, click an empty place and set **Routing** to **Manual**. **Fill in all routes** gives you a network that works, and **Remove all routes** an empty one to start from.
2. Click a router. Under **Routes**, press **Add a route**, and choose a network and the next router. **Everything else** is the default route.
3. Start the network, and test it with **Ping** and **Traceroute**.

You can also change routes while the network is on: open a router and choose **Routing table**. Changes work at once, and are kept.

In [missing-route.topology](docs/examples/missing-route.topology), Test Host 1 cannot reach Test Host 3, because one route is missing. Use **Traceroute** from both ends to find out where, and add it. See [Manual routes](docs/topology_format.md#manual-routes) for the rules and the commands for scripts.

### Protect a network with a firewall

Every router has a firewall. It lets everything through until you add rules, such as "allow web pages from anyone to the web server".

1. In [firewall.topology](docs/examples/firewall.topology), a company has an office and a web server. Everybody may see its web pages, but only the office may do anything else. Start it, and click **Company Router**.
2. Choose **Firewall**. The first rule that fits counts, so the order matters: use **Up** and **Down**. **Everything else** says what happens to packets that fit no rule. The table counts the packets of each rule.
3. Test it. Open **Visitor**, choose **TCP ping**, and try **Web Server** at port 80 and at port 22. Then try **Ping** to **Office PC**.

Answers to what was let through always come back, so a rule is only needed for the side that starts. **Block** drops packets silently, and the sender waits in vain. **Block and tell the sender** answers that it is not allowed.

Rules can also be set in the editor: click a router and open **Firewall**. While the network is on, changes work at once, also for connections that are open, and they are kept. See [Firewalls](docs/topology_format.md#firewalls) for the format and the commands for scripts.

### Split a switch into VLANs

A VLAN is a separate network on the same switches. Devices in different VLANs cannot reach each other without a router, even if they share a switch.

1. In [vlans.topology](docs/examples/vlans.topology), staff are in VLAN 10 and guests in VLAN 20, on two floors. One cable, a **trunk**, carries both VLANs between the switches, and another one to the router. Start it.
2. Open **Staff 1** and **Traceroute** to **Staff 2**: there is no router on the way. Then to **Guest 1**, on the same switch: the packets go up to the router and back.
3. Click **Floor 1** to see its MAC address table, with the VLAN of each device.
4. To see the tags, click the link between the switches, record its traffic while you ping, and open it in Wireshark.

To make your own, open the editor:

- Click a link to a switch and set its **VLAN**. For a link between switches, set **Carries** to **All VLANs (trunk)**.
- To join VLANs, click the router, open its interface, and press **Add** beside **Add a VLAN**. The router gets an address in that VLAN over the same cable. Test hosts there get a new address that fits.
- To let only some traffic through between VLANs, use the router's firewall.

VLANs can be changed only while the network is off. See [VLANs](docs/topology_format.md#vlans) for the format.

### Use IPv6

In versions after 0.2.1. In the editor, click the background and tick **Use IPv6 too**. Every router, region of a cloud and test host gets IPv6 addresses beside the others, which can be changed at each interface. Start the network, and the virtual machines make their own IPv6 addresses within a few seconds. Routers find the ways, also around a failure, and the **Routing table** and **ARP table** show both kinds of addresses.

To try it, type this in Ubuntu, with an address of the other virtual machine from `ip -6 addr`:

```sh
ping fd00:2::5054:ff:fe12:3456
tracepath -6 fd00:2::5054:ff:fe12:3456
```

Test hosts and routers can use it too: in the **To** list of **Ping**, **TCP ping** and **Traceroute**, choose a device with its IPv6 address. From scripts, end the command with `-6`, as in `mcfabric-cli net ping my-network r1 server -6`.

[Firewalls](#protect-a-network-with-a-firewall) check IPv6 too. A rule about a device is for all its addresses, but one about a network like `10.0.1.0/24` is only for IPv4. Add a second one for its IPv6 network, such as `fd00:1::/64`, or its devices get around the first. The form for a rule reminds you. [Egress costs](#see-what-traffic-costs) work the same way: a price for a device or **Everywhere else** counts both kinds, and one for a network only its own.

In a virtual machine, [tcpping](https://github.com/josephcolton/tcpping) tests TCP ports over IPv6, with `tcpping -6 -p 22` and an address.

For the [traffic of test hosts](#make-traffic), tick **Use IPv6** in the form of a stream. What listens or is forwarded at their ports works with both kinds.

IPv6 works inside the network, not to the internet. See [IPv6](docs/topology_format.md#ipv6).

## Make traffic

A [test host](#test-a-network-without-virtual-machines) can also send bulk traffic, and count what arrives. Use it to load a link, to see how other traffic fares beside it, or to check the graphs and recordings. It needs no virtual machine. In [cross-traffic.topology](docs/examples/cross-traffic.topology), a video of a steady speed and a TCP download share a slow link.

1. In the editor, choose a **Test Host**. Under **Traffic**, press **Send** to add a stream: where it goes, UDP, TCP or ICMP, its speed, and its ports. A new test host already listens at port 5001. Press **Listen** for more ports.
2. Start the network. Nothing is sent yet.
3. Click a test host, and choose **Traffic**. **Start** begins one stream, and **Start all** everything in the network. The table shows the speed, what arrives, the losses and the delay.

TCP finds out by itself how fast it can send. A graph shows its congestion window while it does, and you can choose between **CUBIC**, **Reno** and **Tahoe**. To compare them, add a stream with each and choose one after the other in the table. See [how they differ](docs/topology_format.md#test-hosts).

A stream can go to a virtual machine too, and a virtual machine can send to a test host. Streams can be added and changed while the network is on. Those changes last until it is turned off.

From scripts:

```text
mcfabric-cli traffic start cross-traffic               # or only: traffic start cross-traffic video film
mcfabric-cli traffic show cross-traffic
mcfabric-cli traffic send cross-traffic video film sink udp rate=20mbps    # change it, or add another
mcfabric-cli traffic listen cross-traffic sink udp 7000
mcfabric-cli traffic window cross-traffic bulk copy > window.csv           # its congestion window, for a spreadsheet
mcfabric-cli traffic stop cross-traffic
```

The settings are those of [`[test-hosts]`](docs/topology_format.md#test-hosts).

### Relay traffic

A test host can also send what comes to one of its ports on to another device, like a relay in the cloud. In the editor, or in its window under **Traffic**, press **Forward**: choose the port here, the device it goes on to, and the port there.

In [relay.topology](docs/examples/relay.topology), the direct way is slow, and the way through a relay is fast but costs more. Start one stream at a time in the window of **Client**, and compare the speed with the [egress costs](#see-what-traffic-costs). From scripts, use `mcfabric-cli traffic forward relay relay tcp 8080 server 80`.

## Build and test

On Windows, this needs MSYS2 (UCRT64 GCC), CMake, Ninja, Python 3 and libslirp (`mingw-w64-ucrt-x86_64-libslirp`). If libslirp is not installed in MSYS2, set `MCF_SLIRP_ROOT` to the folder that holds it. On Linux, this needs GCC, CMake 3.21 or later, Ninja, Python 3 and libslirp 4.7 or later with its development files. On Ubuntu 26.04, install `gcc libc6-dev cmake ninja-build python3 libslirp-dev`, and `qemu-system-x86 qemu-utils` to run VMs. On Alpine, install `gcc musl-dev cmake ninja python3 libslirp-dev`. Then use the `linux` preset instead of `mingw`.

```text
cmake --preset mingw
cmake --build --preset mingw
ctest --preset mingw
```

The graphical program needs a C++ compiler and Qt 6.4 or later (`mingw-w64-ucrt-x86_64-qt6-base` in MSYS2; `g++ qt6-base-dev` on Ubuntu, and `qemu-system-gui` for the VMs' windows). The `mingw` preset looks for Qt where this project's development computer has it, so change `CMAKE_PREFIX_PATH` in `CMakePresets.json`, or add `-DMCF_GUI=OFF` to leave out the graphical program.

### Make the Windows installer

This needs NSIS (`mingw-w64-ucrt-x86_64-nsis` in MSYS2). If `makensis` is not in the `PATH`, set `MAKENSIS` to it, as the `mingw` preset does for this project's development computer.

```text
cmake --build --preset mingw --target installer       # makes build/mingw/MCFabric-VERSION-setup.exe
python tests/package/test_installer.py                # installs, upgrades and removes test copies
```

The version comes from `project()` in `CMakeLists.txt`. The installer includes the source code and the licenses of the libraries. After updating a library, update its version in `packaging/windows/libraries.txt`.

### Publish a release

CI makes and tests the installer for every pull request, and keeps it for a week with the results of the run. To publish a version:

1. Set the version in `CMakeLists.txt`, and merge that into `main`.
2. Tag it: `git tag v0.2.1`, then `git push origin v0.2.1`. The tag must match the version.
3. When all tests pass, CI makes a draft release with the installer and its SHA-256 checksum. Only people who can change the repository see it.
4. Try that installer, then write the notes and press **Publish release**.

## Manage virtual machines from scripts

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

`vm create --folder E:/VMs` keeps the disks of the new VM in a folder there, such as on another drive. `vm move server1 E:/VMs` moves those of a VM that is off, and `vm move server1 --back` puts them with the others again.

Add empty disks to a VM that is off, and see what Linux calls them:

```text
mcfabric-cli vm disk add server1 1                      # 1 GB
mcfabric-cli vm disk list server1
mcfabric-cli vm disk remove server1 2
```

Give a VM a folder as a USB drive, and copy the changes back. Both also work while it runs:

```text
mcfabric-cli vm usb plug server1 C:/labs/files
mcfabric-cli vm usb show server1
mcfabric-cli vm usb unplug server1 --keep       # or --delete
```

Unmount the drive in the VM first, or use `--anyway`. `--keep` and `--delete` say what happens to files in the folder that were deleted in the VM. Without them, it asks. `--discard` copies nothing back.

Put an ISO file in its CD and DVD drive, also while it runs. Inserting another one takes out the first:

```text
mcfabric-cli vm cd insert server1 C:/iso/tools.iso
mcfabric-cli vm cd show server1
mcfabric-cli vm cd eject server1                # --anyway if it does not let go
```

`vm create --disk-type virtio` or `scsi` chooses between `/dev/vda` and `/dev/sda`. The default is `scsi` with `--iso`, and for an image what the VM it was saved from had.

To go back to an earlier state of a VM, also from scripts that repeat an experiment:

```text
mcfabric-cli snapshot take server1 "clean install"      # while it is off
mcfabric-cli snapshot list server1
mcfabric-cli snapshot restore server1 "clean install" --yes
mcfabric-cli snapshot delete server1 "clean install"
```

`vm reset server1` returns it to its image. A VM made from an image stores only its changes, so keep the image.

For an Ubuntu cloud image, add `--password`, which sets the password for the user `ubuntu` and gives the VM its own host name. The password is stored unencrypted in the VM's folder, so use one meant only for labs.

Test all of this with `python tests/vm/test_cli.py`. It takes about six minutes.

## Build a network

Describe the network in a [topology file](docs/topology_format.md), such as [small-network.topology](docs/examples/small-network.topology), then plug VMs in at its hosts:

```text
mcfabric-cli net check small-network.topology         # look for mistakes
mcfabric-cli net start small-network.topology
mcfabric-cli net attach small-network server server1  # the VM must be stopped
mcfabric-cli net start-vms small-network              # or one: vm start server1
mcfabric-cli net status small-network                 # who is connected, and their addresses
mcfabric-cli net shutdown-vms small-network           # and wait until they are off
mcfabric-cli net stop small-network
```

The network runs in the background until you stop it. Stopping it is like unplugging every cable: the VMs keep running, and reconnect when it starts again. After editing the file, stop and start the network to apply the changes.

`net delete small-network` forgets a stopped network, and keeps the topology file.

`net detach server1` unplugs a VM and gives it plain internet access.

VMs can reach the internet through a router with a `nat` interface, but not this computer or the network it is on.

Test it with `python tests/vm/test_net.py`, which needs the cloud image described below, about 5 GB of free memory and about seven minutes.

## Change links and emulate clouds

Links can be changed while they are in use, by naming the host at either end:

```text
mcfabric-cli link set small-network client delay=20ms loss=1%
mcfabric-cli link set small-network client down       # or up, or reset
mcfabric-cli link show small-network                  # settings and frame counts
mcfabric-cli capture start small-network client client.pcap    # open it in Wireshark
mcfabric-cli capture stop small-network client
```

A backbone, which the graphical program calls a cloud, connects cloud regions, using delays and bandwidths from a metrics file. See [multi-cloud-relay.topology](docs/examples/multi-cloud-relay.topology). To change the path between two regions:

```text
mcfabric-cli path set multi-cloud-relay aws.ap-south-2 gcp.me-central1 rtt=200ms
```

Test it with `python tests/vm/test_clouds.py`, which takes about 90 seconds.

## Run experiments

A script on this computer can change the links, tell the VMs by SSH to run a test, and collect the results, while everything stays on. [link_sweep.py](docs/examples/link_sweep.py) does this with iperf3: it repeats a test under each condition in a list, and saves a table for a spreadsheet and the full output of every test. Its first lines explain how to prepare the VMs, and its settings can be changed for wrk, HammerDB or another program.

```text
mcfabric-cli net ssh small-network client             # prints a port, such as 2201
ssh -p 2201 ubuntu@127.0.0.1
mcfabric-cli net ssh small-network client off
```

- The VM needs an SSH server: `sudo apt install openssh-server`. Until it has an address, `net ssh` fails, so a script can simply try again.
- SSH goes straight to the VM, not over the network's links. Their settings do not slow it down, it does not add to their traffic, and it works even when the VM's cable is unplugged.
- To the VM, it seems to come from a free address on its own network, the highest that MCFabric does not know to be in use. If you give a VM a fixed address, avoid the highest ones.
- Only programs on this computer can use the port. It closes when the network stops.
- `mcfabric-cli net tcpping small-network r1 server 22` measures how long a TCP port takes to answer, from SYN to SYN-ACK. A test host can do it too. A closed port answers as well, so the test succeeds: each line ends in `open` or `closed`. If a script needs an open port, it must look for `open`.
- To compare MTUs, change a link between two routers. A VM is not told about a smaller MTU on its own network until it renews its address, so its large packets would only disappear.
- For the highest speeds, use [jumbo frames](docs/topology_format.md#mtu): on one computer they raised the most that two VMs reached from 1.7 to 3.7 Gbps.
- If a VM is too busy to take frames as fast as they arrive, it misses some. They are counted as MISSED in `net status`, not as lost or dropped in `link show`, because the link did deliver them. If the number grows during a test, the result shows the limit of this computer, not of the link.
- `link set small-network client reset delay=50ms` first returns to the topology file's settings, so that conditions do not add up.

## Test a single cable

This needs QEMU, and the Ubuntu cloud image `ubuntu-26.04-server-cloudimg-amd64.img` in `D:\vm\mcfabric\images` (on Linux, `~/mcfabric-vms/images`).

```text
python tests/vm/two_vms.py            # run the network test
python tests/vm/two_vms.py --keep     # open both machines to use by hand
```
