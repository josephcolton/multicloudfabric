/* SPDX-License-Identifier: GPL-3.0-or-later */
/* mcfabric-cli: manages virtual machines and networks from the command line. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/lab.h"
#include "core/measurements.h"
#include "core/move.h"
#include "network/replay.h"
#include "platform/net.h"
#include "platform/system.h"
#include "virtualization/cd.h"
#include "virtualization/usb.h"
#include "virtualization/vm.h"

static const char usage[] =
    "usage: mcfabric-cli [--home FOLDER] COMMAND\n"
    "\n"
    "  check                       see whether this computer is ready\n"
    "\n"
    "  image list                  list images that VMs can be made from\n"
    "  image add FILE [NAME]       copy a disk image into MCFabric\n"
    "  image save VM NAME          make an image from a stopped VM\n"
    "\n"
    "  vm list\n"
    "  vm create NAME --base IMAGE [options]   make a VM from an image\n"
    "  vm create NAME --iso FILE [options]     make an empty VM with an installer\n"
    "      --memory MB        default 2048\n"
    "      --cpus N           default 2\n"
    "      --disk GB          default 25, uses space only as it fills\n"
    "      --disk-type NAME   scsi (/dev/sda), the default with --iso, or virtio (/dev/vda)\n"
    "      --folder FOLDER    keep its disks in a new folder there, such as on another drive\n"
    "      --net nat|none     default nat, which gives internet access\n"
    "      --accel NAME       default whpx on Windows, kvm on Linux; tcg is slow\n"
    "      --password TEXT    for Ubuntu cloud images: log in as 'ubuntu'\n"
    "  vm start NAME [--headless]\n"
    "  vm shutdown NAME            ask the VM to shut down, and wait\n"
    "  vm stop NAME                cut the power; unsaved work is lost\n"
    "  vm reset NAME [--yes]       erase its changes and snapshots, and go back to its image\n"
    "  vm eject NAME               remove the installer after installing\n"
    "  vm delete NAME [--yes]\n"
    "  vm screenshot NAME FILE.png\n";
static const char net_usage[] =
    "\n"
    "  net check FILE              look for mistakes in a topology file\n"
    "  net start FILE              start the network described by a topology file\n"
    "  net status [NETWORK]        show which VMs are connected, their addresses, and how\n"
    "                              many frames each has missed because it was too busy\n"
    "  net stop NETWORK\n"
    "  net delete NETWORK [--yes]  forget a stopped network; the file is kept\n"
    "  net attach NETWORK HOST VM  plug a stopped VM in at one of the hosts\n"
    "  net detach VM               unplug it, and give it internet access directly\n"
    "  net start-vms NETWORK [--headless]\n"
    "                              start every VM of a network that is off\n"
    "  net shutdown-vms NETWORK    shut down every VM of a network, and wait for them\n"
    "  net ssh NETWORK HOST [PORT|off]\n"
    "                              let this computer reach a host's VM by SSH, and print the\n"
    "                              port: ssh -p PORT USER@127.0.0.1. It does not use the\n"
    "                              network's links, so their settings do not slow it down\n"
    "  net ping NETWORK FROM TARGET\n"
    "                              ping an address or device from a test host or router\n"
    "  net tcpping NETWORK FROM TARGET [PORT]\n"
    "                              measure how long a TCP port takes to answer: the time from\n"
    "                              SYN to the answer, open or closed. Without PORT, 22,\n"
    "                              which is SSH\n"
    "  net trace NETWORK FROM TARGET\n"
    "                              show the routers on the way, like traceroute\n"
    "                              End these three with -6 to use the IPv6 address of a device.\n"
    "  net routes NETWORK DEVICE   show the routing table of a router or test host\n"
    "  net arp NETWORK DEVICE      show the MAC address of each neighbor: its ARP table, and the same for IPv6\n"
    "  net macs NETWORK SWITCH     show which MAC addresses are at each port of a switch\n"
    "  net power NETWORK DEVICE on|off\n"
    "                              turn a router, switch, test host, or a cloud or region off,\n"
    "                              as if it failed, or on again\n"
    "  net clear NETWORK DEVICE    empty the ARP or MAC address table\n"
    "  link show NETWORK           show every link: its settings, and frames delivered,\n"
    "                              lost on purpose, and dropped\n"
    "  link set NETWORK HOST CHANGE...\n"
    "                              change a link while it is in use, naming either end.\n"
    "                              CHANGE is a setting as in a topology file, such as\n"
    "                              delay=20ms, bandwidth=10mbps or mtu=1400; or down, up,\n"
    "                              or reset, which returns to the topology file's settings\n"
    "  path set NETWORK REGION REGION CHANGE...\n"
    "                              the same between two regions of a cloud, both ways\n"
    "  path oneway NETWORK REGION REGION CHANGE...\n"
    "                              the same, only from the first to the second\n";
static const char replay_usage[] =
    "\n"
    "  replay load NETWORK FOLDER  read measured delays between regions of clouds from files\n"
    "                              such as summary-20250202-0500.metrics, one for each hour\n"
    "  replay start NETWORK [from=TIME] [to=TIME] [hour=60s] [--wait]\n"
    "                              give the paths these delays, one hour after the other. An\n"
    "                              hour takes as long as hour= says, from 100ms to 3600s.\n"
    "                              TIME is like 20250202-0500. --wait says when each begins\n"
    "  replay show NETWORK         show which hour it is now\n"
    "  replay jump NETWORK TIME    go on from another hour\n"
    "  replay pause|continue|stop NETWORK\n"
    "                              stop also gives the paths the delays from before\n";
static const char disk_usage[] =
    "\n"
    "  vm disk list NAME\n"
    "  vm disk add NAME GB         add an empty disk to a stopped VM, up to 4\n"
    "  vm disk remove NAME NUMBER [--yes]\n"
    "  vm move NAME FOLDER         move the disks of a stopped VM to a new folder there, such as\n"
    "                              on another drive. 'vm move NAME --back' undoes that\n";
static const char usb_usage[] =
    "\n"
    "  vm usb plug NAME FOLDER     make a USB drive from a folder of this computer, and plug it in,\n"
    "                              also while the VM runs\n"
    "  vm usb unplug NAME [--anyway] [--delete|--keep]\n"
    "                              copy what was changed in the VM back to the folder. Unmount it\n"
    "                              there first, or use --anyway. For files deleted in the VM, say\n"
    "                              whether to delete them in the folder too, or it asks\n"
    "  vm usb unplug NAME --discard\n"
    "                              without copying anything back\n"
    "  vm usb show NAME            show which folder is plugged in\n";
static const char cd_usage[] =
    "\n"
    "  vm cd insert NAME ISO [--anyway]\n"
    "                              put an ISO file in the CD and DVD drive, also while the VM runs\n"
    "  vm cd eject NAME [--anyway] take it out, with --anyway also if the VM still uses it\n"
    "  vm cd show NAME             show which file is in the drive\n";
static const char snapshot_usage[] =
    "\n"
    "  snapshot list VM            show what can be gone back to\n"
    "  snapshot take VM NAME       remember what is on the disks of a stopped VM\n"
    "  snapshot restore VM NAME [--yes]\n"
    "                              go back to that; everything changed since is lost\n"
    "  snapshot delete VM NAME [--yes]\n";
static const char move_usage[] =
    "\n"
    "  move FOLDER                 move all VMs, images and networks to another folder, such as\n"
    "                              one on a bigger disk. All must be off\n";
static const char route_usage[] =
    "  route add NETWORK ROUTER TO NEXT\n"
    "                              set a route by hand, where the network has manual routing:\n"
    "                              TO is a network such as 10.0.2.0/24, or 'default', and NEXT\n"
    "                              the address of the next router\n"
    "  route remove NETWORK ROUTER TO\n"
    "  firewall show NETWORK ROUTER\n"
    "                              show a router's firewall rules, and the packets each had\n"
    "  firewall add NETWORK ROUTER allow|block|reject FROM TO WHAT [NUMBER]\n"
    "                              add a rule as the last one, or as this number. FROM and TO\n"
    "                              are a device, an address or subnet, also of IPv6, 'internet'\n"
    "                              or 'any', and\n"
    "                              WHAT is any, icmp, tcp, udp, tcp/80 or udp/5000-5010\n"
    "  firewall remove NETWORK ROUTER NUMBER\n"
    "  firewall otherwise NETWORK ROUTER allow|block|reject\n"
    "                              what happens to packets that fit no rule\n"
    "  net keep NETWORK            keep the changes to routes and firewalls for the next time\n"
    "                              the network starts\n";
static const char more_usage[] = /* a compiler need not take longer strings */
    "  egress show NETWORK         show what the traffic that left cost so far\n"
    "  egress set NETWORK INTERFACE TO PRICE\n"
    "                              set the price for each GB that leaves at an interface, such\n"
    "                              as client.int1, for TO: a device, address or subnet (IPv4 or IPv6), or\n"
    "                              'default' for all that no other price is for; or a\n"
    "                              region of a cloud, for TO another, itself or 'internet'\n"
    "  egress remove NETWORK INTERFACE TO\n"
    "  egress clear NETWORK        count from 0 again\n"
    "  traffic show NETWORK        show what test hosts send and count\n"
    "  traffic send NETWORK HOST NAME TO udp|tcp|icmp [SETTING...]\n"
    "                              add or change a stream of packets from a test host to\n"
    "                              TO, a device or address in the network. A setting is\n"
    "                              rate=5mbps, total=100mb, size=1000, or ip=6 for the\n"
    "                              IPv6 address of TO; with UDP and TCP port=5001 or\n"
    "                              from-port=6000; and with TCP cc=cubic, cc=reno or\n"
    "                              cc=tahoe, its congestion control\n"
    "  traffic listen NETWORK HOST udp|tcp PORT\n"
    "                              count what comes to a port of a test host\n"
    "  traffic forward NETWORK HOST udp|tcp PORT TO TOPORT\n"
    "                              send what comes to a port of a test host on to a port of\n"
    "                              another device, and the answers back\n"
    "  traffic start NETWORK [HOST [NAME]]\n"
    "  traffic stop NETWORK [HOST [NAME]]\n"
    "                              start or stop all, those of a host, or one, naming a\n"
    "                              listener or forwarded port like udp/5001\n"
    "  traffic window NETWORK HOST NAME\n"
    "                              print the last minute of a TCP stream, for a spreadsheet:\n"
    "                              seconds, congestion window and slow start threshold in\n"
    "                              packets, and round trip in ms\n"
    "  traffic remove NETWORK HOST NAME\n"
    "                              forget a stream or listener\n"
    "  events show NETWORK         show the timed events, and what was done\n"
    "  events start NETWORK [--wait]\n"
    "                              put back what the events changed before, and start from the\n"
    "                              beginning; --wait prints each event, and ends after the last\n"
    "  events stop NETWORK         stop, and put back what they changed\n"
    "  events add NETWORK TIME CHANGE...\n"
    "                              add an event, such as 10s link r1.int2 down,\n"
    "                              20s link r1.int2 delay=50ms loss=1%, 30s power r2 off,\n"
    "                              40s path aws.us-east-1 gcp.us-east1 down, or\n"
    "                              50s traffic start client web\n"
    "  events remove NETWORK ID    forget one, by its number in 'events show'\n"
    "  capture start NETWORK HOST FILE\n"
    "                              record a link's traffic in a file for Wireshark\n"
    "  capture stop NETWORK HOST\n"
    "A network is named after its file: small-lan.topology becomes small-lan.\n"
    "\n"
    "Files are kept in --home, or MCFABRIC_HOME, or your user data folder.\n";

