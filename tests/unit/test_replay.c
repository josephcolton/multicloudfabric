/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Reads measured delays from files, and replays them with a simulated clock. With a second folder, it
 * reads the measurements there too, and compares them with what the network does. */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "core/lab.h"
#include "core/measurements.h"
#include "network/replay.h"
#include "platform/net.h"

enum { S = 1000000000 };
#ifdef _WIN32
#define HOME "test-replay-home"
#else
#define HOME "/tmp/mcf-test-replay" /* a network needs a short path */
#endif
static mcf_vm_manager m;
static mcf_topology *t;
static mcf_fabric *f;
static mcf_replay *r;

static void to_host(void *context, int iface, const uint8_t *frame, size_t n) { (void)context, (void)iface, (void)frame, (void)n; }
static void to_internet(void *context, int device, const uint8_t *frame, size_t n) { (void)context, (void)device, (void)frame, (void)n; }

static void test_times(void)
{
    static const char *const bad[] = {"", "20250202", "20250202-050", "20250202-05000", "20250230-0000", "20251301-0000", "20250100-0000",
                                      "20250202-2400", "20250202-0060", "20250202 0000", "+0250202-0000", "19691231-2359", "20230229-0000"};
    char text[MCF_REPLAY_TIME];
    CHECK(mcf_replay_minutes("19700101-0000") == 0 && mcf_replay_minutes("20250202-0500") == INT64_C(1738472400) / 60);
    CHECK(mcf_replay_minutes("20240229-2359") + 1 == mcf_replay_minutes("20240301-0000"));
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        CHECK(mcf_replay_minutes(bad[i]) == MCF_NO_TIME);
    int wrong = 0;
    for (int64_t day = 0; day < 150000; day++) {
        mcf_replay_time(text, day * 1440 + day % 1440);
        wrong += mcf_replay_minutes(text) != day * 1440 + day % 1440;
    }
    CHECK(!wrong);
}

static void write(const char *path, const char *text)
{
    FILE *out = fopen(path, "wb");
    CHECK(out && fputs(text, out) >= 0);
    if (out)
        fclose(out);
}

static uint64_t delay(const char *from, const char *to)
{
    return mcf_fabric_path(f, mcf_topology_region(t, from), mcf_topology_region(t, to))->settings.delay_us;
}

static void start_network(void)
{
    mcf_replay_free(r);
    mcf_fabric_free(f);
    f = mcf_fabric_new(t, &(mcf_fabric_callbacks){to_host, to_internet, NULL}, NULL, 0, 1);
    r = mcf_replay_new(t, f);
}

#define AWS "aws.us-east-1"
#define AZURE "azure.westeurope"
#define GCP "gcp.asia-east1"
#define FROM(x) mcf_replay_minutes(x)
#define NONE MCF_NO_TIME

