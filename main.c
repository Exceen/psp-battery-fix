/*
 * BattFix - corrects the battery percent and time-left values of the PSP,
 * using a BatterySteve log of the inserted battery as reference.
 *
 * Kernel plugin for ARK. Files live in ms0:/SEPLUGINS/battfix/ :
 *   *.txt                 BatterySteve logs (any name, any number of batteries)
 *   learn_<mAh>.dat       learned speed factor for that battery (written by us)
 *   sessions_<mAh>.csv    our own log of percent changes (written by us)
 */
#include <pspkernel.h>
#include <pspinit.h>
#include <systemctrl.h>
#include <string.h>
#include "core.h"

PSP_MODULE_INFO("BattFix", PSP_MODULE_KERNEL, 1, 0);
PSP_MAIN_THREAD_ATTR(0);

#define BF_DIR "ms0:/SEPLUGINS/battfix"
#define POLL_US (3 * 1000 * 1000)
#define CAP_TOLERANCE 30          /* mAh difference still seen as the same battery */
#define SESSION_LOG_MAX (512 * 1024)  /* when reached, the oldest entries go */
#define SESSION_LOG_KEEP (256 * 1024)

/* scePower (user library) function IDs */
#define NID_LIFE_PERCENT 0x2085D15D
#define NID_LIFE_TIME    0x8EFB3FA2
#define NID_FULL_CAP     0xFD18A0FF
#define NID_ONLINE       0x87440F5E
#define NID_EXIST        0x0AFD0D8B
#define NID_VOLT         0x483CE86B
#define NID_RTC_TICK     0x3F7AD767

static int (*p_percent)(void);
static int (*p_lifetime)(void);
static int (*p_fullcap)(void);
static int (*p_online)(void);
static int (*p_exist)(void);
static int (*p_volt)(void);
static int (*p_rtc_tick)(u64 *tick);

/* Read by the hooks, written only by our thread. */
static volatile int g_active;
static volatile int g_online;
static volatile int g_out_pct;
static volatile int g_out_min;

static bf_curve g_curve;
static bf_curve g_tmp;
static bf_parser g_parser;
static bf_session g_sess;
static SceIoDirent g_dirent;
static char g_iobuf[512];
static char g_path[320];
static char g_path2[320];
static char g_logbuf[1024];
static int g_loglen;

/* ---------- hooks ---------- */

static int hook_percent(void)
{
    int r = p_percent();
    if (r < 0 || !g_active) return r;
    return g_out_pct;
}

static int hook_lifetime(void)
{
    int r = p_lifetime();
    if (r < 0 || !g_active || g_online) return r;
    return g_out_min;
}

/* ---------- small text helpers (no libc in kernel plugins) ---------- */

static char *put_str(char *d, const char *s)
{
    while (*s) *d++ = *s++;
    *d = 0;
    return d;
}

static char *put_uint(char *d, u32 v)
{
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) *d++ = tmp[--n];
    *d = 0;
    return d;
}

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static int contains_nocase(const char *s, const char *key)
{
    for (; *s; s++) {
        const char *a = s, *b = key;
        while (*b && lower(*a) == *b) { a++; b++; }
        if (!*b) return 1;
    }
    return 0;
}

static int ends_with_txt(const char *name)
{
    int n = 0;
    while (name[n]) n++;
    return n > 4 && name[n - 4] == '.' && lower(name[n - 3]) == 't' &&
           lower(name[n - 2]) == 'x' && lower(name[n - 1]) == 't';
}

/* ---------- files ---------- */

static int load_curve_file(const char *path, bf_curve *out)
{
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    int n;
    if (fd < 0) return 0;
    bf_parse_begin(&g_parser, out);
    while ((n = sceIoRead(fd, g_iobuf, sizeof(g_iobuf))) > 0)
        bf_parse_feed(&g_parser, g_iobuf, n);
    sceIoClose(fd);
    return bf_parse_end(&g_parser);
}

static void make_path_in(char *dst, const char *prefix, u32 cap, const char *ext)
{
    char *d = put_str(dst, BF_DIR "/");
    d = put_str(d, prefix);
    d = put_uint(d, cap);
    put_str(d, ext);
}

static void make_path(const char *prefix, u32 cap, const char *ext)
{
    make_path_in(g_path, prefix, cap, ext);
}

/* Copies src to dst starting at `offset`; with skip_line the copy starts
 * after the first line break, so it never begins in the middle of a line. */