static mcf_vm_manager manager;

static int usage_error(const char *message, const char *detail)
{
    fprintf(stderr, "mcfabric-cli: %s%s\nRun 'mcfabric-cli help' for the commands.\n",
            message, detail);
    return 2;
}

static int finish(int ok, const char *format, const char *name)
{
    if (!ok) {
        fprintf(stderr, "mcfabric-cli: %s\n", manager.message);
        return 1;
    }
    printf(format, name);
    return 0;
}

static int confirm(const char *question, const char *name)
{
    char answer[16];
    printf(question, name);
    printf(" [y/N] ");
    fflush(stdout);
    if (fgets(answer, sizeof answer, stdin) && (answer[0] == 'y' || answer[0] == 'Y'))
        return 1;
    printf("Nothing was changed.\n");
    return 0;
}

static int check(void)
{
    char version[1024];
    int ready = 1;
    if (manager.qemu[0] && manager.qemu_img[0]) {
        const char *argv[] = {manager.qemu, "--version", NULL};
        mcf_run(argv, NULL, version, sizeof version);
        version[strcspn(version, "\r\n")] = '\0';
        printf("ok       %s\n         %s\n", version, manager.qemu);
        const char *accel = mcf_vm_default_accel();
        if (mcf_vm_test_accel(&manager, accel)) {
            printf("ok       fast virtual machines work (%s)\n", accel);
        } else {
            ready = 0;
            printf("PROBLEM  fast virtual machines do not work (%s)\n         %s\n",
                   accel, manager.message);
#ifdef _WIN32
            printf("         1. In 'Turn Windows features on or off', enable 'Windows\n"
                   "            Hypervisor Platform', then restart.\n"
                   "         2. If that does not help, enable virtualization (Intel VT-x or\n"
                   "            AMD-V) in the computer's BIOS/UEFI settings.\n");
#else
            printf("         Check that /dev/kvm exists and that you may use it. On Ubuntu:\n"
                   "         sudo usermod -aG kvm $USER, then log out and in again. If it\n"
                   "         does not exist, enable virtualization in the BIOS/UEFI settings.\n");
#endif
        }
    } else {
        ready = 0;
        printf("PROBLEM  QEMU was not found\n"
#ifdef _WIN32
               "         Install it from https://www.qemu.org/download/#windows\n"
#else
               "         On Ubuntu: sudo apt install qemu-system-x86 qemu-utils\n"
#endif
               "         If it is in an unusual place, set MCFABRIC_QEMU to its folder.\n");
    }
    long long memory = mcf_free_memory(), disk = mcf_free_disk(manager.home);
    printf("%s  %.1f GB of memory free\n", memory < 4096 ? "note   " : "ok     ",
           (double)memory / 1024);
    printf("%s  %.0f GB of disk free in %s\n", disk < 30720 ? "note   " : "ok     ",
           (double)disk / 1024, manager.home);
    if (memory < 4096)
        printf("         Close other programs before starting several VMs.\n");
    if (disk < 30720)
        printf("         VMs may fill this disk. Set MCFABRIC_HOME to use another one.\n");
    printf(ready ? "\nThis computer is ready.\n" : "\nThis computer is not ready yet.\n");
    return ready ? 0 : 1;
}

static void print_image(const char *name, void *count)
{
    size_t n = strlen(name);
    if (name[0] == '.' || (n > 5 && !strcmp(name + n - 5, ".part")))
        return;
    printf("%s\n", name);
    ++*(int *)count;
}

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

typedef struct { char **names; size_t count; } name_list;

static void collect_vm(const char *name, void *context)
{
    name_list *list = context;
    char path[MCF_PATH];
    if (!mcf_path(path, "%s/vms/%s/vm.conf", manager.home, name) || !mcf_exists(path))
        return;
    char **grown = realloc(list->names, (list->count + 1) * sizeof *grown);
    char *copy = malloc(strlen(name) + 1);
    if (grown)
        list->names = grown;
    if (!grown || !copy) {
        free(copy);
        return;
    }
    list->names[list->count++] = strcpy(copy, name);
}

static int list_vms(void)
{
    static const char *const states[] = {"stopped", "running", "paused", "not responding"};
    name_list list = {NULL, 0};
    char path[MCF_PATH];
    int result = 0;
    mcf_path(path, "%s/vms", manager.home);
    mcf_list_dir(path, collect_vm, &list);
    if (list.count) {
        qsort(list.names, list.count, sizeof *list.names, by_name);
        printf("%-20s %-15s %8s %5s  %-28s %s\n", "NAME", "STATE", "MEMORY", "CPUS",
               "NETWORK", "MADE FROM");
    } else {
        printf("There are no VMs yet.\n");
    }
    for (size_t i = 0; i < list.count; i++) {
        mcf_vm vm;
        if (mcf_vm_load(&manager, list.names[i], &vm)) {
            const char *iso = strrchr(vm.iso, '/');
            printf("%-20s %-15s %5u MB %5u  %-28s %s\n", vm.name,
                   states[mcf_vm_get_state(&manager, vm.name)], vm.memory, vm.cpus, vm.net,
                   vm.base[0] ? vm.base : iso ? iso + 1 : "installer (ejected)");
            fflush(stdout);
            if (vm.store[0] && !mcf_exists(vm.store))
                fprintf(stderr, "Note: the disks of %s were not found in %s. If their drive was unplugged while it ran, nothing "
                                "is being saved: plug it in, then stop and start %s.\n", vm.name, vm.store, vm.name);
        } else {
            printf("%-20s %s\n", list.names[i], manager.message);
            result = 1;
        }
        free(list.names[i]);
    }
    free(list.names);
    return result;
}