static void test_example(const char *folder)
{
    char path[1024], id[MCF_NAME];
    mcf_measurements x;
    mcf_replay_status s;
    snprintf(path, sizeof path, "%s/three-clouds.topology", folder);
    const int opened = mcf_lab_open(&m, path, id) && mcf_lab_load(&m, id, t);
    CHECK(opened);
    if (!opened) {
        printf("%s\n", m.message);
        exit(1);
    }
    snprintf(path, sizeof path, "%s/made-up-day", folder);
    CHECK(mcf_measurements_load(&m, id, path, &x));
    CHECK(x.files == 24 && x.pairs == 6 && !x.missing_pairs && !x.gaps && !x.kept && x.least_ms == 81.5 && x.most_ms == 383.5 &&
          x.first == FROM("20250101-0000") && x.last == FROM("20250101-2300"));

    start_network();
    const uint64_t before = delay(AWS, AZURE), rate = mcf_fabric_path(f, mcf_topology_region(t, AWS), mcf_topology_region(t, AZURE))->settings.bandwidth_bps;
    CHECK(mcf_replay_now(r, 0).state == MCF_REPLAY_NONE && mcf_replay_next(r) == INT64_MAX && mcf_replay_start(r, NONE, NONE, 1000, 0));
    CHECK(mcf_replay_load(r, NULL) && !mcf_replay_load(r, mcf_recording_read(HOME "/networks/three-clouds/replay.rtt")));
    CHECK(mcf_replay_now(r, 0).state == MCF_REPLAY_READY && mcf_replay_jump(r, x.first, 0) && mcf_replay_pause(r, 1, 0));
    CHECK(mcf_replay_start(r, NONE, NONE, 99, 0) && mcf_replay_start(r, NONE, NONE, 3600001, 0) &&
          mcf_replay_start(r, FROM("20250102-0000"), NONE, 1000, 0) && mcf_replay_start(r, FROM("20250101-0500"), FROM("20250101-0400"), 1000, 0));
    CHECK(delay(AWS, AZURE) == before);

    /* One hour each second, and each at its time, however late it is asked. */
    CHECK(!mcf_replay_start(r, NONE, NONE, 1000, 5 * (int64_t)S) && delay(AWS, AZURE) == 40750 && delay(AZURE, AWS) == 41000);
    CHECK(mcf_replay_next(r) == 6 * (int64_t)S);
    mcf_replay_run(r, 14 * (int64_t)S - 1);
    CHECK(delay(AZURE, GCP) < 120000);
    mcf_replay_run(r, 14 * (int64_t)S + 300000000);
    s = mcf_replay_now(r, 14 * (int64_t)S + 300000000);
    CHECK(delay(AZURE, GCP) == 191500 && s.step == 10 && s.steps == 24 && s.minutes == FROM("20250101-0900") && s.since_ms == 300);
    CHECK(mcf_fabric_path(f, mcf_topology_region(t, AWS), mcf_topology_region(t, AZURE))->settings.bandwidth_bps == rate);
    CHECK(mcf_replay_load(r, mcf_recording_read(HOME "/networks/three-clouds/replay.rtt"))); /* not now */

    /* A pause does not take time away from the hour. */
    CHECK(!mcf_replay_pause(r, 1, 14 * (int64_t)S + 400000000) && mcf_replay_pause(r, 1, 15 * (int64_t)S) && mcf_replay_next(r) == INT64_MAX);
    CHECK(mcf_replay_now(r, 90 * (int64_t)S).since_ms == 400);
    CHECK(!mcf_replay_pause(r, 0, 100 * (int64_t)S) && mcf_replay_next(r) == 100 * (int64_t)S + 600000000);
    CHECK(!mcf_replay_jump(r, FROM("20250101-1359"), 101 * (int64_t)S) && mcf_replay_now(r, 101 * (int64_t)S).minutes == FROM("20250101-1300") &&
          mcf_replay_next(r) == 102 * (int64_t)S);
    CHECK(mcf_replay_jump(r, FROM("20250102-0000"), 0) && mcf_replay_jump(r, x.first - 1, 0));

    /* At the end, the last delays stay until it is stopped. */
    mcf_replay_run(r, 200 * (int64_t)S);
    CHECK(mcf_replay_now(r, 200 * (int64_t)S).state == MCF_REPLAY_DONE && mcf_replay_now(r, 200 * (int64_t)S).step == 24 && mcf_replay_next(r) == INT64_MAX);
    CHECK(!mcf_replay_jump(r, x.last, 200 * (int64_t)S) && mcf_replay_now(r, 0).state == MCF_REPLAY_RUNNING);
    mcf_replay_stop(r);
    CHECK(delay(AWS, AZURE) == before && mcf_replay_now(r, 0).state == MCF_REPLAY_READY);

    /* Only a part. Something else may change the paths meanwhile. */
    CHECK(!mcf_replay_start(r, FROM("20250101-0830"), FROM("20250101-1000"), 3600000, 0) && mcf_replay_now(r, 0).steps == 2 &&
          mcf_replay_now(r, 0).from == FROM("20250101-0900") && mcf_replay_next(r) == 3600 * (int64_t)S);
    CHECK(mcf_settings_apply(&mcf_fabric_path(f, mcf_topology_region(t, AWS), mcf_topology_region(t, AZURE))->settings, "loss=5%"));
    CHECK(!mcf_replay_start(r, NONE, NONE, 100, 0)); /* begins again, from the delays before the first time */
    mcf_replay_run(r, S);
    mcf_replay_stop(r);
    CHECK(delay(AWS, AZURE) == before && mcf_fabric_path(f, mcf_topology_region(t, AWS), mcf_topology_region(t, AZURE))->settings.loss == 0.05);
}

