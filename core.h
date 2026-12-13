/*
 * BattFix - calculation part (no PSP dependencies, so it can be tested on a PC).
 */
#ifndef BF_CORE_H
#define BF_CORE_H

typedef unsigned int bf_u32;

#define BF_K_ONE 1000 /* speed factor 1.000: drains exactly like the logged run */
#define BF_K_MIN 400
#define BF_K_MAX 2500

/* Discharge curve taken from one BatterySteve log. */
typedef struct {
    int valid;
    bf_u32 fullcap;    /* full capacity (mAh) the battery reported in the log */
    bf_u32 total;      /* runtime of the logged run, seconds */
    bf_u32 first[101]; /* second at which shown percent p first appeared */
} bf_curve;

/* Streaming parser for a BatterySteve log. */
typedef struct {
    char line[200];
    int len;
    int rows;
    int start_pct;
    int min_pct;
    bf_u32 last_t;
    bf_u32 fullcap;
    bf_curve *out;
} bf_parser;

void bf_parse_begin(bf_parser *ps, bf_curve *out);
void bf_parse_feed(bf_parser *ps, const char *data, int n);
int bf_parse_end(bf_parser *ps); /* 1 = usable curve in *out */

/* Position inside the time a percent value stays on screen. */
enum { BF_POS_MID = 0, BF_POS_TIMED = 1, BF_POS_END = 2 };

typedef struct {
    bf_u32 k_base;  /* learned speed factor loaded at start (x1000) */
    bf_u32 k_learn; /* value to store; equals k_base until this session measured */
    bf_u32 k_show;  /* factor used for the time display in this session */
    int learned;    /* set to 1 whenever k_learn changed */

    int last_pct;
    int pos;
    bf_u32 change_t;
    bf_u32 start_t; /* start of the current discharge session */

    int anchor_valid;
    bf_u32 anchor_ref;
    bf_u32 anchor_t;

    int out_pct; /* corrected percent */
    int out_min; /* corrected minutes left */
} bf_session;

void bf_session_init(bf_session *s, bf_u32 k_base, bf_u32 now);
/* Forget timing state (after sleep, charging, ...); keeps the factors. */
void bf_session_reset(bf_session *s, bf_u32 now);
void bf_session_update(bf_session *s, const bf_curve *c, int shown_pct,
                       int discharging, int may_learn, bf_u32 now);

#endif