static int number_option(const char *text, unsigned low, unsigned high, unsigned *out)
{
    char *end;
    unsigned long n = strtoul(text, &end, 10);
    if (text[0] < '0' || text[0] > '9' || *end || n < low || n > high)
        return 0;
    *out = (unsigned)n;
    return 1;
}

static int create(const char *name, char **options, int count)
{
    mcf_vm vm = {0};
    unsigned disk = 0;
    const char *password = NULL;
    if (strlen(name) >= sizeof vm.name)
        return usage_error("the name is too long: ", name);
    strcpy(vm.name, name);
    for (int i = 0; i < count; i += 2) {
        const char *option = options[i], *value = i + 1 < count ? options[i + 1] : NULL;
        int ok = 1;
        if (!value)
            return usage_error("a value is missing after ", option);
        if (!strcmp(option, "--base"))
            ok = strlen(value) < sizeof vm.base && strcpy(vm.base, value);
        else if (!strcmp(option, "--iso"))
            ok = strlen(value) < sizeof vm.iso && strcpy(vm.iso, value);
        else if (!strcmp(option, "--memory"))
            ok = number_option(value, 128, 1048576, &vm.memory);
        else if (!strcmp(option, "--cpus"))
            ok = number_option(value, 1, 64, &vm.cpus);
        else if (!strcmp(option, "--disk"))
            ok = number_option(value, 1, 65536, &disk);
        else if (!strcmp(option, "--folder"))
            ok = value[0] && strlen(value) < sizeof vm.store && strcpy(vm.store, value);
        else if (!strcmp(option, "--disk-type"))
            ok = (!strcmp(value, "scsi") || !strcmp(value, "virtio")) && strcpy(vm.disk_type, value);
        else if (!strcmp(option, "--net"))
            ok = (!strcmp(value, "nat") || !strcmp(value, "none")) && strcpy(vm.net, value);
        else if (!strcmp(option, "--accel"))
            ok = (!strcmp(value, "whpx") || !strcmp(value, "kvm") || !strcmp(value, "tcg")) &&
                 strcpy(vm.accel, value);
        else if (!strcmp(option, "--password"))
            password = value;
        else
            return usage_error("unknown option ", option);
        if (!ok)
            return usage_error("not a valid value for ", option);
    }
    return finish(mcf_vm_create(&manager, &vm, disk, password), "Created %s.\n", name);
}

static int start(const char *name, int headless)
{
    mcf_vm vm;
    if (mcf_vm_load(&manager, name, &vm)) {
        char *slash = strchr(vm.net, '/');
        if (slash) {
            *slash = '\0';
            if (!mcf_lab_running(&manager, vm.net))
                fprintf(stderr, "Note: the network '%s' is not running. %s will be connected "
                                "when it starts.\n", vm.net, name);
        }
        long long memory = mcf_free_memory();
        if (memory >= 0 && memory < (long long)vm.memory)
            fprintf(stderr, "Warning: %s uses %u MB of memory, but only %lld MB is free. "
                            "The computer may become very slow.\n", name, vm.memory, memory);
    }
    return finish(mcf_vm_start(&manager, name, headless), "Started %s.\n", name);
}

static int image_command(int argc, char **argv)
{
    char path[MCF_PATH];
    if (argc == 1 && !strcmp(argv[0], "list")) {
        int count = 0;
        mcf_path(path, "%s/images", manager.home);
        mcf_list_dir(path, print_image, &count);
        if (!count)
            printf("There are no images yet. Add one with 'mcfabric-cli image add FILE'.\n");
        return 0;
    }
    if ((argc == 2 || argc == 3) && !strcmp(argv[0], "add"))
        return finish(mcf_image_add(&manager, argv[1], argc == 3 ? argv[2] : NULL),
                      "Added %s.\n", argc == 3 ? argv[2] : argv[1]);
    if (argc == 3 && !strcmp(argv[0], "save"))
        return finish(mcf_image_save(&manager, argv[1], argv[2]), "Saved image %s.\n", argv[2]);
    return usage_error("unknown or incomplete 'image' command", "");
}

static int list_snapshots(const char *vm)
{
    static mcf_snapshot all[MCF_MAX_SNAPSHOTS];
    const int count = mcf_vm_snapshots(&manager, vm, all);
    if (count < 0)
        return finish(0, "", "");
    if (!count)
        printf("%s has no snapshots yet. Take one with 'mcfabric-cli snapshot take %s NAME'.\n", vm, vm);
    for (int i = 0; i < count; i++) {
        char when[32] = "";
        const time_t t = (time_t)all[i].when;
        const struct tm *local = localtime(&t);
        if (local)
            strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", local);
        printf("%-20s %s\n", when, all[i].name);
    }
    return 0;
}

static int snapshot_command(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[0], "list"))
        return list_snapshots(argv[1]);
    if (argc == 3 && !strcmp(argv[0], "take"))
        return finish(mcf_vm_snapshot_take(&manager, argv[1], argv[2]), "Took the snapshot '%s'.\n", argv[2]);
    const int yes = argc == 4 && !strcmp(argv[3], "--yes");
    if (argc == 3 || yes) {
        if (!strcmp(argv[0], "restore"))
            return !yes && !confirm("Erase everything changed in %s since that snapshot?", argv[1]) ? 1 :
                   finish(mcf_vm_snapshot_restore(&manager, argv[1], argv[2]), "%s is back to its snapshot.\n", argv[1]);
        if (!strcmp(argv[0], "delete"))
            return !yes && !confirm("Delete the snapshot '%s'?", argv[2]) ? 1 :
                   finish(mcf_vm_snapshot_delete(&manager, argv[1], argv[2]), "Deleted the snapshot '%s'.\n", argv[2]);
    }
    return usage_error("unknown or incomplete 'snapshot' command: ", argc ? argv[0] : "");
}

static int show_move(void *context, int64_t done, int64_t total)
{
    int *shown = context, percent = total ? (int)(100 * done / total) : 100;
    if (percent != *shown) {
        printf("\r%d%%", percent);
        fflush(stdout);
        *shown = percent;
    }
    return 1;
}

static int move_vm(const char *name, const char *folder)
{
    int shown = -1;
    const mcf_move_steps steps = {show_move, NULL, &shown};
    const int ok = mcf_move_vm(&manager, name, strcmp(folder, "--back") ? folder : NULL, &steps);
    printf(shown >= 0 ? "\n" : "");
    if (ok && manager.message[0])
        printf("Note: %s.\n", manager.message);
    return finish(ok, "Moved the disks of %s.\n", name);
}

static int disk_command(int argc, char **argv)
{
    unsigned number = 0;
    const char *command = argc ? argv[0] : "", *name = argc > 1 ? argv[1] : "";
    if (argc == 2 && !strcmp(command, "list")) {
        mcf_vm vm;
        char device[12];
        if (!mcf_vm_load(&manager, name, &vm))
            return finish(0, "", "");
        printf("%-7s %-9s %s\n", "NUMBER", "IN LINUX", "SIZE");
        mcf_vm_disk_device(&vm, 1, device);
        printf("%-7d %-9s (the system)\n", 1, device);
        for (unsigned i = 0; i < MCF_EXTRA_DISKS; i++)
            if (vm.extra[i]) {
                mcf_vm_disk_device(&vm, i + 2, device);
                printf("%-7u %-9s %u GB\n", i + 2, device, vm.extra[i]);
            }
        if (vm.store[0])
            printf("Their files are in %s%s\n", vm.store, mcf_exists(vm.store) ? "" : ", which was not found");
        else
            printf("Their files are in %s/vms/%s\n", manager.home, name);
        return 0;
    }
    if (argc == 3 && !strcmp(command, "add") && number_option(argv[2], 1, 65536, &number))
        return finish(mcf_vm_add_disk(&manager, name, 0, number), "Added an empty disk to %s.\n", name);
    const int yes = argc == 4 && !strcmp(argv[3], "--yes");
    if ((argc == 3 || yes) && !strcmp(command, "remove") && number_option(argv[2], 1, 99, &number))
        return !yes && !confirm("Delete disk %s and everything on it, also in snapshots?", argv[2]) ? 1 :
               finish(mcf_vm_remove_disk(&manager, name, number), "Removed the disk from %s.\n", name);
    return usage_error("unknown or incomplete 'vm disk' command: ", command);
}

static int plug_in(const char *name, const char *folder)
{
    mcf_usb_result r;
    const int ok = mcf_usb_plug(&manager, name, folder, NULL, &r);
    if (ok)
        printf("%s has a USB drive with the files of %s.\n%s", name, r.folder,
               mcf_vm_get_state(&manager, name) == MCF_VM_STOPPED ? "" : "In Linux, lsblk shows its name, such as /dev/sdb1.\n");
    if (ok && r.skipped)
        printf("Note: %d of them could not be put on it, such as %s\n", r.skipped, r.first);
    mcf_usb_free(&r);
    return finish(ok, "", "");
}

