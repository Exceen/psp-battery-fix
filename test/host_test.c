/*
 * PC test for core.c: cc -O2 -Wall -o host_test test/host_test.c core.c
 * usage: host_test <BatterySteve log>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../core.h"

static bf_curve curve;

/* Replays the log itself as if it were a live session, `speed` x1000 slower. */
static void replay(const char *path, bf_u32 speed, int every_s, int from_s, int to_s)
{
    FILE *f = fopen(path, "r");
    char line[256];
    bf_session s;
    int inited = 0;
    bf_u32 last_print = 0;

    printf("\n-- replay speed %.2f, session from %d s to %d s --\n", speed / 1000.0,
           from_s, to_s);
    printf("   time  shown  fixed%%  fixed_left  true_left\n");
    while (fgets(line, sizeof line, f)) {
        int h, m, sec, batt;
        bf_u32 t, now;
        if (sscanf(line, "rt:%d:%d:%d, batt:%d", &h, &m, &sec, &batt) != 4) continue;
        t = h * 3600 + m * 60 + sec;
        if ((int)t < from_s || (int)t > to_s) continue;
        now = (bf_u32)((unsigned long long)t * speed / 1000);
        if (!inited) { bf_session_init(&s, BF_K_ONE, now); inited = 1; last_print = now; }
        bf_session_update(&s, &curve, batt, 1, 1, now);
        if (now - last_print >= (bf_u32)every_s || now == last_print) {
            bf_u32 true_left = (bf_u32)((unsigned long long)(curve.total - t) * speed / 1000);
            printf("  %5u  %5d  %6d  %10d  %9u   k_show=%u k_learn=%u\n", now / 60, batt,
                   s.out_pct, s.out_min, true_left / 60, s.k_show, s.k_learn);
            last_print = now;
        }
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    bf_parser ps;
    char buf[77]; /* odd chunk size on purpose */
    FILE *f;
    size_t n;
    int p;

    if (argc < 2) { fprintf(stderr, "usage: %s log\n", argv[0]); return 2; }
    f = fopen(argv[1], "rb");
    if (!f) { perror("open"); return 2; }
    bf_parse_begin(&ps, &curve);
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) bf_parse_feed(&ps, buf, (int)n);
    fclose(f);
    if (!bf_parse_end(&ps)) { printf("log NOT usable (rows=%d)\n", ps.rows); return 1; }

    printf("fullcap=%u mAh, total=%u s (%u min), rows=%d\n", curve.fullcap, curve.total,
           curve.total / 60, ps.rows);
    for (p = 100; p > 0; p--)
        if (curve.first[p - 1] < curve.first[p]) { printf("NOT monotone at %d\n", p); return 1; }

    printf("\nshown -> fixed%% / minutes left (unknown position, factor 1.0)\n");
    for (p = 100; p >= 0; p -= 5) {
        bf_session s;
        bf_session_init(&s, BF_K_ONE, 0);
        bf_session_update(&s, &curve, p, 1, 0, 0);
        printf("  %3d -> %3d%%  %3d min\n", p, s.out_pct, s.out_min);
    }

    replay(argv[1], 1000, 900, 0, 1 << 30);
    replay(argv[1], 1300, 300, 3600, 3600 + 1500); /* 25-minute session, 30% lighter load */
    replay(argv[1], 700, 300, 6000, 6000 + 2400);  /* heavier load */
    return 0;
}
