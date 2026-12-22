/* SPDX-License-Identifier: GPL-3.0-or-later */
/* mcfabric-cli: manages virtual machines from the command line. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/net.h"
#include "platform/system.h"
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
    "      --net nat|none     default nat, which gives internet access\n"
    "      --accel NAME       default whpx on Windows, kvm on Linux; tcg is slow\n"
    "      --password TEXT    for Ubuntu cloud images: log in as 'ubuntu'\n"
    "  vm start NAME [--headless]\n"
    "  vm shutdown NAME            ask the VM to shut down, and wait\n"
    "  vm stop NAME                cut the power; unsaved work is lost\n"
    "  vm reset NAME [--yes]       erase its changes and go back to its image\n"
    "  vm eject NAME               remove the installer after installing\n"
    "  vm delete NAME [--yes]\n"
    "  vm screenshot NAME FILE.png\n"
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
    if (n > 5 && !strcmp(name + n - 5, ".part"))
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
        printf("%-20s %-15s %8s %5s  %s\n", "NAME", "STATE", "MEMORY", "CPUS", "MADE FROM");
    } else {
        printf("There are no VMs yet.\n");
    }
    for (size_t i = 0; i < list.count; i++) {
        mcf_vm vm;
        if (mcf_vm_load(&manager, list.names[i], &vm)) {
            const char *iso = strrchr(vm.iso, '/');
            printf("%-20s %-15s %5u MB %5u  %s\n", vm.name,
                   states[mcf_vm_get_state(&manager, vm.name)], vm.memory, vm.cpus,
                   vm.base[0] ? vm.base : iso ? iso + 1 : "installer (ejected)");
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

static int vm_command(int argc, char **argv)
{
    if (argc == 1 && !strcmp(argv[0], "list"))
        return list_vms();
    if (argc < 2)
        return usage_error("unknown or incomplete 'vm' command", "");
    const char *command = argv[0], *name = argv[1];
    if (!strcmp(command, "create"))
        return create(name, argv + 2, argc - 2);
    if (!strcmp(command, "screenshot") && argc == 3)
        return finish(mcf_vm_screenshot(&manager, name, argv[2]), "Saved %s.\n", argv[2]);
    if (!strcmp(command, "start") && (argc == 2 || (argc == 3 && !strcmp(argv[2], "--headless"))))
        return start(name, argc == 3);
    int yes = argc == 3 && !strcmp(argv[2], "--yes");
    if (argc == 2 || yes) {
        if (!strcmp(command, "reset"))
            return !yes && !confirm("Erase everything changed in %s?", name) ? 1 :
                   finish(mcf_vm_reset(&manager, name), "%s is back to its image.\n", name);
        if (!strcmp(command, "delete"))
            return !yes && !confirm("Delete %s and its disk?", name) ? 1 :
                   finish(mcf_vm_delete(&manager, name), "Deleted %s.\n", name);
    }
    if (argc == 2) {
        if (!strcmp(command, "shutdown")) {
            printf("Waiting for %s to shut down...\n", name);
            fflush(stdout);
            return finish(mcf_vm_shutdown(&manager, name, 90), "%s has shut down.\n", name);
        }
        if (!strcmp(command, "stop"))
            return finish(mcf_vm_stop(&manager, name), "Stopped %s.\n", name);
        if (!strcmp(command, "eject"))
            return finish(mcf_vm_eject(&manager, name), "Removed the installer from %s.\n", name);
    }
    return usage_error("unknown or incomplete 'vm' command: ", command);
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
    else if (!strcmp(argv[first], "vm"))
        result = vm_command(argc - first - 1, argv + first + 1);
    else
        result = usage_error("unknown command ", argv[first]);
    mcf_net_stop();
    return result;
}