static int unplug(const char *name, mcf_usb_way way, const char *gone)
{
    enum { SHOWN = 10 };
    mcf_usb_result r;
    const int ok = mcf_usb_unplug(&manager, name, way, NULL, &r);
    if (!ok) {
        if (r.in_use)
            mcf_vm_fail(&manager, "'%s' is still using its USB drive. Unmount or eject it there first. With --anyway, it is "
                                  "unplugged now, but some files may not be complete", name);
    } else if (way == MCF_USB_DISCARD) {
        printf("Unplugged the USB drive of %s. Nothing was copied to %s.\n", name, r.folder);
    } else {
        printf("Unplugged the USB drive of %s. Files copied to %s: %d\n", name, r.folder, r.written);
        if (r.careful)
            printf("Note: it was not unmounted, so some files may not be complete, and none in the folder were replaced.\n");
        if (r.renamed)
            printf("Files that got a new name with \"(from %s)\", so that none in the folder was lost: %d\n", name, r.renamed);
    }
    if (ok && r.gone.count) {
        printf("Deleted in %s, but still in the folder:\n", name);
        for (int i = 0; i < r.gone.count && i < SHOWN; i++)
            printf("  %s\n", r.gone.items[i].path);
        if (r.gone.count > SHOWN)
            printf("  and %d more\n", r.gone.count - SHOWN);
        if (gone ? !strcmp(gone, "--delete") : confirm("Delete them in %s too?", r.folder))
            printf("Deleted in the folder: %d\n", mcf_usb_delete_gone(&r));
    }
    mcf_usb_free(&r);
    return finish(ok, "", "");
}

static int usb_command(int argc, char **argv)
{
    char folder[MCF_PATH];
    if (argc == 3 && !strcmp(argv[0], "plug"))
        return plug_in(argv[1], argv[2]);
    if (argc == 2 && !strcmp(argv[0], "show")) {
        mcf_vm vm;
        if (!mcf_vm_load(&manager, argv[1], &vm))
            return finish(0, "", "");
        if (mcf_usb_folder(&manager, argv[1], folder))
            printf("%s\n", folder);
        else
            printf("No USB drive is plugged in.\n");
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[0], "unplug")) {
        mcf_usb_way way = MCF_USB_NORMAL;
        const char *gone = NULL;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "--anyway"))
                way = MCF_USB_ANYWAY;
            else if (!strcmp(argv[i], "--discard") && argc == 3)
                way = MCF_USB_DISCARD;
            else if (!strcmp(argv[i], "--delete") || !strcmp(argv[i], "--keep"))
                gone = argv[i];
            else
                return usage_error("unknown option ", argv[i]);
        }
        return unplug(argv[1], way, gone);
    }
    return usage_error("unknown or incomplete 'vm usb' command: ", argc ? argv[0] : "");
}

static int cd_command(int argc, char **argv)
{
    char disc[MCF_PATH];
    int in_use = 0, ok;
    if (argc == 2 && !strcmp(argv[0], "show")) {
        mcf_vm vm;
        if (!mcf_vm_load(&manager, argv[1], &vm))
            return finish(0, "", "");
        printf("%s\n", mcf_cd_file(&manager, argv[1], disc) ? disc : "The drive is empty.");
        return 0;
    }
    const int anyway = argc > 2 && !strcmp(argv[argc - 1], "--anyway");
    if (argc == 3 + anyway && !strcmp(argv[0], "insert"))
        ok = mcf_cd_insert(&manager, argv[1], argv[2], anyway, &in_use);
    else if (argc == 2 + anyway && !strcmp(argv[0], "eject"))
        ok = mcf_cd_eject(&manager, argv[1], anyway, &in_use);
    else
        return usage_error("unknown or incomplete 'vm cd' command: ", argc ? argv[0] : "");
    if (in_use)
        mcf_vm_fail(&manager, "'%s' is still using its disc. Unmount it there first, or use --anyway", argv[1]);
    return finish(ok, !strcmp(argv[0], "eject") ? "Ejected the disc of %s.\n" : "Put the disc in the drive of %s.\n", argv[1]);
}

static int vm_command(int argc, char **argv)
{
    if (argc == 1 && !strcmp(argv[0], "list"))
        return list_vms();
    if (argc && !strcmp(argv[0], "disk"))
        return disk_command(argc - 1, argv + 1);
    if (argc && !strcmp(argv[0], "usb"))
        return usb_command(argc - 1, argv + 1);
    if (argc && !strcmp(argv[0], "cd"))
        return cd_command(argc - 1, argv + 1);
    if (argc < 2)
        return usage_error("unknown or incomplete 'vm' command", "");
    const char *command = argv[0], *name = argv[1];
    if (!strcmp(command, "create"))
        return create(name, argv + 2, argc - 2);
    if (!strcmp(command, "move") && argc == 3)
        return move_vm(name, argv[2]);
    if (!strcmp(command, "screenshot") && argc == 3)
        return finish(mcf_vm_screenshot(&manager, name, argv[2]), "Saved %s.\n", argv[2]);
    if (!strcmp(command, "start") && (argc == 2 || (argc == 3 && !strcmp(argv[2], "--headless"))))
        return start(name, argc == 3);
    int yes = argc == 3 && !strcmp(argv[2], "--yes");
    if (argc == 2 || yes) {
        if (!strcmp(command, "reset"))
            return !yes && !confirm("Erase everything changed in %s, also on its other disks, and its snapshots?", name) ? 1 :
                   finish(mcf_vm_reset(&manager, name), "%s is back to its image.\n", name);
        if (!strcmp(command, "delete")) {
            mcf_vm vm;
            if (mcf_vm_load(&manager, name, &vm) && vm.store[0] && !mcf_exists(vm.store))
                fprintf(stderr, "Note: its disks are in %s, which was not found. If that is on a drive that is not "
                                "connected, they will stay there.\n", vm.store);
            return !yes && !confirm("Delete %s and its disks?", name) ? 1 :
                   finish(mcf_vm_delete(&manager, name), "Deleted %s.\n", name);
        }
    }
    if (argc == 2) {
        if (!strcmp(command, "shutdown")) {
            printf("Waiting for %s to shut down...\n", name);
            fflush(stdout);
            return finish(mcf_vm_shutdown(&manager, name, 200), "%s has shut down.\n", name);
        }
        if (!strcmp(command, "stop"))
            return finish(mcf_vm_stop(&manager, name), "Stopped %s.\n", name);
        if (!strcmp(command, "eject"))
            return finish(mcf_vm_eject(&manager, name), "Removed the installer from %s.\n", name);
    }
    return usage_error("unknown or incomplete 'vm' command: ", command);
}

/* --- Networks -------------------------------------------------------------- */

static void print_host(void *context, char *line)
{
    char *field[9], *s = line, net[160], vm[MCF_NAME];
    int n = 0;
    for (; s && n < 9; n++) {
        field[n] = s;
        if ((s = strchr(s, '|')) != NULL)
            *s++ = '\0';
    }
    if (n == 2 && !strcmp(field[0], "network")) {
        printf("%s (%s) is running\n\n%-22s %-22s %-16s %-10s %8s  %s\n", field[1], (char *)context,
               "HOST", "LABEL", "VM", "CABLE", "MISSED", "ADDRESS");
    } else if (n == 9 && !strcmp(field[0], "host")) {
        snprintf(net, sizeof net, "%s/%s", (char *)context, field[1]);
        if (!mcf_vm_find_by_net(&manager, net, "", vm))
            strcpy(vm, "-");
        /* The address stays last, where scripts look for it. */
        printf("%-22s %-22s %-16s %-10s %8s  %s\n", field[1], field[2], vm, field[3], field[8], field[4]);
    } else if (n == 4 && !strcmp(field[0], "test")) {
        printf("%-22s %-22s %-16s %-10s %8s  %s\n", field[1], field[2],
               "(test host)", "connected", "-", field[3]);
    } else if (n == 3 && !strcmp(field[0], "ipv6")) {
        printf("%-22s IPv6: %s\n", "", field[2]);
    } else if (n == 3 && !strcmp(field[0], "ssh")) {
        printf("%-22s SSH from this computer: 127.0.0.1 port %s\n", "", field[2]);
    } else if (n == 2 && !strcmp(field[0], "off")) {
        printf("%s is turned off\n", field[1]);
    } else if (n == 2 && !strcmp(field[0], "cut")) {
        printf("The link at %s is down\n", field[1]);
    }
}

