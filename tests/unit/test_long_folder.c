/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runs a real network in the longest folder that is allowed, with the longest names. */
#include <string.h>

#include "check.h"
#include "core/lab.h"
#include "platform/net.h"

#define N40 "a234567890123456789012345678901234567890"
#define CABLE "a23456789012345" /* the longest name of an interface */
static const char topology[] =
    "[global]\nversion=1\nname=Long\n[switches]\ns1|Switch\n-iface|intX\n"
    "[hosts]\n" N40 "|Host\n-iface|" CABLE "\n[links]\n" N40 "." CABLE "|s1.intX\n";

int main(void)
{
    static mcf_vm_manager m;
    static char home[MCF_PATH], longer[MCF_PATH + 1], path[MCF_PATH], id[MCF_NAME];
    size_t start;
    CHECK(mcf_net_start() && mcf_absolute_path(home, "test-long"));
    start = strlen(home);
    if (start + 2 > MCF_HOME_MAX) {
        printf("skipped: %s is too long already\n", home);
        return 0;
    }
    for (size_t n = start; n < MCF_HOME_MAX; n++) /* a folder every 50 letters */
        home[n] = (n - start) % 50 == 0 && n + 1 < MCF_HOME_MAX ? '/' : 'x';
    home[MCF_HOME_MAX] = '\0';

    /* One letter more is refused at once, and nothing is made there. */
    snprintf(longer, sizeof longer, "%sx", home);
    CHECK(!mcf_vm_manager_open(&m, longer) && strstr(m.message, "too long") && !mcf_exists(longer));

    CHECK(mcf_vm_manager_open(&m, home));
    CHECK(mcf_path(path, "%s/" N40 ".topology", home));
    FILE *f = fopen(path, "wb");
    CHECK(f && fputs(topology, f) >= 0 && fclose(f) == 0);
    int on = mcf_lab_start(&m, path, id);
    if (!on)
        puts(m.message);
    CHECK(on && mcf_lab_running(&m, id));
    mcf_remove_file(path);

    CHECK(mcf_path(path, "%s/networks/" N40 "/" N40 "." CABLE ".sock", home));
    CHECK(strlen(path) == MCF_HOME_MAX + 112);
    for (int i = 0; i < 20; i++) {
        mcf_socket s = mcf_net_connect_file(path);
        CHECK(s != MCF_NO_SOCKET);
        mcf_net_close(s);
    }
    strcpy(strrchr(path, '/'), "/none.sock");
    CHECK(mcf_net_connect_file(path) == MCF_NO_SOCKET);
    if (on)
        CHECK(mcf_lab_stop(&m, id) && !mcf_lab_running(&m, id));
    CHECK(mcf_lab_delete(&m, id));
    CHECK(mcf_path(path, "%s/networks/%s.lock", home, id) && mcf_remove_file(path)); /* it stays on Linux */

    /* QEMU answers there too. */
    if (m.qemu[0] && m.qemu_img[0] && !mcf_vm_test_accel(&m, "tcg")) {
        puts(m.message);
        failures++;
    }

    static const char *const folders[] = {"images", "vms", "networks"};
    for (int i = 0; i < 3; i++)
        CHECK(mcf_path(path, "%s/%s", home, folders[i]) && mcf_remove_dir(path));
    for (; strlen(home) >= start; *strrchr(home, '/') = '\0')
        CHECK(mcf_remove_dir(home));
    mcf_net_stop();
    FINISH();
}
