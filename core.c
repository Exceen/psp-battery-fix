/*
 * BattFix - calculation part (no PSP dependencies, so it can be tested on a PC).
 */
#include "core.h"

/* ---------- BatterySteve log parser ---------- */

static int is_digit(char c) { return c >= '0' && c <= '9'; }

/* Find `key` in `s`; returns pointer behind it or 0. */
static const char *find_after(const char *s, const char *key)
{
    for (; *s; s++) {
        const char *a = s, *b = key;
        while (*b && *a == *b) { a++; b++; }
        if (!*b) return a;
    }
    return 0;
}

static const char *read_uint(const char *s, bf_u32 *out)
{
    bf_u32 v = 0;
    if (!is_digit(*s)) return 0;
    while (is_digit(*s)) { v = v * 10 + (bf_u32)(*s - '0'); s++; }
    *out = v;
    return s;
}

/* Line looks like:
 * rt:00:04:00, batt:97, eq:1658 mAh /1790 mAh , bV:4.19V v, life:06:53  min, fps:15 */
static void parse_line(bf_parser *ps)
{
    const char *s = ps->line, *q;
    bf_u32 h, m, sec, batt, cap, t;
    int p;

    if (s[0] != 'r' || s[1] != 't' || s[2] != ':') return;
    s = read_uint(s + 3, &h);
    if (!s || *s != ':') return;
    s = read_uint(s + 1, &m);
    if (!s || *s != ':') return;
    s = read_uint(s + 1, &sec);
    if (!s) return;
    q = find_after(s, "batt:");
    if (!q || !read_uint(q, &batt) || batt > 100) return;
    t = h * 3600 + m * 60 + sec;

    q = find_after(s, "eq:");
    if (q) {
        q = find_after(q, "/");
        if (q) {
            while (*q == ' ') q++;
            if (read_uint(q, &cap) && cap > 0) ps->fullcap = cap;
        }
    }

    if (ps->rows == 0) {
        ps->start_pct = (int)batt;
        ps->min_pct = (int)batt;
        for (p = (int)batt; p <= 100; p++) ps->out->first[p] = 0;
    } else if ((int)batt < ps->min_pct) {
        /* Percent values that were skipped get the same time. */
        for (p = ps->min_pct - 1; p >= (int)batt; p--) ps->out->first[p] = t;
        ps->min_pct = (int)batt;
    }
    /* A percent that goes up again (voltage recovering) is ignored. */
    ps->rows++;
    ps->last_t = t;
}

void bf_parse_begin(bf_parser *ps, bf_curve *out)
{
    int p;
    ps->len = 0;
    ps->rows = 0;
    ps->start_pct = 0;
    ps->min_pct = 0;
    ps->last_t = 0;
    ps->fullcap = 0;
    ps->out = out;
    out->valid = 0;
    out->fullcap = 0;
    out->total = 0;
    for (p = 0; p <= 100; p++) out->first[p] = 0;
}

void bf_parse_feed(bf_parser *ps, const char *data, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        char c = data[i];
        if (c == '\n' || c == '\r') {
            ps->line[ps->len] = 0;
            if (ps->len > 0) parse_line(ps);
            ps->len = 0;
        } else if (ps->len < (int)sizeof(ps->line) - 1) {
            ps->line[ps->len++] = c;
        }
    }
}

int bf_parse_end(bf_parser *ps)
{
    int p;
    bf_curve *c = ps->out;

    if (ps->len > 0) {
        ps->line[ps->len] = 0;
        parse_line(ps);
        ps->len = 0;
    }
    /* Need a full run: started (nearly) full, ended (nearly) empty, 30+ min. */
    if (ps->rows < 60 || ps->start_pct < 95 || ps->min_pct > 5 ||
        ps->fullcap == 0 || ps->last_t < 1800)
        return 0;

    /* BatterySteve logs every 30 s, the PSP died somewhere after the last line. */
    c->total = ps->last_t + 15;
    for (p = ps->min_pct - 1; p >= 0; p--) c->first[p] = c->total;
    c->fullcap = ps->fullcap;
    c->valid = 1;
    return 1;
}

/* ---------- live estimate ---------- */