static void print_network(const char *name, void *count)
{
    char path[MCF_PATH];
    if (!mcf_path(path, "%s/networks/%s/active.topology", manager.home, name) || !mcf_exists(path))
        return;
    printf("%-30s %s\n", name, mcf_lab_running(&manager, name) ? "running" : "stopped");
    ++*(int *)count;
}

static void print_link(void *context, char *line)
{
    char *field[7], *s = line, ends[128];
    int n = 0;
    (void)context;
    for (; s && n < 7; n++) {
        field[n] = s;
        if ((s = strchr(s, '|')) != NULL)
            *s++ = '\0';
    }
    if (n < 7)
        return;
    snprintf(ends, sizeof ends, "%s -> %s", field[1], field[2]);
    printf("%-42s %10s %8s %8s  %s\n", ends, field[4], field[5], field[6], field[3]);
}

static void print_port(void *context, char *line)
{
    (void)context;
    if (!strncmp(line, "ssh|", 4))
        puts(line + 4); /* alone, so that a script can use it */
}

static void print_captured(void *context, char *line)
{
    (void)context;
    if (!strncmp(line, "captured|", 9))
        printf("Recorded %s frames.\n", line + 9);
}

/* Sends a request made of words to a running network. */
static int request(const char *network, const char *first, char **words, int count,
                   mcf_lab_line line)
{
    char text[2000];
    size_t n = (size_t)snprintf(text, sizeof text, "%s", first);
    for (int i = 0; i < count; i++) {
        if (strpbrk(words[i], "|\n") || n + strlen(words[i]) + 2 > sizeof text)
            return mcf_vm_fail(&manager, "'%s' cannot be used here", words[i]);
        n += (size_t)snprintf(text + n, sizeof text - n, "|%s", words[i]);
    }
    return mcf_lab_request(&manager, network, text, line, NULL);
}

static int link_command(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[0], "show")) {
        printf("%-42s %10s %8s %8s  %s\n", "FROM -> TO", "DELIVERED", "LOST", "DROPPED", "SETTINGS");
        return finish(request(argv[1], "links", NULL, 0, print_link), "", "");
    }
    if (argc >= 4 && !strcmp(argv[0], "set"))
        return finish(request(argv[1], "link", argv + 2, argc - 2, NULL), "Changed the link at %s.\n", argv[2]);
    return usage_error("unknown or incomplete 'link' command: ", argc ? argv[0] : "");
}

/* A number of bytes, such as "12.3 MB". */
static const char *bytes_text(char out[24], const char *digits)
{
    const double n = strtod(digits, NULL);
    snprintf(out, 24, n < 999.5 ? "%.0f B" : n < 999.5e3 ? "%.1f kB" : n < 999.5e6 ? "%.1f MB" : "%.2f GB",
             n < 999.5 ? n : n < 999.5e3 ? n / 1e3 : n < 999.5e6 ? n / 1e6 : n / 1e9);
    return out;
}

/* Prints a line of the traffic. The rates are averages since each began. */
static void print_traffic(void *context, char *line)
{
    char *field[19], *s = line, what[80], sent[24], got[24];
    int n = 0;
    (void)context;
    for (; s && n < 19; n++) {
        field[n] = s;
        if ((s = strchr(s, '|')) != NULL)
            *s++ = '\0';
    }
    if (n >= 8 && !strcmp(field[0], "listen")) {
        snprintf(what, sizeof what, "%s %s", field[1], field[2]);
        printf("%-40s %-8s %10s packets, %s, from %s%s%s\n", what, field[3], field[4], bytes_text(got, field[5]), field[6],
               field[7][0] ? "  " : "", field[7]);
    } else if (n == 10 && !strcmp(field[0], "forward")) {
        snprintf(what, sizeof what, "%s %s -> %s port %s", field[1], field[2], field[3], field[4]);
        printf("%-40s %-8s passed on %s packets, %s, %s connections%s%s%s\n", what, field[5], field[6], bytes_text(got, field[7]), field[8],
               field[9][0] ? "  Note: " : "", field[9], field[9][0] ? "." : "");
    } else if (n >= 13 && !strcmp(field[0], "send")) {
        const double seconds = strtod(field[12], NULL) / 1000, packets = strtod(field[8], NULL);
        snprintf(what, sizeof what, "%s %s -> %s", field[1], field[2], field[3]);
        printf("%-40s %-8s sent %s in %.1f s (%.3f Mbps)", what, field[5], bytes_text(sent, field[7]), seconds,
               seconds > 0 ? strtod(field[7], NULL) * 8e-6 / seconds : 0);
        if (strcmp(field[8], "-") != 0)
            printf(", arrived %s, %s %s of %s packets, %.1f ms", bytes_text(got, field[9]),
                   n == 19 ? "sent again" : "lost", field[10], field[6],
                   packets > 0 ? strtod(field[11], NULL) / packets / 1000 : 0);
        printf("\n%-40s %s\n", "", field[4]);
        if (n > 13 && field[13][0])
            printf("%-40s Note: %s.\n", "", field[13]);
        if (n == 19 && !strcmp(field[5], "running"))
            printf("%-40s %s, window %s packets, round trip %s ms, %s timeouts\n", "", field[14], field[15], field[17], field[18]);
    }
}

static void print_window(void *context, char *line)
{
    double at, window, threshold, rtt;
    double *first = context;
    if (sscanf(line, "window|%lf|%lf|%lf|%lf", &at, &window, &threshold, &rtt) != 4)
        return;
    if (*first < 0) {
        puts("seconds,window,threshold,rtt_ms");
        *first = at;
    }
    printf("%.3f,%.2f,", (at - *first) / 1e6, window);
    if (threshold >= 0) /* it is not known before the first loss */
        printf("%.2f", threshold);
    printf(",%.3f\n", rtt);
}

typedef struct { char currency[8]; double sum; int count; } cost_table;

static void print_egress(void *context, char *line)
{
    cost_table *c = context;
    char from[80], to[80], got[24], bytes[24];
    double price, cost;
    if (sscanf(line, "currency|%7s", c->currency) == 1 ||
        (sscanf(line, "egress|%79[^|]|%79[^|]|%lf|%23[0-9]|%lf", from, to, &price, bytes, &cost) != 5 &&
         (sscanf(line, "region|%79[^|]|%79[^|]|%lf|%23[0-9]|%lf", from, to, &price, bytes, &cost) != 5 || !strcmp(bytes, "0"))))
        return; /* a cloud has very many prices, so only those that were used are shown */
    if (!c->count++)
        printf("%-24s %-24s %12s %12s %16s\n", "FROM", "TO", "PRICE/GB", "TRAFFIC", "COST");
    printf("%-24s %-24s %12.10g %12s %12.6f %s\n", from, to, price, bytes_text(got, bytes), cost, c->currency);
    c->sum += cost;
}

static int egress_command(int argc, char **argv)
{
    cost_table c = {"", 0, 0};
    if (argc == 2 && !strcmp(argv[0], "show")) {
        if (!mcf_lab_request(&manager, argv[1], "egress", print_egress, &c))
            return finish(0, "", "");
        if (c.count)
            printf("%-24s %-24s %12s %12s %12.6f %s\n", "Total", "", "", "", c.sum, c.currency);
        else
            printf("Nothing that has a price was sent yet. Set one with 'egress set', or in the topology file.\n");
        return 0;
    }
    if (argc == 5 && !strcmp(argv[0], "set"))
        return finish(request(argv[1], "egress|set", argv + 2, 3, NULL), "", "");
    if (argc == 4 && !strcmp(argv[0], "remove"))
        return finish(request(argv[1], "egress|remove", argv + 2, 2, NULL), "", "");
    if (argc == 2 && !strcmp(argv[0], "clear"))
        return finish(request(argv[1], "egress|clear", NULL, 0, NULL), "", "");
    return usage_error("unknown or incomplete 'egress' command: ", argc ? argv[0] : "");
}

static int traffic_command(int argc, char **argv)
{
    static const struct { const char *name; int least, most; } kinds[] = {
        {"start", 2, 4}, {"stop", 2, 4}, {"send", 6, 14}, {"listen", 5, 6}, {"forward", 7, 7}, {"remove", 4, 4}};
    char first[24];
    if (argc == 2 && !strcmp(argv[0], "show"))
        return finish(request(argv[1], "traffic", NULL, 0, print_traffic), "", "");
    if (argc == 4 && !strcmp(argv[0], "window")) {
        double begin = -1;
        if (strpbrk(argv[2], "|\n") || strpbrk(argv[3], "|\n") || strlen(argv[2]) + strlen(argv[3]) > 100)
            return finish(mcf_vm_fail(&manager, "there is no TCP stream of that name"), "", "");
        char text[256];
        snprintf(text, sizeof text, "traffic|window|%s|%s|0", argv[2], argv[3]);
        return finish(mcf_lab_request(&manager, argv[1], text, print_window, &begin), "", "");
    }
    for (size_t i = 0; argc > 0 && i < sizeof kinds / sizeof *kinds; i++)
        if (!strcmp(argv[0], kinds[i].name) && argc >= kinds[i].least && argc <= kinds[i].most) {
            snprintf(first, sizeof first, "traffic|%s", argv[0]);
            return finish(request(argv[1], first, argv + 2, argc - 2, NULL), "", "");
        }
    return usage_error("unknown or incomplete 'traffic' command: ", argc ? argv[0] : "");
}