#define FOLDER HOME "/files"
static void test_files(void)
{
    char id[MCF_NAME] = "three-clouds";
    mcf_measurements x;
    CHECK(mcf_make_dirs(FOLDER));
    CHECK(!mcf_measurements_load(&m, id, FOLDER, &x) && strstr(m.message, "no files like"));
    /* Other columns do not matter, nor other regions. What is not there stays as it was, also during a gap. */
    write(FOLDER "/summary-20250201-1100.data", "[metrics]\ndelay|MIN|ADD+1\n[edges]\r\n" AWS "|" AZURE "|cost=20.00,delay=80.00,bandwidth=5000.00\r\n"
          AWS "|mars|delay=9\n" AZURE "|" AWS "|delay=0.00\n");
    write(FOLDER "/summary-20250201-1200.data", "[edges]\n" AZURE "|" AWS "|delay=100\n");
    write(FOLDER "/summary-20250201-1500.metrics", "[edges]\n" AWS "|" AZURE "|delay=90.5,cost=1");
    write(FOLDER "/summary-20250201-1500.data", "[edges]\n" AWS "|" AZURE "|delay=1\n"); /* the same time, but .metrics counts */
    write(FOLDER "/notes.metrics", "nothing");
    write(FOLDER "/summary-20250201-1300.txt", "nothing");
    CHECK(mcf_measurements_load(&m, id, FOLDER, &x) && x.files == 3 && x.pairs == 2 && x.missing_pairs == 4 && x.gaps == 1 && x.kept == 2);
    start_network();
    const uint64_t before = delay(AZURE, AWS);
    CHECK(!mcf_replay_load(r, mcf_recording_read(HOME "/networks/three-clouds/replay.rtt")) && mcf_replay_now(r, 0).missing == 4);
    CHECK(!mcf_replay_start(r, NONE, NONE, 1000, 0) && delay(AWS, AZURE) == 40000 && delay(AZURE, AWS) == before);
    mcf_replay_run(r, S);
    CHECK(delay(AWS, AZURE) == 40000 && delay(AZURE, AWS) == 50000 && mcf_replay_next(r) == 4 * (int64_t)S); /* three hours */
    mcf_replay_run(r, 4 * (int64_t)S);
    CHECK(delay(AWS, AZURE) == 45250 && delay(AZURE, AWS) == 50000 && delay(AWS, GCP) == 94500);
    mcf_replay_stop(r);

    static const char *const wrong[] = {"x", "-1", "1x", "", "nan", "inf", "200000"};
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        char text[200];
        snprintf(text, sizeof text, "[edges]\n\n" AWS "|" AZURE "|delay=%s\n", wrong[i]);
        write(FOLDER "/summary-20250201-1200.data", text);
        CHECK(!mcf_measurements_load(&m, id, FOLDER, &x) && strstr(m.message, "line 3 of summary-20250201-1200.data"));
    }
    for (int i = 0; i < 3; i++)
        write((const char *const[]){FOLDER "/summary-20250201-1100.data", FOLDER "/summary-20250201-1200.data", FOLDER "/summary-20250201-1500.metrics"}[i], "[edges]\nmars|venus|delay=1\n");
    CHECK(!mcf_measurements_load(&m, id, FOLDER, &x) && strstr(m.message, "none of the files"));
    CHECK(mcf_exists(HOME "/networks/three-clouds/replay.rtt")); /* the last good ones stay */
    static const char *const names[] = {"summary-20250201-1100.data", "summary-20250201-1200.data", "summary-20250201-1500.metrics", "summary-20250201-1500.data", "notes.metrics", "summary-20250201-1300.txt"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        char path[200];
        snprintf(path, sizeof path, FOLDER "/%s", names[i]);
        CHECK(mcf_remove_file(path));
    }
    CHECK(mcf_remove_dir(FOLDER));

    /* A damaged recording is refused. */
    mcf_recording *one = mcf_recording_new(1, 2);
    strcpy(one->pairs[0].from, AWS);
    strcpy(one->pairs[0].to, AZURE);
    one->minutes[1] = 60;
    one->delays_us[1] = 7;
    CHECK(mcf_recording_write(one, HOME "/a.rtt"));
    mcf_recording *two = mcf_recording_read(HOME "/a.rtt");
    CHECK(two && two->minutes[1] == 60 && two->delays_us[1] == 7);
    mcf_recording_free(two);
    one->minutes[1] = 0;
    CHECK(mcf_recording_write(one, HOME "/a.rtt") && !mcf_recording_read(HOME "/a.rtt"));
    write(HOME "/a.rtt", "MCFRTT1\n1234567890");
    CHECK(!mcf_recording_read(HOME "/a.rtt") && !mcf_recording_read(HOME "/none") && !mcf_recording_new(1000000, 20000));
    mcf_recording_free(one);
    CHECK(mcf_remove_file(HOME "/a.rtt"));
}