static int copy_file(const char *src, const char *dst, int offset, int skip_line)
{
    SceUID in, out;
    int n, ok = 1;

    in = sceIoOpen(src, PSP_O_RDONLY, 0);
    if (in < 0) return 0;
    out = sceIoOpen(dst, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (out < 0) { sceIoClose(in); return 0; }
    sceIoLseek(in, offset, PSP_SEEK_SET);
    while ((n = sceIoRead(in, g_iobuf, sizeof(g_iobuf))) > 0) {
        int from = 0;
        if (skip_line) {
            while (from < n && g_iobuf[from] != '\n') from++;
            if (from == n) continue;
            from++;
            skip_line = 0;
        }
        if (n > from && sceIoWrite(out, g_iobuf + from, n - from) != n - from) {
            ok = 0;
            break;
        }
    }
    sceIoClose(in);
    sceIoClose(out);
    return ok;
}

/* Drops the oldest entries of the session log, keeping the newest part. */
static void log_trim(u32 cap, int size)
{
    make_path_in(g_path, "sessions_", cap, ".csv");
    make_path_in(g_path2, "sessions_", cap, ".tmp");
    if (copy_file(g_path, g_path2, size - SESSION_LOG_KEEP, 1) &&
        copy_file(g_path2, g_path, 0, 0)) {
        /* done: the log now holds only the newest part */
    }
    sceIoRemove(g_path2);
}

static u32 load_learned(u32 cap)
{
    SceUID fd;
    int n, i;
    u32 v = 0;

    make_path("learn_", cap, ".dat");
    fd = sceIoOpen(g_path, PSP_O_RDONLY, 0);
    if (fd < 0) return BF_K_ONE;
    n = sceIoRead(fd, g_iobuf, 15);
    sceIoClose(fd);
    for (i = 0; i < n && g_iobuf[i] >= '0' && g_iobuf[i] <= '9'; i++)
        v = v * 10 + (u32)(g_iobuf[i] - '0');
    if (v < BF_K_MIN || v > BF_K_MAX) return BF_K_ONE;
    return v;
}

static void save_learned(u32 cap, u32 k)
{
    SceUID fd;
    char buf[16], *e;

    make_path("learn_", cap, ".dat");
    fd = sceIoOpen(g_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0) return;
    e = put_uint(buf, k);
    *e++ = '\n';
    sceIoWrite(fd, buf, (int)(e - buf));
    sceIoClose(fd);
}

static void log_flush(u32 cap)
{
    SceUID fd;
    if (g_loglen == 0) return;
    make_path("sessions_", cap, ".csv");
    fd = sceIoOpen(g_path, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd >= 0) {
        int size = (int)sceIoLseek(fd, 0, PSP_SEEK_END);
        sceIoWrite(fd, g_logbuf, g_loglen);
        sceIoClose(fd);
        if (size + g_loglen >= SESSION_LOG_MAX) log_trim(cap, size + g_loglen);
    }
    g_loglen = 0;
}

/* seconds,shown,corrected,minutes_left,millivolt,on_ac,factor */
static void log_line(u32 now, int shown, int online)
{
    char *d;
    int mv = p_volt ? p_volt() : 0;

    if (g_loglen > (int)sizeof(g_logbuf) - 80) return;
    d = g_logbuf + g_loglen;
    d = put_uint(d, now);                         *d++ = ',';
    d = put_uint(d, (u32)shown);                  *d++ = ',';
    d = put_uint(d, (u32)g_sess.out_pct);         *d++ = ',';
    d = put_uint(d, (u32)g_sess.out_min);         *d++ = ',';
    d = put_uint(d, mv > 0 ? (u32)mv : 0);        *d++ = ',';
    d = put_uint(d, online ? 1 : 0);              *d++ = ',';
    d = put_uint(d, g_sess.k_show);               *d++ = '\n';
    g_loglen = (int)(d - g_logbuf);
}

static void log_marker(const char *text)
{
    char *d;
    if (g_loglen > (int)sizeof(g_logbuf) - 80) return;
    d = g_logbuf + g_loglen;
    d = put_str(d, text);
    *d++ = '\n';
    g_loglen = (int)(d - g_logbuf);
}

/* Picks the BatterySteve log that belongs to the inserted battery: the one
 * whose reported full capacity is closest (longest run wins a tie). */
static void load_profile(u32 cap)
{
    SceUID dfd;
    u32 best_diff = 0xFFFFFFFF;

    g_active = 0;
    g_curve.valid = 0;

    dfd = sceIoDopen(BF_DIR);
    if (dfd < 0) return;
    for (;;) {
        u32 diff;
        char *d;

        memset(&g_dirent, 0, sizeof(g_dirent));
        if (sceIoDread(dfd, &g_dirent) <= 0) break;
        if (FIO_S_ISDIR(g_dirent.d_stat.st_mode)) continue;
        if (!ends_with_txt(g_dirent.d_name)) continue;

        d = put_str(g_path, BF_DIR "/");
        put_str(d, g_dirent.d_name);
        if (!load_curve_file(g_path, &g_tmp)) continue;

        diff = g_tmp.fullcap > cap ? g_tmp.fullcap - cap : cap - g_tmp.fullcap;
        if (diff > CAP_TOLERANCE) continue;
        if (diff < best_diff || (diff == best_diff && g_tmp.total > g_curve.total)) {
            best_diff = diff;
            memcpy(&g_curve, &g_tmp, sizeof(g_curve));
        }
    }
    sceIoDclose(dfd);
}

/* ---------- worker thread ---------- */

static u32 find_power(u32 nid)
{
    return sctrlHENFindFunction("scePower_Service", "scePower", nid);
}

static int resolve(void)
{
    p_percent  = (void *)find_power(NID_LIFE_PERCENT);
    p_lifetime = (void *)find_power(NID_LIFE_TIME);
    p_fullcap  = (void *)find_power(NID_FULL_CAP);
    p_online   = (void *)find_power(NID_ONLINE);
    p_exist    = (void *)find_power(NID_EXIST);
    p_volt     = (void *)find_power(NID_VOLT);
    p_rtc_tick = (void *)sctrlHENFindFunction("sceRTC_Service", "sceRtc", NID_RTC_TICK);
    return p_percent && p_lifetime && p_fullcap && p_online && p_exist;
}

static int worker(SceSize args, void *argp)
{
    char *app;
    int i, may_learn;
    u32 now = 0, usec_acc = 0, prev_low;
    u64 prev_rtc = 0;
    int have_rtc = 0;
    u32 loaded_cap = 0;   /* capacity the battery reported when we loaded */
    u32 last_save = 0, last_flush = 0;
    int last_shown = -1, last_online = -1;

    (void)args; (void)argp;

    /* Never touch the values while BatterySteve itself is measuring. */
    app = sceKernelInitFileName();
    if (app && contains_nocase(app, "batterysteve")) return 0;

    for (i = 0; i < 20 && !resolve(); i++) sceKernelDelayThread(500 * 1000);
    if (!resolve()) return 0;

    sctrlHENPatchSyscall((void *)p_percent, hook_percent);
    sctrlHENPatchSyscall((void *)p_lifetime, hook_lifetime);

    /* Learn only from games/homebrew; the XMB draws much less power. */
    may_learn = sceKernelInitKeyConfig() != PSP_INIT_KEYCONFIG_VSH;

    sceKernelDelayThread(2 * 1000 * 1000); /* let the memory stick settle */
    prev_low = sceKernelGetSystemTimeLow();

    for (;;) {
        u32 low = sceKernelGetSystemTimeLow();
        u32 d_us = low - prev_low;
        int skipped = d_us > 20 * 1000 * 1000;
        int exist, cap, shown, online;

        prev_low = low;
        usec_acc += d_us;
        now += usec_acc / 1000000;
        usec_acc %= 1000000;

        /* Sleep mode shows up as real time running ahead of system time. */
        if (p_rtc_tick) {
            u64 rtc = 0;
            if (p_rtc_tick(&rtc) >= 0) {
                if (have_rtc && (rtc < prev_rtc || rtc - prev_rtc > (u64)d_us + 20000000ULL))
                    skipped = 1;
                prev_rtc = rtc;
                have_rtc = 1;
            }
        }

        exist = p_exist();
        cap = p_fullcap();
        if (exist <= 0 || cap <= 0) {
            g_active = 0;
            loaded_cap = 0;
            sceKernelDelayThread(POLL_US);
            continue;
        }

        if ((u32)cap != loaded_cap) { /* first run, or the battery was swapped */
            if (g_curve.valid) log_flush(g_curve.fullcap);
            g_loglen = 0;
            load_profile((u32)cap);
            loaded_cap = (u32)cap;
            if (g_curve.valid) {
                bf_session_init(&g_sess, load_learned(g_curve.fullcap), now);
                log_marker("# start");
            }
            last_shown = -1;
            last_online = -1;
            last_save = last_flush = now;
        } else if (skipped && g_curve.valid) {
            bf_session_reset(&g_sess, now);
            log_marker("# resume");
        }

        if (g_curve.valid) {
            shown = p_percent();
            online = p_online() > 0;
            if (shown >= 0) {
                bf_session_update(&g_sess, &g_curve, shown, !online, may_learn, now);
                g_out_pct = g_sess.out_pct;
                g_out_min = g_sess.out_min;
                g_online = online;
                g_active = 1;

                if (shown != last_shown || online != last_online) {
                    log_line(now, shown, online);
                    last_shown = shown;
                    last_online = online;
                }
            }
            if (g_sess.learned && now - last_save >= 120) {
                save_learned(g_curve.fullcap, g_sess.k_learn);
                g_sess.learned = 0;
                last_save = now;
            }
            if (now - last_flush >= 300 || g_loglen > (int)sizeof(g_logbuf) - 160) {
                log_flush(g_curve.fullcap);
                last_flush = now;
            }
        }

        sceKernelDelayThread(POLL_US);
    }
    return 0;
}

int module_start(SceSize args, void *argp)
{
    SceUID thid = sceKernelCreateThread("BattFix", worker, 0x20, 0x4000, 0, NULL);
    (void)args; (void)argp;
    if (thid >= 0) sceKernelStartThread(thid, 0, NULL);
    return 0;
}

int module_stop(SceSize args, void *argp)
{
    (void)args; (void)argp;
    return 0;
}