/* Splits a line at '|' into exactly this many parts. */
static int split(char *line, char **part, int count)
{
    int n = 0;
    for (char *s = line; s; n++) {
        if (n < count)
            part[n] = s;
        if ((s = strchr(s, '|')) != NULL)
            *s++ = '\0';
    }
    return n == count;
}

static int route_command(int argc, char **argv)
{
    if (argc == 5 && !strcmp(argv[0], "add"))
        return finish(request(argv[1], "route|add", argv + 2, 3, NULL), "", "");
    if (argc == 4 && !strcmp(argv[0], "remove"))
        return finish(request(argv[1], "route|remove", argv + 2, 2, NULL), "", "");
    return usage_error("unknown or incomplete 'route' command: ", argc ? argv[0] : "");
}

static void print_rule(void *context, char *line)
{
    char *p[7];
    (void)context;
    if (!strncmp(line, "otherwise|", 10)) {
        if (split(line, p, 3))
            printf("%3s  %-7s %-24s %-24s %-16s %10s\n", "-", p[1], "everything else", "", "", p[2]);
    } else if (!strcmp(line, "firewall")) {
        printf("%3s  %-7s %-24s %-24s %-16s %10s\n", "NO", "ACTION", "FROM", "TO", "WHAT", "PACKETS");
    } else if (split(line, p, 7)) {
        printf("%3s  %-7s %-24s %-24s %-16s %10s\n", p[1], p[2], p[3], p[4], p[5], p[6]);
    }
}

static int firewall_command(int argc, char **argv)
{
    char *word[7];
    if (argc == 3 && !strcmp(argv[0], "show"))
        return finish(request(argv[1], "firewall|show", argv + 2, 1, print_rule), "", "");
    if ((argc == 7 || argc == 8) && !strcmp(argv[0], "add")) {
        word[0] = argv[2];
        word[1] = argc == 8 ? argv[7] : "0";
        memcpy(word + 2, argv + 3, 4 * sizeof *word);
        return finish(request(argv[1], "firewall|add", word, 6, NULL), "", "");
    }
    if (argc == 4 && !strcmp(argv[0], "remove"))
        return finish(request(argv[1], "firewall|remove", argv + 2, 2, NULL), "", "");
    if (argc == 4 && !strcmp(argv[0], "otherwise"))
        return finish(request(argv[1], "firewall|otherwise", argv + 2, 2, NULL), "", "");
    return usage_error("unknown or incomplete 'firewall' command: ", argc ? argv[0] : "");
}

static int path_command(int argc, char **argv)
{
    if (argc >= 5 && !strcmp(argv[0], "set"))
        return finish(request(argv[1], "path", argv + 2, argc - 2, NULL), "Changed the path from %s.\n", argv[2]);
    if (argc >= 5 && !strcmp(argv[0], "oneway"))
        return finish(request(argv[1], "oneway", argv + 2, argc - 2, NULL), "Changed the path from %s.\n", argv[2]);
    return usage_error("unknown or incomplete 'path' command: ", argc ? argv[0] : "");
}

typedef struct { int wait, titled, running, seen[MCF_MAX_EVENTS]; } event_visit;

static void print_event(void *context, char *line)
{
    event_visit *v = context;
    char state[16], note[200] = "", when[24];
    int id, reroutes, at = 0;
    int64_t ms, ago;
    if (sscanf(line, "events|%15[a-z]|%" SCNd64 "|%d|%" SCNd64, state, &ms, &reroutes, &ago) == 4) {
        v->running = !strcmp(state, "running");
        if (v->wait)
            return;
        printf("The events are %s", state);
        if (strcmp(state, "off") != 0)
            printf(": %.1f s", (double)ms / 1000);
        printf("\n");
        if (reroutes)
            printf("Routers found new ways %d times, last %.1f s ago\n", reroutes, (double)ago / 1000);
        return;
    }
    if (sscanf(line, "event|%d|%" SCNd64 "|%15[a-z]|%n", &id, &ms, state, &at) != 3 || !at)
        return;
    char *what = strchr(line + at, '|');
    if (!what)
        return;
    *what++ = '\0';
    if (line[at])
        snprintf(note, sizeof note, "  Failed: %s", line + at);
    for (char *s = what; *s; s++)
        if (*s == '|')
            *s = ' ';
    if (v->wait) { /* each one once, when it is done */
        int k = 0;
        while (k < MCF_MAX_EVENTS - 1 && v->seen[k] && v->seen[k] != id)
            k++;
        if (v->seen[k] == id || !strcmp(state, "waiting"))
            return;
        v->seen[k] = id;
    } else if (!v->titled++)
        printf("\n%4s %10s  %-8s %s\n", "ID", "TIME", "STATE", "EVENT");
    mcf_event_time(when, ms);
    if (v->wait)
        printf("%10s  %s%s\n", when, what, note);
    else
        printf("%4d %10s  %-8s %s%s\n", id, when, state, what, note);
    fflush(stdout);
}

typedef struct { char state[16], now[16]; int wait, step, steps; long long since; } replay_visit;

static void print_replay(void *context, char *line)
{
    replay_visit *v = context;
    char first[16], last[16], from[16], to[16];
    int step, pairs, missing;
    long long hour_ms;
    if (sscanf(line, "replay|%15[a-z]|%15[0-9-]|%15[0-9-]|%15[0-9-]|%15[0-9-]|%lld|%d|%d|%15[0-9-]|%lld|%d|%d", v->state, first, last, from, to,
               &hour_ms, &step, &v->steps, v->now, &v->since, &pairs, &missing) != 12)
        return;
    if (!v->wait) {
        if (!strcmp(v->state, "none")) {
            printf("There are no measurements yet. Load a folder with 'replay load'.\n");
            return;
        }
        printf("Measured from %s to %s, for %d pairs of regions\n", first, last, pairs);
        if (missing)
            printf("%d pairs are not in the measurements, and keep their delay\n", missing);
        if (!strcmp(v->state, "ready"))
            printf("The replay is off\n");
        else
            printf("The replay is %s: %s, which is %d of %d, from %s to %s. An hour takes %g s\n", v->state, v->now, step, v->steps, from, to,
                   (double)hour_ms / 1000);
        return;
    }
    if (step != v->step && step) { /* the clock time at which it began, to compare with other records */
        const time_t began = time(NULL) - (time_t)(v->since / 1000);
        const struct tm *local = localtime(&began);
        char when[32] = "";
        if (local)
            strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", local);
        printf("%s  %s  %d of %d\n", when, v->now, step, v->steps);
        fflush(stdout);
    }
    v->step = step;
}