/* Each value of real files, read again in a simpler way. */
static void test_real(const char *folder)
{
    mcf_measurements x;
    char path[1200], line[1024], stamp[MCF_REPLAY_TIME];
    int compared = 0, wrong = 0;
    const int64_t began = mcf_clock_ms();
    CHECK(mcf_measurements_load(&m, "three-clouds", folder, &x));
    printf("%d files read in %lld ms: %d pairs, %g to %g ms, %d gaps\n", x.files, (long long)(mcf_clock_ms() - began), x.pairs, x.least_ms, x.most_ms, x.gaps);
    start_network();
    CHECK(!mcf_replay_load(r, mcf_recording_read(HOME "/networks/three-clouds/replay.rtt")) && !mcf_replay_start(r, NONE, NONE, 1000, 0));
    for (int i = 0; i < x.files; i++) {
        mcf_replay_run(r, i * (int64_t)S);
        mcf_replay_time(stamp, x.first + i * 60);
        snprintf(path, sizeof path, "%s/summary-%s.metrics", folder, stamp);
        FILE *in = fopen(path, "r");
        CHECK(in);
        while (in && fgets(line, sizeof line, in)) {
            char from[64], to[64];
            double ms;
            if (sscanf(line, "%63[^|]|%63[^|]|delay=%lf", from, to, &ms) != 3 || mcf_topology_region(t, from) < 0 || mcf_topology_region(t, to) < 0)
                continue;
            const double off = (double)delay(from, to) - ms * 500;
            compared++;
            wrong += off > 1 || off < -1;
        }
        if (in)
            fclose(in);
    }
    CHECK(!wrong && compared == x.files * 6);
    printf("%d delays compared\n", compared);
}

int main(int argc, char **argv)
{
    t = malloc(sizeof *t);
    if (argc < 2 || !t || !mcf_net_start() || !mcf_vm_manager_open(&m, HOME))
        return 2;
    test_times();
    test_example(argv[1]);
    test_files();
    if (argc > 2)
        test_real(argv[2]);
    mcf_replay_free(r);
    mcf_fabric_free(f);
    CHECK(mcf_lab_delete(&m, "three-clouds") && !mcf_exists(HOME "/networks/three-clouds"));
    free(t);
    FINISH();
}