void bf_session_reset(bf_session *s, bf_u32 now)
{
    s->last_pct = -1;
    s->pos = BF_POS_MID;
    s->change_t = now;
    s->start_t = now;
    s->anchor_valid = 0;
    s->k_show = s->k_learn;
}

void bf_session_init(bf_session *s, bf_u32 k_base, bf_u32 now)
{
    if (k_base < BF_K_MIN || k_base > BF_K_MAX) k_base = BF_K_ONE;
    s->k_base = k_base;
    s->k_learn = k_base;
    s->learned = 0;
    s->out_pct = 0;
    s->out_min = 0;
    bf_session_reset(s, now);
}

/* base + (r - base) * w / 1000, with w in 0..1000 */
static bf_u32 blend(bf_u32 base, bf_u32 r, bf_u32 w)
{
    int d = (int)r - (int)base;
    return (bf_u32)((int)base + d * (int)w / 1000);
}

static void learn_step(bf_session *s, const bf_curve *c, int pct, int may_learn,
                       bf_u32 now)
{
    bf_u32 ref_here = c->first[pct];
    bf_u32 ref_el, real, r, w;

    /* The first minutes are skipped: starting a game makes the voltage (and
     * with it the shown percent) sag at once, which is not real drain. */
    if (now - s->start_t < 120) return;

    if (!s->anchor_valid) {
        s->anchor_valid = 1;
        s->anchor_ref = ref_here;
        s->anchor_t = now;
        return;
    }
    if (ref_here <= s->anchor_ref) return;
    ref_el = ref_here - s->anchor_ref; /* time the logged run needed */
    real = now - s->anchor_t;          /* time it really took now */
    if (ref_el < 600 || real < 60) return;

    r = real * 1000 / ref_el;
    if (r < BF_K_MIN) r = BF_K_MIN;
    if (r > BF_K_MAX) r = BF_K_MAX;

    /* Display: trust this session more the longer it has been measured. */
    w = ref_el * 1000 / 1800;
    if (w > 800) w = 800;
    s->k_show = blend(s->k_base, r, w);

    /* Stored value: move slowly, by the share of the curve this session saw. */
    if (may_learn) {
        bf_u32 k;
        w = 2 * ref_el * 1000 / c->total;
        if (w > 300) w = 300;
        k = blend(s->k_base, r, w);
        if (k != s->k_learn) {
            s->k_learn = k;
            s->learned = 1;
        }
    }
}

void bf_session_update(bf_session *s, const bf_curve *c, int shown_pct,
                       int discharging, int may_learn, bf_u32 now)
{
    bf_u32 start, end, dwell, into, rem, pct;
    int p = shown_pct;

    if (!c->valid || c->total == 0) return;
    if (p < 0) p = 0;
    if (p > 100) p = 100;

    if (!discharging) {
        s->anchor_valid = 0;
        s->start_t = now;
        s->pos = BF_POS_MID;
    } else if (s->last_pct < 0) {
        if (p == 100) {
            s->pos = BF_POS_TIMED;
            s->change_t = now;
        } else {
            s->pos = BF_POS_MID;
        }
    } else if (p < s->last_pct) {
        s->pos = BF_POS_TIMED;
        s->change_t = now;
        learn_step(s, c, p, may_learn, now);
    } else if (p > s->last_pct) {
        /* Went up by itself: we are at the border to the lower value. */
        s->pos = BF_POS_END;
    }
    s->last_pct = p;

    start = c->first[p];
    end = (p > 0) ? c->first[p - 1] : c->total;
    if (end < start) end = start;
    if (end > c->total) end = c->total;
    if (start > end) start = end;
    dwell = end - start;

    if (s->pos == BF_POS_TIMED) {
        into = now - s->change_t;
        if (into > dwell) into = dwell;
    } else if (s->pos == BF_POS_END) {
        into = dwell;
    } else {
        into = (p == 100) ? 0 : dwell / 2;
    }

    rem = c->total - (start + into); /* seconds left in the logged run */
    pct = (rem * 100 + c->total / 2) / c->total;
    if (pct > 100) pct = 100;
    if (pct == 0 && rem > 0) pct = 1;

    s->out_pct = (int)pct;
    s->out_min = (int)(rem * s->k_show / 60000);
}