static int replay_command(int argc, char **argv)
{
    replay_visit v = {0};
    if (argc == 2 && !strcmp(argv[0], "show"))
        return finish(mcf_lab_request(&manager, argv[1], "replay", print_replay, &v), "", "");
    if (argc == 3 && !strcmp(argv[0], "load")) {
        mcf_measurements x;
        char first[MCF_REPLAY_TIME], last[MCF_REPLAY_TIME];
        if (!mcf_measurements_load(&manager, argv[1], argv[2], &x))
            return finish(0, "", "");
        mcf_replay_time(first, x.first);
        mcf_replay_time(last, x.last);
        printf("Read %d files from %s to %s: %d pairs of regions, with round trips from %g to %g ms.\n", x.files, first, last, x.pairs,
               x.least_ms, x.most_ms);
        if (x.gaps)
            printf("There are %d gaps of more than an hour. The delays before a gap stay until it ends.\n", x.gaps);
        if (x.kept)
            printf("%lld values are missing. The one before stays.\n", (long long)x.kept);
        if (x.missing_pairs)
            printf("%d pairs are in no file, and keep their delay.\n", x.missing_pairs);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[0], "start")) {
        char request_text[100];
        const char *from = "", *to = "";
        double hour = 60000;
        for (int i = 2; i < argc; i++) {
            char unit[4] = "", rest;
            if (!strcmp(argv[i], "--wait"))
                v.wait = 1;
            else if (!strncmp(argv[i], "from=", 5) && mcf_replay_minutes(argv[i] + 5) != MCF_NO_TIME)
                from = argv[i] + 5;
            else if (!strncmp(argv[i], "to=", 3) && mcf_replay_minutes(argv[i] + 3) != MCF_NO_TIME)
                to = argv[i] + 3;
            else if (sscanf(argv[i], "hour=%lf%3[a-z]%c", &hour, unit, &rest) == 2 && (!strcmp(unit, "ms") || !strcmp(unit, "s")) && hour > 0 && hour < 1e9)
                hour *= unit[0] == 'm' ? 1 : 1000;
            else
                return usage_error("not a valid setting of 'replay start': ", argv[i]);
        }
        snprintf(request_text, sizeof request_text, "replay|start|%s|%s|%lld", from, to, (long long)(hour + 0.5));
        int ok = mcf_lab_request(&manager, argv[1], request_text, NULL, NULL);
        while (ok && v.wait) {
            ok = mcf_lab_request(&manager, argv[1], "replay", print_replay, &v);
            if (strcmp(v.state, "running") != 0 && strcmp(v.state, "paused") != 0)
                break;
            mcf_sleep(50);
        }
        return finish(ok, "", "");
    }
    if (argc == 3 && !strcmp(argv[0], "jump"))
        return finish(request(argv[1], "replay|jump", argv + 2, 1, NULL), "", "");
    if (argc == 2)
        for (const char *const *w = (const char *const[]){"pause", "continue", "stop", NULL}; *w; w++)
            if (!strcmp(argv[0], *w)) {
                char text[32];
                snprintf(text, sizeof text, "replay|%s", *w);
                return finish(request(argv[1], text, NULL, 0, NULL), "", "");
            }
    return usage_error("unknown or incomplete 'replay' command: ", argc ? argv[0] : "");
}

static int events_command(int argc, char **argv)
{
    static event_visit v;
    if (argc == 2 && !strcmp(argv[0], "show")) {
        if (!mcf_lab_request(&manager, argv[1], "events", print_event, &v))
            return finish(0, "", "");
        if (!v.titled)
            printf("There are none yet. Add one with 'events add', or in the topology file.\n");
        return 0;
    }
    if ((argc == 2 || (argc == 3 && !strcmp(argv[2], "--wait"))) && !strcmp(argv[0], "start")) {
        int ok = mcf_lab_request(&manager, argv[1], "events|start", NULL, NULL);
        v.wait = v.running = argc == 3;
        while (ok && v.running) {
            mcf_sleep(200);
            ok = mcf_lab_request(&manager, argv[1], "events", print_event, &v);
        }
        return finish(ok, "", "");
    }
    if (argc == 2 && !strcmp(argv[0], "stop"))
        return finish(request(argv[1], "events|stop", NULL, 0, NULL), "", "");
    if (argc >= 4 && !strcmp(argv[0], "add"))
        return finish(request(argv[1], "events|add", argv + 2, argc - 2, NULL), "", "");
    if (argc == 3 && !strcmp(argv[0], "remove"))
        return finish(request(argv[1], "events|remove", argv + 2, 1, NULL), "", "");
    return usage_error("unknown or incomplete 'events' command: ", argc ? argv[0] : "");
}

static int capture_command(int argc, char **argv)
{
    char path[MCF_PATH];
    if (argc == 4 && !strcmp(argv[0], "start")) {
        char *words[2] = {argv[2], path};
        if (!mcf_absolute_path(path, argv[3]))
            return finish(mcf_vm_fail(&manager, "'%s' is not a valid path", argv[3]), "", "");
        return finish(request(argv[1], "capture", words, 2, NULL), "Recording to %s\n", path);
    }
    if (argc == 3 && !strcmp(argv[0], "stop"))
        return finish(request(argv[1], "capture", argv + 2, 1, print_captured), "", "");
    return usage_error("unknown or incomplete 'capture' command: ", argc ? argv[0] : "");
}

static void print_route(void *context, char *line)
{
    char *p[6];
    (void)context;
    if (!strncmp(line, "routing|", 8))
        printf("%-19s %-16s %-10s %-5s %s\n", "NETWORK", "NEXT HOP", "INTERFACE", "HOPS",
               !strcmp(line + 8, "manual") ? "SET BY" : !strcmp(line + 8, "latency") ? "LATENCY" : !strcmp(line + 8, "throughput") ? "THROUGHPUT" : "");
    else if (split(line, p, 6))
        printf("%-19s %-16s %-10s %-5s %s\n", p[1], p[2], p[3], p[4], !strcmp(p[5], "-") ? "" : !strcmp(p[5], "manual") ? "hand" :
               !strcmp(p[5], "unusable") ? "hand, but its interface is cut off" : p[5]);
}

static void print_learned(void *context, char *line)
{
    char *p[6];
    (void)context;
    if (!strncmp(line, "table|", 6)) {
        int arp = !strcmp(line + 6, "arp");
        if (arp)
            printf("%-26s ", "ADDRESS");
        else if (!strcmp(line + 6, "vlan"))
            printf("%-5s ", "VLAN");
        printf("%-18s %-10s %7s  %s\n", "MAC", arp ? "INTERFACE" : "PORT", "AGE", "DEVICE");
        return;
    }
    if (!split(line, p, 6))
        return;
    if (!strcmp(p[0], "arp"))
        printf("%-26s ", p[1]);
    else if (strcmp(p[1], "-") != 0)
        printf("%-5s ", p[1]);
    printf("%-18s %-10s %5s s  %s\n", strcmp(p[2], "-") != 0 ? p[2] : "(asking)", p[3], p[4], p[5]);
}

static int check_topology(const char *file)
{
    static const char *const kinds[] = {"router", "switch", "host", "backbone", "region", "test"};
    mcf_topology *t = malloc(sizeof *t);
    char id[MCF_NAME], ip[16];
    int ok = t != NULL, titled = 0;
    if (ok && !mcf_topology_load(t, file))
        ok = mcf_vm_fail(&manager, "%s: %s", file, t->error);
    ok = ok && mcf_lab_id(&manager, file, id);
    for (int i = 0; ok && i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        int region = t->devices[x->device].type == MCF_BACKBONE;
        int peer = mcf_topology_peer(t, i);
        const mcf_device *d = &t->devices[region ? t->ifaces[peer].device : x->device];
        if (d->type == MCF_REGION && !region)
            continue; /* shown from the host's side */
        if (!titled++)
            printf("%s\nRoutes: %s\n\n", t->name, t->routing == MCF_BY_LATENCY ? "least delay" :
                   t->routing == MCF_BY_THROUGHPUT ? "most bandwidth" : t->routing == MCF_MANUAL ? "set by hand" : "fewest hops");
        if (x->wildcard)
            continue;
        printf("%-7s %s%s%s", kinds[d->type], d->name, region ? "" : ".", region ? "" : x->name);
        if (x->address) {
            mcf_format_ip(ip, x->address);
            printf("  %s%s", ip, x->dhcp ? " (DHCP server)" : "");
        }
        if (x->bits6) {
            char ip6[MCF_IP6_TEXT];
            mcf_ip6_format(ip6, &x->address6);
            printf("  %s/%d", ip6, x->bits6);
        }
        if (x->nat)
            printf("  internet access");
        else if (region)
            ;
        else if (peer >= 0)
            printf("  -> %s.%s", t->devices[t->ifaces[peer].device].name, t->ifaces[peer].name);
        else
            printf("  not connected");
        char vlans[400] = "";
        if (x->link >= 0 && !x->vlan)
            mcf_vlan_format(vlans, sizeof vlans, t, &t->links[x->link]);
        printf("%s%s%s\n", vlans[0] ? "  (" : "", vlans, vlans[0] ? ")" : "");
    }
    free(t);
    return finish(ok, "\n%s has no mistakes.\n", file);
}

static int print_result(void *context, const char *line)
{
    (void)context;
    puts(line);
    fflush(stdout);
    return 1;
}

static int start_network(const char *file)
{
    char id[MCF_NAME];
    int ok = mcf_lab_start(&manager, file, id);
    return finish(ok, "The network '%s' is running.\n", id);
}

typedef struct { const char *network; int headless, wait, found, failed; } vm_visit;

static void start_in_network(const char *name, void *context)
{
    vm_visit *v = context;
    mcf_vm vm;
    size_t n = strlen(v->network);
    if (!mcf_vm_load(&manager, name, &vm) || strncmp(vm.net, v->network, n) != 0 || vm.net[n] != '/')
        return;
    v->found++;
    if (mcf_vm_get_state(&manager, name) == MCF_VM_STOPPED)
        v->failed += start(name, v->headless);
    else
        printf("%s is already on.\n", name);
}

/* The first visit asks them all, and the second waits for each. */
static void shut_down_in_network(const char *name, void *context)
{
    vm_visit *v = context;
    mcf_vm vm;
    size_t n = strlen(v->network);
    if (!mcf_vm_load(&manager, name, &vm) || strncmp(vm.net, v->network, n) != 0 || vm.net[n] != '/')
        return;
    v->found++;
    if (mcf_vm_get_state(&manager, name) == MCF_VM_STOPPED)
        return;
    if (!v->wait) {
        printf("Shutting down %s...\n", name);
        fflush(stdout);
    }
    if (!mcf_vm_shutdown(&manager, name, v->wait ? 200 : 0) && v->wait && mcf_vm_get_state(&manager, name) != MCF_VM_STOPPED)
        v->failed += finish(0, "", "");
}

static int visit_vms(vm_visit v, int shut_down)
{
    char path[MCF_PATH];
    if (!mcf_path(path, "%s/networks/%s/active.topology", manager.home, v.network) || !mcf_exists(path))
        return finish(mcf_vm_fail(&manager, "there is no network '%s'", v.network), "", "");
    if (mcf_path(path, "%s/vms", manager.home))
        mcf_list_dir(path, shut_down ? shut_down_in_network : start_in_network, &v);
    if (!v.found)
        return finish(mcf_vm_fail(&manager, "the network '%s' has no virtual machines", v.network), "", "");
    if (shut_down && !v.wait) {
        v.wait = 1;
        return visit_vms(v, 1);
    }
    return v.failed != 0;
}

static int net_command(int argc, char **argv)
{
    char path[MCF_PATH];
    if (argc == 1 && !strcmp(argv[0], "status")) {
        int count = 0;
        mcf_path(path, "%s/networks", manager.home);
        mcf_list_dir(path, print_network, &count);
        if (!count)
            printf("There are no networks yet. Start one with 'mcfabric-cli net start FILE'.\n");
        return 0;
    }
    if (argc == 2) {
        if (!strcmp(argv[0], "check"))
            return check_topology(argv[1]);
        if (!strcmp(argv[0], "start"))
            return start_network(argv[1]);
        if (!strcmp(argv[0], "status"))
            return finish(mcf_lab_request(&manager, argv[1], "status", print_host, argv[1]), "", "");
        if (!strcmp(argv[0], "stop"))
            return finish(mcf_lab_stop(&manager, argv[1]), "Stopped the network '%s'.\n", argv[1]);
        if (!strcmp(argv[0], "detach"))
            return finish(mcf_vm_set_net(&manager, argv[1], "nat"), "Detached %s.\n", argv[1]);
    }
    if ((argc == 2 || (argc == 3 && !strcmp(argv[2], "--yes"))) && !strcmp(argv[0], "delete"))
        return argc == 2 && !confirm("Forget the network %s and unplug its VMs?", argv[1]) ? 1 :
               finish(mcf_lab_delete(&manager, argv[1]), "Deleted the network '%s'.\n", argv[1]);
    char six[300];
    if ((argc == 5 || argc == 6) && (!strcmp(argv[0], "ping") || !strcmp(argv[0], "trace") || !strcmp(argv[0], "tcpping")) &&
        !strcmp(argv[argc - 1], "-6")) { /* to the IPv6 address of a device */
        snprintf(six, sizeof six, "%s%s", strchr(argv[3], ':') ? "" : "ipv6:", argv[3]);
        argv[3] = six;
        argc--;
    }
    if (argc == 4 && (!strcmp(argv[0], "ping") || !strcmp(argv[0], "trace")))
        return finish(mcf_lab_test(&manager, argv[1], argv[2], argv[3],
                                   argv[0][0] == 't' ? MCF_TRACE : MCF_PING, 0, print_result, NULL), "", "");
    if ((argc == 4 || argc == 5) && !strcmp(argv[0], "tcpping")) {
        unsigned port = MCF_USUAL_PORT;
        if (argc == 5 && !number_option(argv[4], 1, 65535, &port))
            return usage_error("the port must be from 1 to 65535, not ", argv[4]);
        return finish(mcf_lab_test(&manager, argv[1], argv[2], argv[3], MCF_TCP_PING, (int)port, print_result, NULL), "", "");
    }
    if (argc == 3 && (!strcmp(argv[0], "routes") || !strcmp(argv[0], "arp") || !strcmp(argv[0], "macs")))
        return finish(request(argv[1], argv[0], argv + 2, 1, argv[0][0] == 'r' ? print_route : print_learned), "", "");
    if (argc == 2 && !strcmp(argv[0], "keep"))
        return finish(mcf_lab_keep(&manager, argv[1]), "Kept the routes and firewall rules of '%s'.\n", argv[1]);
    if ((argc == 2 || (argc == 3 && !strcmp(argv[2], "--headless"))) && !strcmp(argv[0], "start-vms"))
        return visit_vms((vm_visit){.network = argv[1], .headless = argc == 3}, 0);
    if (argc == 2 && !strcmp(argv[0], "shutdown-vms"))
        return visit_vms((vm_visit){.network = argv[1]}, 1);
    if ((argc == 3 || argc == 4) && !strcmp(argv[0], "ssh"))
        return finish(request(argv[1], "ssh", argv + 2, argc - 2, print_port), "", "");
    if (argc == 3 && !strcmp(argv[0], "clear"))
        return finish(request(argv[1], "forget", argv + 2, 1, NULL), "Cleared the table of %s.\n", argv[2]);
    if (argc == 4 && !strcmp(argv[0], "power"))
        return finish(request(argv[1], "power", argv + 2, 2, NULL),
                      !strcmp(argv[3], "on") ? "Turned %s on.\n" : "Turned %s off.\n", argv[2]);
    if (argc == 4 && !strcmp(argv[0], "attach"))
        return finish(mcf_lab_attach(&manager, argv[1], argv[2], argv[3]), "Attached %s.\n", argv[3]);
    return usage_error("unknown or incomplete 'net' command: ", argc ? argv[0] : "");
}

static int move_home(const char *folder)
{
    int shown = -1;
    mcf_move_steps steps = {show_move, NULL, &shown};
    int ok = mcf_move_home(&manager, folder, &steps);
    printf(shown >= 0 ? "\n" : "");
    if (!ok)
        return finish(0, "", "");
    if (manager.message[0])
        printf("Note: %s.\n", manager.message);
    printf("Everything is in %s now. Use that folder from now on, with --home or MCFABRIC_HOME.\n", manager.home);
    return 0;
}

int main(int argc, char **argv)
{
    const char *home = NULL;
    int first = 1;
    if (argc > 2 && !strcmp(argv[1], "--home")) {
        home = argv[2];
        first = 3;
    }
    if (first >= argc || !strcmp(argv[first], "help") || !strcmp(argv[first], "--help")) {
        fputs(usage, first >= argc ? stderr : stdout);
        fputs(net_usage, first >= argc ? stderr : stdout);
        fputs(route_usage, first >= argc ? stderr : stdout);
        fputs(more_usage, first >= argc ? stderr : stdout);
        fputs(replay_usage, first >= argc ? stderr : stdout);
        fputs(disk_usage, first >= argc ? stderr : stdout);
        fputs(usb_usage, first >= argc ? stderr : stdout);
        fputs(cd_usage, first >= argc ? stderr : stdout);
        fputs(snapshot_usage, first >= argc ? stderr : stdout);
        fputs(move_usage, first >= argc ? stderr : stdout);
        return first >= argc ? 2 : 0;
    }
    if (!mcf_net_start()) {
        fprintf(stderr, "mcfabric-cli: cannot start networking\n");
        return 1;
    }
    if (!mcf_vm_manager_open(&manager, home))
        return finish(0, "", "");
    int result;
    if (!strcmp(argv[first], "check") && first + 1 == argc)
        result = check();
    else if (!strcmp(argv[first], "image"))
        result = image_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "move") && first + 2 == argc)
        result = move_home(argv[first + 1]);
    else if (!strcmp(argv[first], "snapshot"))
        result = snapshot_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "vm"))
        result = vm_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "net"))
        result = net_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "link"))
        result = link_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "route"))
        result = route_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "firewall"))
        result = firewall_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "path"))
        result = path_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "egress"))
        result = egress_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "traffic"))
        result = traffic_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "replay"))
        result = replay_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "events"))
        result = events_command(argc - first - 1, argv + first + 1);
    else if (!strcmp(argv[first], "capture"))
        result = capture_command(argc - first - 1, argv + first + 1);
    else
        result = usage_error("unknown command ", argv[first]);
    mcf_net_stop();
    return result;
}
