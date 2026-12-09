/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Advanced Sequencer: the Playhead page (page 2 of SEQUENCER PAGE SETUP).
 *
 * Page 1 is the stock PER TRACK page. Page 2 uses a stock inverted title bar,
 * a centered TRK.# tab and eight values in two rows of four, each value above
 * its narrow label. Lock previews use the stock inverted-value box. The stock
 * page vtable slots are redirected here; every path that is not page 2 in
 * PER TRACK falls through to the stock handlers.
 */
#include <stdint.h>

#include "mk2/core.h"
#include "mk2/seq-playhead.h"

void poc_mram_sync(void);

#define PAGEDRAW ((void (*)(void *, void *))0x4008043Au)
#define PAGEKEY ((int (*)(void *, void *))0x40080C62u)
#define PAGELED ((int (*)(void *, uint32_t, uint32_t))0x40080430u)
#define PAGEENC ((int (*)(void *, void *))0x4008003Cu)
#define GRIDKEY ((int (*)(void *, void *))0x40070C00u)
#define GRIDLED ((void (*)(void *, uint32_t, uint32_t))0x4006FC6Eu)
#define GRID_VTABLE 0x401F907Cu
#define MAIN_VTABLE 0x401F7AC0u
#define SETUP_VTABLE 0x401FB9C0u
#define LEDMGR ((uintptr_t (*)(void))0x40199C02u)
#define KEYCODE ((int (*)(void *))0x40114984u)
#define KEYDOWN ((int (*)(void *))0x401149DCu)
#define APP ((uintptr_t (*)(void))0x40198B7Eu)
#define SEQ ((uintptr_t (*)(uintptr_t))0x40041D18u)
#define TRACKAT ((int (*)(uintptr_t))0x4004ABB8u)
#define MIDIONE ((int (*)(uintptr_t))0x4004DF14u)
#define MIDITWO ((int (*)(uintptr_t))0x4004DF5Eu)
#define CLEAR ((void (*)(void *, int, int))0x40113700u)

/* The stock page's 8-pixel value font, wrapped the way the stock page wraps
 * it: a two-word font reference whose second word is the font object. */
#define FONTREF_INIT ((void (*)(void *, const void *))0x401147D8u)
#define VALUE_FONT ((const void *)0x402A1C10u)

#define PATTERN_BASE 0x41776CB8u
#define PATTERN_STRIDE 0x1DB8Cu
#define ACTIVE_PATTERN (*(void **)0x4316501Cu)
#define PATTERN_MODE_OFF 0x1DB79u
#define TRACK_STRIDE 0x6A5u
#define TRACK_LENGTH_OFF 0x48Cu

#define PROJECT_PTR (*(void **)0x44F370A0u)
#define SEQ_STATE (*(void **)0x44F370C0u)
#define SEQ_HELD_OFF 0x258u
#define SEQ_VALID_OFF 0x269u
#define SEQ_REC_OFF 0x270u
#define PANEL_KEY_MASK 0x44DC8644u

#define LED_PAGE 19
#define LED_WHITE 0x71
#define LED_RED 0x11
#define LED_ORANGE 0x81

#define KEY_UP 11
#define KEY_LEFT 13
#define KEY_DOWN 14
#define KEY_RIGHT 15

/* The stock setup view's own lifecycle slots. */
#define STOCK_VIEW_INIT ((void (*)(void *, uint32_t))0x4011AFBCu)
#define STOCK_VIEW_CLOSE ((void (*)(void *))0x4011B1CAu)
#define SHIFT ((int (*)(void *))0x40114A18u)
#define KEY_HELD ((int (*)(int))0x4011E150u)
#define REMEMBER_SUBPAGE 0x4099D5CCu

static void *s_page;
static uint8_t s_page2;
static uint8_t s_page_left;
static uint8_t s_page_key_down;
static uint8_t s_enc_seen;
static uintptr_t s_grid_cache;
static int8_t s_enc_acc[8];
static int8_t s_enc_dir[8];
static uint8_t s_enc_push;
static uint8_t s_enc_push_moved;
static int8_t s_prob_acc;
static int8_t s_prob_dir;
static int8_t s_jump_acc;
static int8_t s_jump_dir;
static int8_t s_jump_rate;
static int8_t s_jump_key;
static uint8_t s_no_reset_owned;
static uint8_t s_key_red;
static uint32_t s_key_sig;

static void enc_reset_all(void);
static void enc_reset_param(int param);
static void base_reset(int param);
static uint32_t held_signature(int track, int n, const int *steps);
static int any_held_lock(void);
static int clamp_param(int param, int value, int len,
                       const void *pattern, int track);

int poc_marker_present(int track, int step);
int poc_marker_set_param(int track, int step, int param);
int poc_marker_clear_param(int track, int step, int param);
void poc_lock_sync_trigs(int track);

volatile uint32_t core_playhead_ui_debug[8] = {
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu
};

static uint32_t rd32(uintptr_t a) { return *(volatile uint32_t *)a; }
static uint8_t rd8(uintptr_t a) { return *(volatile uint8_t *)a; }
static uint16_t rd16(uintptr_t a) { return *(volatile uint16_t *)a; }

static int in_ram(uintptr_t a)
{
    return a >= 0x40000000u && a < 0x48000000u;
}

/* The stock page's two record checks, kept from the base. */
int core_page_rec_check(void *seq)
{
    const uint8_t *s = (const uint8_t *)seq;

    if (s[0x2b5] || s[0x2b6])
        return 1;
    return s[SEQ_VALID_OFF] && s[SEQ_REC_OFF];
}

static void *active_pattern(void)
{
    void *p = ACTIVE_PATTERN;
    uintptr_t base = PATTERN_BASE;
    uintptr_t v = (uintptr_t)p;

    if (v < base || (v - base) % PATTERN_STRIDE || (v - base) / PATTERN_STRIDE >= 128)
        return 0;
    return p;
}

static int per_track(void)
{
    void *p = active_pattern();
    return p && rd8((uintptr_t)p + PATTERN_MODE_OFF) == 1;
}

static int track_len(const void *pattern, int track)
{
    uintptr_t la = (uintptr_t)pattern + (uint32_t)track * TRACK_STRIDE +
                   TRACK_LENGTH_OFF;
    int len = ((int)rd8(la) << 8) | rd8(la + 1);

    if (len < 1)
        len = 1;
    if (len > 128)
        len = 128;
    return len;
}

static int current_track(void)
{
    void *project = PROJECT_PTR;

    if (!in_ram((uintptr_t)project))
        return -1;
    {
        int t = TRACKAT((uintptr_t)project + 0x30u);
        return (t >= 0 && t < 16) ? t : -1;
    }
}

static int seq_state_ok(void)
{
    void *s = SEQ_STATE;
    return in_ram((uintptr_t)s) && rd8((uintptr_t)s + SEQ_VALID_OFF) != 0;
}

static int seq_rec_armed(void)
{
    void *s = SEQ_STATE;
    return seq_state_ok() && rd8((uintptr_t)s + SEQ_REC_OFF) != 0;
}

static uint16_t physical_trig_mask(void)
{
    return (uint16_t)(rd8(PANEL_KEY_MASK + 3u) |
                      ((uint16_t)rd8(PANEL_KEY_MASK + 4u) << 8));
}

static int held_steps(int *steps)
{
    void *s = SEQ_STATE;
    int n = 0;
    int i;

    if (!seq_state_ok())
        return 0;
    for (i = 0; i < 4; i++) {
        uint32_t bits = rd32((uintptr_t)s + SEQ_HELD_OFF + (uint32_t)i * 4u);
        int b;

        if (i == 0)
            bits |= physical_trig_mask();
        for (b = 0; b < 32; b++) {
            if (bits & (1u << b)) {
                int step = i * 32 + b;
                if (n < 16)
                    steps[n++] = step;
            }
        }
    }
    return n;
}

static uint32_t held_signature(int track, int n, const int *steps)
{
    uint32_t sig = (uint32_t)(track + 1) * 0x9E3779B9u;
    int i;

    for (i = 0; i < n; i++)
        sig = sig * 33u + (uint32_t)steps[i] + 1u;
    return sig ? sig : 1u;
}

static void invalidate(void)
{
    if (s_page && in_ram((uintptr_t)s_page))
        fw_invalidate(s_page);
}

static int page_sync(void *page)
{
    if (!s_page_left && page && page != s_page)
        s_page = page;
    if (!per_track())
        s_page2 = 0;
    return s_page2;
}

static int remember_subpage(void)
{
    return rd8(REMEMBER_SUBPAGE) != 0;
}

/* The setup view constructor calls its init slot. This is the only place a
 * new view visit starts; TRK selection does not recreate the view. */
void core_setup_view_init(void *view, uint32_t flag)
{
    STOCK_VIEW_INIT(view, flag);
    s_page = 0;
    s_page_left = 0;
    s_page_key_down = 0;
    s_enc_seen = 0;
    s_enc_push = 0;
    s_enc_push_moved = 0;
    s_no_reset_owned = 0;
    enc_reset_all();
    if (!per_track() || !remember_subpage())
        s_page2 = 0;
}

/* The stock page's NO exit calls this slot. A real close applies REMEMBER
 * SUBPAGE; a temporary cover does not call the slot. */
void core_setup_view_close(void *view)
{
    STOCK_VIEW_CLOSE(view);
    if (!per_track() || !remember_subpage())
        s_page2 = 0;
    s_page = 0;
    s_page_left = 1;
    s_page_key_down = 0;
    s_enc_seen = 0;
    s_enc_push = 0;
    s_enc_push_moved = 0;
    s_no_reset_owned = 0;
    enc_reset_all();
}

/* Grid record is the state the stock page does not know: the record view is
 * live (seq+0x269) and the grid record mode is armed (seq+0x270). */
static int grid_rec(void)
{
    void *s = SEQ_STATE;

    return seq_state_ok() && rd8((uintptr_t)s + SEQ_REC_OFF) != 0;
}

static int is_grid_vtable(uintptr_t v)
{
    return in_ram(v) && v == GRID_VTABLE;
}

/* Find the real grid view: walk the brain view stack for the main view, then
 * its child lists for the GridPageView vtable. */
static uintptr_t grid_view(void)
{
    uintptr_t brain = fw_brain();
    uintptr_t lo, hi, e, p, v, g, st;

    if (!in_ram(brain))
        return 0;
    if (s_grid_cache && is_grid_vtable(rd32(s_grid_cache)))
        return s_grid_cache;
    s_grid_cache = 0;
    lo = rd32(brain + 0x94);
    hi = rd32(brain + 0x98);
    if (!in_ram(lo) || hi <= lo || hi - lo > 0x100)
        return 0;
    for (e = lo; e < hi; e += 0x10) {
        p = rd32(e);
        if (!in_ram(p))
            continue;
        v = rd32(p);
        if (!in_ram(v) || rd32(v) != MAIN_VTABLE)
            continue;
        g = rd32(v + 0x14);
        if (in_ram(g) && is_grid_vtable(rd32(g)))
            return s_grid_cache = g;
        st = rd32(v + 0x2c);
        if (!in_ram(st))
            continue;
        {
            uintptr_t slo = rd32(st + 0x14);
            uintptr_t shi = rd32(st + 0x18);
            uintptr_t x;

            if (shi < slo) {
                uintptr_t t = slo;
                slo = shi;
                shi = t;
            }
            if (!in_ram(slo) || shi <= slo || shi - slo > 0x100000)
                continue;
            for (x = slo; x < shi; x += 4) {
                uintptr_t vv = rd32(x);
                if (in_ram(vv) && is_grid_vtable(rd32(vv)))
                    return s_grid_cache = vv;
            }
        }
    }
    return 0;
}

static char *append_str(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    return p;
}

static char *append_int(char *p, int v)
{
    char tmp[12];
    int n = 0;

    if (v < 0) {
        *p++ = '-';
        v = -v;
    }
    do {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n)
        *p++ = tmp[--n];
    return p;
}

static char *append_pct(char *p, int v)
{
    p = append_int(p, v);
    *p++ = '%';
    return p;
}

/* WINDOW values are FULL (0) and LENGTH-1 .. 2; 1 is a hold and LENGTH is
 * FULL.  The linear list starts at 2 and grows to FULL: 2, ..., L-1, FULL. */
static int window_effective(int v, int len)
{
    if (len <= 2 || v <= 0 || v >= len)
        return 0;
    if (v == 1)
        return 2;
    return v;
}

static int window_index(int v, int len)
{
    v = window_effective(v, len);
    if (len <= 2)
        return 0;
    if (v == 0)
        return len - 2;
    return v - 2;
}

static int window_from_index(int i, int len)
{
    if (len <= 2)
        return 0;
    if (i <= 0)
        return 2;
    if (i >= len - 2)
        return 0;
    return i + 2;
}

static int window_step(int cur, int step, int len)
{
    int i = window_index(cur, len);

    i += step;
    if (i < 0)
        i = 0;
    if (len > 2 && i > len - 2)
        i = len - 2;
    return window_from_index(i, len);
}

static const char *const direction_names[6] = {
    "FWD", "REV", "PEN", "BRN", "RND", "SHUF"
};

static const char *algo_name(int dir)
{
    switch (dir) {
    case CORE_PLAYHEAD_DIRECTION_FWD:
    case CORE_PLAYHEAD_DIRECTION_REV:
        return "WRAP";
    case CORE_PLAYHEAD_DIRECTION_PEN:
        return "EDGE";
    case CORE_PLAYHEAD_DIRECTION_BRN:
        return "PROB";
    case CORE_PLAYHEAD_DIRECTION_RND:
        return "MEM";
    case CORE_PLAYHEAD_DIRECTION_SHUFFLE:
        return "BLOCK";
    default:
        return "PARAM";
    }
}

static int algo_min(int dir)
{
    return dir == CORE_PLAYHEAD_DIRECTION_SHUFFLE ? 1 : 0;
}

static int algo_max(int dir)
{
    switch (dir) {
    case CORE_PLAYHEAD_DIRECTION_FWD:
    case CORE_PLAYHEAD_DIRECTION_REV:
    case CORE_PLAYHEAD_DIRECTION_PEN:
        return 3;
    case CORE_PLAYHEAD_DIRECTION_BRN:
        return 100;
    case CORE_PLAYHEAD_DIRECTION_RND:
        return 8;
    case CORE_PLAYHEAD_DIRECTION_SHUFFLE:
        return 4;
    default:
        return 0;
    }
}

static int algo_default(int dir)
{
    return core_playhead_algo_default(dir);
}

static int algo_step(int dir, int cur, int step)
{
    if (dir != CORE_PLAYHEAD_DIRECTION_SHUFFLE)
        return cur + step;
    if (step > 0)
        return (cur < 2) ? 2 : ((cur < 4) ? 4 : 4);
    return (cur > 2) ? 2 : ((cur > 1) ? 1 : 1);
}

/* FUNC+encoder jumps to an end value.  PROB walks its three musical
 * positions instead of jumping straight to an end. */
static int algo_jump(int dir, int cur, int turn)
{
    if (dir == CORE_PLAYHEAD_DIRECTION_BRN) {
        if (turn > 0)
            return cur < 50 ? 50 : 100;
        return cur > 50 ? 50 : 0;
    }
    return turn > 0 ? algo_max(dir) : algo_min(dir);
}

static int algo_clamp_value(int dir, int v)
{
    if (dir == CORE_PLAYHEAD_DIRECTION_BRN) {
        if (v < 0) return 0;
        if (v > 100) return 100;
        return v;
    }
    if (dir == CORE_PLAYHEAD_DIRECTION_RND) {
        if (v < 0) return 0;
        if (v > 8) return 8;
        return v;
    }
    if (dir == CORE_PLAYHEAD_DIRECTION_SHUFFLE) {
        if (v <= 1) return 1;
        if (v <= 2) return 2;
        return 4;
    }
    if (v < 0) return 0;
    if (v > 3) return 3;
    return v;
}

/* The direction a held REC trig previews.  With no direction lock this is
 * the base direction. */
static int preview_direction(const void *pattern, int track)
{
    int dir;

    if (seq_rec_armed()) {
        int steps[16];
        int n = held_steps(steps);

        if (n > 0) {
            int lv = core_playhead_lock_get(pattern, track, steps[0],
                                             CORE_PLAYHEAD_PARAM_DIRECTION);
            if (lv >= CORE_PLAYHEAD_DIRECTION_FWD &&
                lv <= CORE_PLAYHEAD_DIRECTION_SHUFFLE)
                return lv;
        }
    }
    dir = core_playhead_base_get(pattern, track,
                                 CORE_PLAYHEAD_PARAM_DIRECTION);
    if (dir < 0 || dir > CORE_PLAYHEAD_DIRECTION_SHUFFLE)
        dir = CORE_PLAYHEAD_DIRECTION_FWD;
    return dir;
}

/* The value a held REC trig previews.  PARAM follows the previewed
 * direction: its bundled lock if present, otherwise the base value for that
 * direction. */
static int preview_param_value(const void *pattern, int track, int param)
{
    int steps[16];
    int n = seq_rec_armed() ? held_steps(steps) : 0;
    int v;

    if (param == CORE_PLAYHEAD_PARAM_DIRECTION) {
        if (n > 0) {
            v = core_playhead_lock_get(pattern, track, steps[0], param);
            if (v != CORE_PLAYHEAD_NONE)
                return v;
        }
        v = core_playhead_base_get(pattern, track, param);
        return v == CORE_PLAYHEAD_NONE ? CORE_PLAYHEAD_DIRECTION_FWD : v;
    }
    if (param == CORE_PLAYHEAD_PARAM_PARAM) {
        int dir = preview_direction(pattern, track);

        if (n > 0) {
            v = core_playhead_lock_get(pattern, track, steps[0], param);
            if (v != CORE_PLAYHEAD_NONE)
                return algo_clamp_value(dir, v);
        }
        v = core_playhead_algo_get(pattern, track, dir);
        return v == CORE_PLAYHEAD_NONE ? 0 : v;
    }
    if (param == CORE_PLAYHEAD_PARAM_DIV) {
        if (n > 0) {
            v = core_playhead_lock_get(pattern, track, steps[0], param);
            if (v != CORE_PLAYHEAD_NONE)
                return v;
        }
        v = core_playhead_base_get(pattern, track, param);
        return v == CORE_PLAYHEAD_NONE ? CORE_PLAYHEAD_DIV_OFF : v;
    }
    v = core_playhead_base_get(pattern, track, param);
    return v == CORE_PLAYHEAD_NONE ? 0 : v;
}

static int step_direction(const void *pattern, int track, int step)
{
    int v = core_playhead_lock_get(pattern, track, step,
                                   CORE_PLAYHEAD_PARAM_DIRECTION);

    if (v < CORE_PLAYHEAD_DIRECTION_FWD ||
        v > CORE_PLAYHEAD_DIRECTION_SHUFFLE) {
        v = core_playhead_base_get(pattern, track,
                                   CORE_PLAYHEAD_PARAM_DIRECTION);
        if (v < CORE_PLAYHEAD_DIRECTION_FWD ||
            v > CORE_PLAYHEAD_DIRECTION_SHUFFLE)
            v = CORE_PLAYHEAD_DIRECTION_FWD;
    }
    return v;
}

static int step_param_value(const void *pattern, int track, int step)
{
    int dir = step_direction(pattern, track, step);
    int v = core_playhead_lock_get(pattern, track, step,
                                   CORE_PLAYHEAD_PARAM_PARAM);

    if (v != CORE_PLAYHEAD_NONE)
        return algo_clamp_value(dir, v);
    v = core_playhead_algo_get(pattern, track, dir);
    return v == CORE_PLAYHEAD_NONE ? 0 : v;
}

static void ensure_direction_lock(void *pattern, int track, int step)
{
    int dir;

    if (core_playhead_lock_get(pattern, track, step,
                               CORE_PLAYHEAD_PARAM_DIRECTION) !=
        CORE_PLAYHEAD_NONE)
        return;
    dir = step_direction(pattern, track, step);
    core_playhead_lock_set(pattern, track, step,
                           CORE_PLAYHEAD_PARAM_DIRECTION, dir);
    poc_marker_set_param(track, step, CORE_PLAYHEAD_PARAM_DIRECTION);
}

static const char *const reset_names[3] = { "P.RST", "P.CHG", "FREE" };
/* Stored DIV values keep their old meanings.  /3 uses the spare bit. */
static const char *const div_names[CORE_PLAYHEAD_DIV_MAX + 1] = {
    "/2.5", "/2", "/1.5", "OFF", "/3"
};
/* Knob order, fastest to slowest.  Turning up therefore divides more. */
static const uint8_t div_order[CORE_PLAYHEAD_DIV_MAX + 1] = {
    CORE_PLAYHEAD_DIV_OFF, CORE_PLAYHEAD_DIV_15, CORE_PLAYHEAD_DIV_2,
    CORE_PLAYHEAD_DIV_25, CORE_PLAYHEAD_DIV_3
};
static const char *const param_names[8] = {
    "PLAY", "OFFSET", "WINDOW", "RESET",
    "PARAM", "STRIDE", "DIVIDE", "SWING"
};
/* The bottom row is PARAM, DIVIDE, STRIDE, SWING on the panel, while the
 * logical encoder ids stay 5..8. */
static const uint8_t bottom_order[4] = {
    CORE_PLAYHEAD_PARAM_PARAM, CORE_PLAYHEAD_PARAM_DIV,
    CORE_PLAYHEAD_PARAM_STRIDE, CORE_PLAYHEAD_PARAM_SWING
};

static int encoder_param(int id)
{
    if (id == 6)
        return CORE_PLAYHEAD_PARAM_DIV;
    if (id == 7)
        return CORE_PLAYHEAD_PARAM_STRIDE;
    return id - 1;
}

static int div_index(int value)
{
    int i;

    for (i = 0; i <= CORE_PLAYHEAD_DIV_MAX; i++) {
        if (div_order[i] == value)
            return i;
    }
    return 0;
}

static int div_step(int cur, int step)
{
    int i = div_index(cur) + step;

    if (i < 0)
        i = 0;
    if (i > CORE_PLAYHEAD_DIV_MAX)
        i = CORE_PLAYHEAD_DIV_MAX;
    return div_order[i];
}

/* RND and SHUFFLE ignore STRIDE in the engine.  The page shows OFF and
 * leaves the stored value alone so it comes back with another direction. */
static int stride_ignored(int dir)
{
    return dir == CORE_PLAYHEAD_DIRECTION_RND ||
           dir == CORE_PLAYHEAD_DIRECTION_SHUFFLE;
}

/* FUNC+OFFSET/WINDOW scan the 4-value grid.  OFFSET stops at the largest
 * multiple of four below the pattern length.  WINDOW stops at the largest
 * multiple of four that fits in the pattern, so FULL (the pattern length)
 * is reachable only when the length itself is a multiple of four; otherwise
 * the last numeric window is the endpoint.  OFFSET has OFF (0) at the
 * bottom; WINDOW has no separate FULL endpoint beyond the grid. */
static int scan_jump(int cur, int step, int len, int window)
{
    int vals[36];
    int n = 0;
    int max = window ? len : len - 1;
    int i;
    int pos = -1;

    if (max < 0)
        max = 0;
    if (!window)
        vals[n++] = 0;
    for (i = 4; i <= max; i += 4)
        vals[n++] = i;
    if (n == 0)
        return window ? len : 0;

    if (window && cur == CORE_PLAYHEAD_WINDOW_FULL) {
        /* FULL is the pattern length.  Turning up keeps it; turning down
         * enters the grid at its top value. */
        if (step > 0)
            return len;
        cur = len;
    }

    for (i = 0; i < n; i++) {
        if (vals[i] == cur) {
            pos = i;
            break;
        }
    }
    if (pos < 0) {
        if (step > 0) {
            for (i = 0; i < n; i++) {
                if (vals[i] > cur) {
                    pos = i;
                    break;
                }
            }
            if (pos < 0)
                pos = n - 1;
        } else {
            for (i = n - 1; i >= 0; i--) {
                if (vals[i] < cur) {
                    pos = i;
                    break;
                }
            }
            if (pos < 0)
                pos = 0;
        }
        return vals[pos];
    }

    pos += step > 0 ? 1 : -1;
    if (pos < 0)
        pos = 0;
    if (pos >= n)
        pos = n - 1;
    return vals[pos];
}

static int func_jump_rate(int len)
{
    if (len <= 31)
        return 8;
    if (len <= 63)
        return 4;
    if (len <= 95)
        return 2;
    return 1;
}

static int func_jump_step(int delta, int rate, int key)
{
    if (s_jump_dir != delta || s_jump_rate != rate || s_jump_key != key) {
        s_jump_dir = (int8_t)delta;
        s_jump_acc = 0;
        s_jump_rate = (int8_t)rate;
        s_jump_key = (int8_t)key;
    }
    s_jump_acc = (int8_t)(s_jump_acc + delta);
    if (s_jump_acc >= rate) {
        s_jump_acc = 0;
        return 1;
    }
    if (s_jump_acc <= -rate) {
        s_jump_acc = 0;
        return -1;
    }
    return 0;
}

/* Write the displayed value. PoC: a held step's SWING lock previews in the
 * stock inverted-value box; all other parameters remain base values. */
static int param_text(void *pattern, int track, int param, char *buf, int size,
                      int *pct)
{
    int v = core_playhead_base_get(pattern, track, param);
    int steps[16];
    int n = held_steps(steps);
    int locked = 0;
    int len;
    int dir = preview_direction(pattern, track);
    char *p = buf;

    if (pct)
        *pct = 0;
    if (v == CORE_PLAYHEAD_NONE)
        v = 0;
    if (param == CORE_PLAYHEAD_PARAM_PARAM) {
        v = preview_param_value(pattern, track, param);
        if (n > 0 && seq_rec_armed() &&
            core_playhead_lock_get(pattern, track, steps[0], param) !=
                CORE_PLAYHEAD_NONE)
            locked = 1;
    } else if (n > 0 && seq_rec_armed() &&
               (param == CORE_PLAYHEAD_PARAM_DIRECTION ||
                param == CORE_PLAYHEAD_PARAM_DIV)) {
        int lv = core_playhead_lock_get(pattern, track, steps[0], param);

        if (lv != CORE_PLAYHEAD_NONE) {
            v = lv;
            locked = 1;
        }
    }
    {
        uintptr_t la = (uintptr_t)pattern + (uint32_t)track * TRACK_STRIDE + TRACK_LENGTH_OFF;
        len = ((int)rd8(la) << 8) | rd8(la + 1);
    }
    if (len < 1)
        len = 1;
    if (len > 128)
        len = 128;

    switch (param) {
    case CORE_PLAYHEAD_PARAM_DIRECTION:
        p = append_str(p, direction_names[v >= 0 && v <= 5 ? v : 0]);
        break;
    case CORE_PLAYHEAD_PARAM_OFFSET:
        if (v <= 0)
            p = append_str(p, "OFF");
        else
            p = append_int(p, v >= len ? len - 1 : v);
        break;
    case CORE_PLAYHEAD_PARAM_RESET:
        p = append_str(p, reset_names[v >= 0 && v <= 2 ? v : 0]);
        break;
    case CORE_PLAYHEAD_PARAM_DIV:
        p = append_str(p, div_names[v >= 0 && v <= CORE_PLAYHEAD_DIV_MAX
                                          ? v : CORE_PLAYHEAD_DIV_OFF]);
        break;
    case CORE_PLAYHEAD_PARAM_SWING:
        if (pct)
            *pct = 1;
        if (v <= 0)
            p = append_pct(p, 50);
        else
            p = append_pct(p, v + 50);
        break;
    case CORE_PLAYHEAD_PARAM_WINDOW:
        v = window_effective(v, len);
        if (v == 0)
            p = append_str(p, "FULL");
        else
            p = append_int(p, v);
        break;
    case CORE_PLAYHEAD_PARAM_STRIDE: {
        if (stride_ignored(dir)) {
            p = append_str(p, "OFF");
            break;
        }
        v = clamp_param(CORE_PLAYHEAD_PARAM_STRIDE, v, len, pattern, track);
        if (v <= CORE_PLAYHEAD_STRIDE_MIN)
            p = append_str(p, "OFF");
        else
            p = append_int(p, v);
        break;
    }
    case CORE_PLAYHEAD_PARAM_PARAM: {
        if (dir == CORE_PLAYHEAD_DIRECTION_BRN) {
            if (pct)
                *pct = 1;
            p = append_pct(p, v);
        } else if (v <= 0 && dir != CORE_PLAYHEAD_DIRECTION_SHUFFLE)
            p = append_str(p, "OFF");
        else
            p = append_int(p, v);
        break;
    }
    default:
        break;
    }
    *p = 0;
    (void)size;
    return locked;
}

static void draw_value(void *bmp, const void *font, int x, int y, const char *text, int inverted)
{
    unsigned flags = inverted ? 0x0Au : 0x02u;
    fw_textf(bmp, font, x, y, flags, "%s", text);
}

static void draw_label(void *bmp, int x, int y, const char *text)
{
    fw_textf(bmp, fw_font_narrow, x, y, 0x02u, "%s", text);
}

static void draw_page2(void *bmp)
{
    void *pattern = active_pattern();
    int track = current_track();
    uint32_t value_font[2];
    char buf[24];
    static const int x[4] = { 16, 48, 80, 112 };
    int i;
    int dir = CORE_PLAYHEAD_DIRECTION_FWD;

    if (track < 0)
        track = 0;
    if (pattern)
        dir = preview_direction(pattern, track);
    if (dir < 0 || dir > CORE_PLAYHEAD_DIRECTION_SHUFFLE)
        dir = CORE_PLAYHEAD_DIRECTION_FWD;
    CLEAR(bmp, 0, 1);
    FONTREF_INIT(value_font, VALUE_FONT);

    /* Stock title bar: title drawn white, then the bar XORed. The stock bar
     * cuts the four corner pixels, so the middle rows reach the screen edge
     * while the top and bottom rows start one pixel in. */
    fw_textf(bmp, fw_font, 64, 58, 0x02u, "ADVANCED SEQUENCER SETUP");
    fw_fillrect(bmp, 1, 57, 126, 63, -1);
    fw_fillrect(bmp, 0, 58, 0, 62, -1);
    fw_fillrect(bmp, 127, 58, 127, 62, -1);

    /* Track tab centred in the space between the title bar and the values:
     * header ends at 57, values start at 37, so the tab box sits at 44..50. */
    {
        int w = fw_textf(bmp, fw_font, 64, 45, 0x0Au, "TRK.%u", (unsigned)(track + 1));
        int left = 64 - w / 2;
        int right = 64 + (w - w / 2);

        /* The horizontal rail and its two descending end columns.  The rail
         * meets the tab box on both sides; drawing the right edge of the tab
         * first and the rail to the exact edge removes the old 1-pixel gap
         * that showed on TRK.1. */
        fw_fillrect(bmp, x[0], 42, x[0], 46, 1);
        fw_fillrect(bmp, x[3], 42, x[3], 46, 1);
        if (left > x[0])
            fw_fillrect(bmp, x[0] + 1, 47, left, 47, 1);
        if (right < x[3])
            fw_fillrect(bmp, right, 47, x[3] - 1, 47, 1);
    }

    for (i = 0; i < 8; i++) {
        int row = i / 4;
        int col = i % 4;
        int disp = row ? bottom_order[i - 4] : i;
        int yv = row ? 11 : 30;
        int yl = row ? 4 : 23;
        int pct = 0;
        int inv = pattern
                      ? param_text(pattern, track, disp, buf, sizeof(buf), &pct)
                      : 0;

        if (pattern)
            draw_value(bmp, value_font, x[col] + pct, yv, buf, inv);
        if (disp == CORE_PLAYHEAD_PARAM_PARAM)
            draw_label(bmp, x[col], yl, algo_name(dir));
        else
            draw_label(bmp, x[col], yl, param_names[disp]);
    }
}

/* ---- vtable entries ------------------------------------------------------ */

void core_setup_page_draw(void *page, void *bmp)
{
    int p2;

    if (!core_playhead_enabled) {
        PAGEDRAW(page, bmp);
        return;
    }
    if (page != s_page) {
        /* Keep the selected page: the draw, key and encoder hooks receive
         * differently adjusted page pointers, so a pointer change is not a
         * view recreation and must not reset page 2. */
        s_page = page;
    }
    p2 = page_sync(page);

    core_playhead_ui_debug[0]++;
    core_playhead_ui_debug[6] = (uint32_t)p2;
    if (!p2) {
        PAGEDRAW(page, bmp);
        return;
    }
    draw_page2(bmp);
}

static int any_held_lock(void)
{
    void *pattern = active_pattern();
    int track = current_track();
    int steps[16];
    int n;
    int i;
    int param;

    if (!pattern || track < 0 || !seq_rec_armed())
        return 0;
    n = held_steps(steps);
    for (i = 0; i < n; i++) {
        for (param = 0; param < CORE_PLAYHEAD_PARAMS; param++) {
            if (core_playhead_lock_get(pattern, track, steps[i], param) >= 0)
                return 1;
        }
    }
    return 0;
}

/* The stock marker row carries one parameter bit per step.  PLAY wins when
 * both PLAY and DIV are present; the page itself reads both locks. */
static void marker_refresh(void *pattern, int track, int step)
{
    if (core_playhead_lock_get(pattern, track, step,
                               CORE_PLAYHEAD_PARAM_DIRECTION) !=
        CORE_PLAYHEAD_NONE)
        poc_marker_set_param(track, step, CORE_PLAYHEAD_PARAM_DIRECTION);
    else if (core_playhead_lock_get(pattern, track, step,
                                    CORE_PLAYHEAD_PARAM_DIV) !=
             CORE_PLAYHEAD_NONE)
        poc_marker_set_param(track, step, CORE_PLAYHEAD_PARAM_DIV);
    else
        poc_marker_clear_param(track, step, CORE_PLAYHEAD_PARAM_DIRECTION);
}

static void poc_remove_param(int param)
{
    void *pattern = active_pattern();
    int track = current_track();
    int steps[16];
    int n;
    int i;

    if (!pattern || track < 0 || !seq_rec_armed() ||
        (param != CORE_PLAYHEAD_PARAM_DIRECTION &&
         param != CORE_PLAYHEAD_PARAM_PARAM &&
         param != CORE_PLAYHEAD_PARAM_DIV))
        return;
    n = held_steps(steps);
    for (i = 0; i < n; i++) {
        core_playhead_lock_clear(pattern, track, steps[i], param);
        marker_refresh(pattern, track, steps[i]);
    }
    invalidate();
}

static int send_stock_key(void *page, void *event, int key)
{
    uint32_t copy[6];
    int i;

    for (i = 0; i < 6; i++)
        copy[i] = ((volatile uint32_t *)event)[i];
    copy[3] = (uint32_t)key;
    return PAGEKEY(page, copy);
}

int core_setup_page_key(void *page, void *event)
{
    int p2;
    int code;
    int down;

    if (!core_playhead_enabled)
        return PAGEKEY(page, event);
    p2 = page_sync(page);
    /* A page change or close must not leave an edit only in live RAM. */
    poc_mram_sync();
    code = KEYCODE(event);
    down = KEYDOWN(event);

    core_playhead_ui_debug[1]++;
    core_playhead_ui_debug[4] = (uint32_t)code;
    core_playhead_ui_debug[5] = (uint32_t)down;
    core_playhead_ui_debug[6] = (uint32_t)p2;
    if (code == 17 && !down) {
        s_prob_acc = 0;
        s_prob_dir = 0;
        s_jump_acc = 0;
        s_jump_dir = 0;
        s_jump_rate = 0;
        s_jump_key = 0;
    }

    /* A pattern option key replaces the setup page directly. Drop the page
     * liveness here, otherwise PAGE orange and the key filter stay stuck. */
    if (code >= 1 && code <= 6) {
        s_page = 0;
        s_page_left = 1;
        return PAGEKEY(page, event);
    }

    /* UP/DOWN are the subpage keys in both modes. FUNC+UP/DOWN is
     * deliberately swallowed; length lives on LEFT/RIGHT. */
    if (code == KEY_UP || code == KEY_DOWN) {
        if (SHIFT(event))
            return 1;
        if (per_track()) {
            if (down && !s_page_key_down) {
                s_page2 = (uint8_t)(code == KEY_DOWN);
                s_enc_seen = 0;
                s_enc_push = 0;
                s_enc_push_moved = 0;
                s_no_reset_owned = 0;
                enc_reset_all();
                core_playhead_ui_debug[7]++;
                invalidate();
            }
        } else {
            s_page2 = 0;
        }
        s_page_key_down = (uint8_t)(down != 0);
        return 1;
    }

    /* Length: RIGHT steps up, LEFT steps down, with FUNC giving the stock
     * four-step gesture through the same stock handler. This works on both
     * setup pages and in PER PATTERN. On page 2 with grid record armed,
     * FUNC+LEFT/RIGHT keeps its stock grid meaning instead: move the trigs
     * of the current track. */
    if (code == KEY_LEFT || code == KEY_RIGHT) {
        if (down && p2 && grid_rec() && SHIFT(event)) {
            uintptr_t g = grid_view();
            void *pattern = active_pattern();
            int track = current_track();

            if (g && pattern && track >= 0) {
                int len = track_len(pattern, track);
                int i;

                GRIDKEY((void *)g, event);
                core_playhead_move_locks(pattern, track,
                                         code == KEY_LEFT ? -1 : 1, len);
                for (i = 0; i < len; i++)
                    marker_refresh(pattern, track, i);
                invalidate();
                return 1;
            }
        }
        return send_stock_key(page, event,
                              code == KEY_RIGHT ? KEY_UP : KEY_DOWN);
    }

    /* With grid record armed, PAGE belongs to the real grid view: its key
     * handler walks the pages and refreshes the page LEDs. */
    if (code == 0x16 && grid_rec()) {
        uintptr_t g = grid_view();

        if (g) {
            GRIDKEY((void *)g, event);
            invalidate();
            return 1;
        }
    }

    if (p2) {
        /* NO with a knob held resets that parameter's base value; the
         * Playhead lock stays untouched. A plain NO is the stock page exit. */
        if (code == 0x0C) {
            poc_mram_sync();
            if (s_no_reset_owned) {
                if (!down)
                    s_no_reset_owned = 0;
                return 1;
            }
            if (down && s_enc_push) {
                int id = s_enc_push;

                s_enc_push = 0;
                s_enc_push_moved = 0;
                s_no_reset_owned = 1;
                base_reset(encoder_param(id));
                return 1;
            }
            return PAGEKEY(page, event);
        }
        /* A knob press alone removes the held SWING lock; a turn keeps it. */
        if (code >= 0x29 && code <= 0x30) {
            int ep = code - 0x29;

            if (down) {
                s_enc_push = (uint8_t)(ep + 1);
                s_enc_push_moved = 0;
                enc_reset_param(encoder_param(ep + 1));
            } else if (s_enc_push == ep + 1) {
                s_enc_push = 0;
                if (!s_enc_push_moved)
                    poc_remove_param(encoder_param(ep + 1));
            }
            return 1;
        }
        if (code == 0x16 || code == 0x18)
            return PAGEKEY(page, event);
        /* Trig keys keep their stock routing; the page only refreshes its
         * preview when the hold changes. */
        if (code >= 25 && code <= 40) {
            int r = PAGEKEY(page, event);

            if (!down)
                poc_mram_sync();
            s_enc_seen = 0;
            s_enc_push_moved = 0;
            invalidate();
            return r;
        }
        return PAGEKEY(page, event);
    }
    return PAGEKEY(page, event);
}

int core_setup_page_led(void *page, uint32_t p2, uint32_t frame)
{
    int result;
    int active;

    if (!core_playhead_enabled)
        return PAGELED(page, p2, frame);
    active = page_sync(page);
    poc_lock_sync_trigs(current_track());
    /* Flush base, PARAM and lock edits made since the last frame into the
     * stock note-pool arena mirror, so a power cycle keeps them. */
    poc_mram_sync();

    /* Grid record: the real grid view owns the 16 steps, the p-lock markers
     * and the 8 pattern-page LEDs. The setup page writes only PAGE and the
     * two arrows here. */
    if (grid_rec()) {
        uintptr_t g = grid_view();

        if (g) {
            uintptr_t mgr;

            GRIDLED((void *)g, p2, frame);
            core_playhead_ui_debug[3]++;
            mgr = LEDMGR();
            if (mgr && in_ram(mgr)) {
                fw_led_set((void *)mgr, 15, 1,
                           (uint8_t)(active ? LED_WHITE : 1));
                fw_led_set((void *)mgr, 16, 1,
                           (uint8_t)(active ? 1 : LED_WHITE));
            }
            return 0;
        }
    }

    result = PAGELED(page, p2, frame);
    core_playhead_ui_debug[3]++;
    return result;
}

static int page_is_live(void)
{
    return s_page && !s_page_left && in_ram((uintptr_t)s_page);
}

/* PAGE stays orange while the setup page is live, even in REC. Outside the
 * page it turns red only while a trig with a Playhead lock is held. */
void core_setup_key_leds(void *mgr)
{
    int steps[16];
    int n;

    if (!mgr || !in_ram((uintptr_t)mgr))
        return;
    if (page_is_live()) {
        fw_led_set(mgr, LED_PAGE, 2, LED_ORANGE);
        return;
    }
    n = held_steps(steps);
    if (n > 0 && any_held_lock())
        fw_led_set(mgr, LED_PAGE, 2, LED_RED);
}

/* Six pattern option keys: while the setup page is live and REC is armed,
 * suppress the stock white/orange row. Red stock p-lock markers stay. */
void core_setup_pagekey_led(void *mgr, int logical, int layer, int value)
{
    if (page_is_live() && seq_rec_armed() && logical >= 20 && logical <= 25) {
        int steps[16];
        int n = held_steps(steps);
        int track = current_track();
        uint32_t sig = n ? held_signature(track, n, steps) : 0;
        uint8_t bit = (uint8_t)(1u << (logical - 20));

        if (sig != s_key_sig) {
            s_key_sig = sig;
            s_key_red = 0;
        }
        if (n == 0) {
            s_key_red = 0;
            if (value == LED_WHITE || value == LED_ORANGE)
                value = 1;
        } else if (value == LED_RED) {
            s_key_red |= bit;
        } else if (s_key_red & bit) {
            value = LED_RED;
        } else if (value == LED_WHITE || value == LED_ORANGE) {
            value = 1;
        }
    } else {
        s_key_red = 0;
        s_key_sig = 0;
    }
    fw_led_set(mgr, logical, layer, value);
}

static int route_length(const void *pattern, int track, int len)
{
    int dir = core_playhead_base_get(pattern, track,
                                     CORE_PLAYHEAD_PARAM_DIRECTION);
    int w = core_playhead_base_get(pattern, track, CORE_PLAYHEAD_PARAM_WINDOW);
    int a = core_playhead_base_get(pattern, track, CORE_PLAYHEAD_PARAM_PARAM);
    int span;

    if (w <= CORE_PLAYHEAD_WINDOW_FULL || w >= len)
        span = len;
    else if (w == 1)
        span = (len > 2) ? 2 : len;
    else
        span = w;
    if (span < 1)
        span = 1;
    if (dir == CORE_PLAYHEAD_DIRECTION_FWD ||
        dir == CORE_PLAYHEAD_DIRECTION_REV)
        return span + (a > 0 ? a : 0);
    if (dir == CORE_PLAYHEAD_DIRECTION_PEN)
        return (2 * span > 2 ? 2 * span - 2 : 1) +
               (a > 0 ? 2 * a : 0);
    return span;
}

static int stride_limit(const void *pattern, int track, int len)
{
    int n = route_length(pattern, track, len) - 2;

    if (n < CORE_PLAYHEAD_STRIDE_MIN)
        n = CORE_PLAYHEAD_STRIDE_MIN;
    if (n > CORE_PLAYHEAD_STRIDE_MAX)
        n = CORE_PLAYHEAD_STRIDE_MAX;
    return n;
}

static int clamp_param(int param, int value, int len,
                       const void *pattern, int track)
{
    if (len < 1)
        len = 1;
    if (param == CORE_PLAYHEAD_PARAM_PARAM) {
        int dir = core_playhead_base_get(pattern, track,
                                          CORE_PLAYHEAD_PARAM_DIRECTION);

        if (dir < 0 || dir > CORE_PLAYHEAD_DIRECTION_SHUFFLE)
            dir = CORE_PLAYHEAD_DIRECTION_FWD;
        if (value < algo_min(dir))
            value = algo_min(dir);
        if (value > algo_max(dir))
            value = algo_max(dir);
        if (dir == CORE_PLAYHEAD_DIRECTION_SHUFFLE) {
            if (value <= 1)
                value = 1;
            else if (value <= 2)
                value = 2;
            else
                value = 4;
        }
    } else if (param == CORE_PLAYHEAD_PARAM_SWING) {
        if (value < CORE_PLAYHEAD_SWING_OFF) value = CORE_PLAYHEAD_SWING_OFF;
        if (value > CORE_PLAYHEAD_SWING_MAX) value = CORE_PLAYHEAD_SWING_MAX;
    } else if (param == CORE_PLAYHEAD_PARAM_DIRECTION) {
        if (value < 0) value = 0;
        if (value > CORE_PLAYHEAD_DIRECTION_SHUFFLE)
            value = CORE_PLAYHEAD_DIRECTION_SHUFFLE;
    } else if (param == CORE_PLAYHEAD_PARAM_RESET) {
        if (value < 0) value = 0;
        if (value > 2) value = 2;
    } else if (param == CORE_PLAYHEAD_PARAM_DIV) {
        if (value < 0) value = 0;
        if (value > CORE_PLAYHEAD_DIV_MAX) value = CORE_PLAYHEAD_DIV_MAX;
    } else if (param == CORE_PLAYHEAD_PARAM_OFFSET) {
        if (value < 0) value = 0;
        if (value >= len) value = len - 1;
    } else if (param == CORE_PLAYHEAD_PARAM_WINDOW) {
        value = window_effective(value, len);
    } else if (param == CORE_PLAYHEAD_PARAM_STRIDE) {
        int hi = stride_limit(pattern, track, len);

        if (value < CORE_PLAYHEAD_STRIDE_MIN) value = CORE_PLAYHEAD_STRIDE_MIN;
        if (value > hi) value = hi;
    }
    return value;
}

static int param_next(int param, int cur, int step, int len,
                      const void *pattern, int track)
{
    if (param == CORE_PLAYHEAD_PARAM_DIV)
        return div_step(cur, step);
    if (param == CORE_PLAYHEAD_PARAM_WINDOW)
        return window_step(cur, step, len);
    if (param == CORE_PLAYHEAD_PARAM_PARAM) {
        int dir = core_playhead_base_get(pattern, track,
                                          CORE_PLAYHEAD_PARAM_DIRECTION);

        if (dir < 0 || dir > CORE_PLAYHEAD_DIRECTION_SHUFFLE)
            dir = CORE_PLAYHEAD_DIRECTION_FWD;
        return clamp_param(param, algo_step(dir, cur, step), len,
                           pattern, track);
    }
    return clamp_param(param,
                       clamp_param(param, cur, len, pattern, track) + step,
                       len, pattern, track);
}

static int param_rate(int param)
{
    switch (param) {
    case CORE_PLAYHEAD_PARAM_DIRECTION:
        return 9;
    case CORE_PLAYHEAD_PARAM_RESET:
    case CORE_PLAYHEAD_PARAM_DIV:
        return 6;
    case CORE_PLAYHEAD_PARAM_OFFSET:
    case CORE_PLAYHEAD_PARAM_WINDOW:
    case CORE_PLAYHEAD_PARAM_STRIDE:
        return 3;
    case CORE_PLAYHEAD_PARAM_PARAM:
        return 1;
    case CORE_PLAYHEAD_PARAM_SWING:
        return 2;
    default:
        return 1;
    }
}

static int param_rate_ctx(const void *pattern, int track, int param)
{
    if (param == CORE_PLAYHEAD_PARAM_PARAM) {
        int dir = core_playhead_base_get(pattern, track,
                                          CORE_PLAYHEAD_PARAM_DIRECTION);

        if (dir == CORE_PLAYHEAD_DIRECTION_RND)
            return 3;       /* MEM follows STRIDE */
        if (dir == CORE_PLAYHEAD_DIRECTION_BRN)
            return 1;       /* PROB keeps its fine rate */
        return 6;           /* WRAP, EDGE and BLOCK follow RESET */
    }
    return param_rate(param);
}

static void enc_reset_all(void)
{
    int i;

    for (i = 0; i < 8; i++) {
        s_enc_acc[i] = 0;
        s_enc_dir[i] = 0;
    }
    s_prob_acc = 0;
    s_prob_dir = 0;
    s_jump_acc = 0;
    s_jump_dir = 0;
    s_jump_rate = 0;
    s_jump_key = 0;
}

/* Convert one detent event into zero or more value steps. A direction
 * reversal acts at once, so a value parked at its limit starts moving on the
 * first click back instead of after a run of swallowed detents. */
static int enc_step(int param, int delta, int rate)
{
    int step = 0;

    if (rate < 1)
        rate = 1;
    if (s_enc_dir[param] == 0) {
        s_enc_dir[param] = (int8_t)delta;
    } else if (s_enc_dir[param] != delta) {
        s_enc_dir[param] = (int8_t)delta;
        s_enc_acc[param] = 0;
        return delta;
    }
    s_enc_acc[param] = (int8_t)(s_enc_acc[param] + delta);
    while (s_enc_acc[param] >= rate) {
        s_enc_acc[param] = (int8_t)(s_enc_acc[param] - rate);
        step++;
    }
    while (s_enc_acc[param] <= -rate) {
        s_enc_acc[param] = (int8_t)(s_enc_acc[param] + rate);
        step--;
    }
    return step;
}

static int param_default(int param)
{
    switch (param) {
    case CORE_PLAYHEAD_PARAM_DIRECTION: return CORE_PLAYHEAD_DIRECTION_FWD;
    case CORE_PLAYHEAD_PARAM_OFFSET: return 0;
    case CORE_PLAYHEAD_PARAM_WINDOW: return CORE_PLAYHEAD_WINDOW_FULL;
    case CORE_PLAYHEAD_PARAM_RESET: return CORE_PLAYHEAD_RESET_PTN_RST;
    case CORE_PLAYHEAD_PARAM_DIV: return CORE_PLAYHEAD_DIV_OFF;
    case CORE_PLAYHEAD_PARAM_SWING: return CORE_PLAYHEAD_SWING_OFF;
    case CORE_PLAYHEAD_PARAM_STRIDE: return CORE_PLAYHEAD_STRIDE_OFF;
    case CORE_PLAYHEAD_PARAM_PARAM: return 0;
    default: return 0;
    }
}

/* FUNC+encoder jumps to an end value. */
static int param_jump(int param, int dir, int len, int cur, int smax)
{
    if (dir > 0) {
        switch (param) {
        case CORE_PLAYHEAD_PARAM_DIRECTION: return CORE_PLAYHEAD_DIRECTION_SHUFFLE;
        case CORE_PLAYHEAD_PARAM_OFFSET: {
            int v = cur + 4;
            if (v < 0) v = 0;
            if (v >= len) v = len - 1;
            return v;
        }
        case CORE_PLAYHEAD_PARAM_WINDOW:
            return window_step(cur, 4, len);
        case CORE_PLAYHEAD_PARAM_RESET: return CORE_PLAYHEAD_RESET_FREE;
        case CORE_PLAYHEAD_PARAM_DIV: return CORE_PLAYHEAD_DIV_3;
        case CORE_PLAYHEAD_PARAM_SWING: return CORE_PLAYHEAD_SWING_MAX;
        case CORE_PLAYHEAD_PARAM_STRIDE: return smax;
        default: return cur;
        }
    }
    switch (param) {
    case CORE_PLAYHEAD_PARAM_DIRECTION: return CORE_PLAYHEAD_DIRECTION_FWD;
    case CORE_PLAYHEAD_PARAM_OFFSET: {
        int v = cur - 4;
        if (v < 0) v = 0;
        return v;
    }
    case CORE_PLAYHEAD_PARAM_WINDOW:
        return window_step(cur, -4, len);
    case CORE_PLAYHEAD_PARAM_RESET: return CORE_PLAYHEAD_RESET_PTN_RST;
    case CORE_PLAYHEAD_PARAM_DIV: return CORE_PLAYHEAD_DIV_OFF;
    case CORE_PLAYHEAD_PARAM_SWING: return CORE_PLAYHEAD_SWING_OFF;
    case CORE_PLAYHEAD_PARAM_STRIDE: return CORE_PLAYHEAD_STRIDE_OFF;
    default: return cur;
    }
}

static void enc_reset_param(int param)
{
    if (param >= 0 && param < 8) {
        s_enc_acc[param] = 0;
        s_enc_dir[param] = 0;
    }
}

static void base_reset(int param)
{
    void *pattern = active_pattern();
    int track = current_track();
    int def;

    if (!pattern || track < 0 || param < 0 || param >= 8)
        return;
    if (param == CORE_PLAYHEAD_PARAM_STRIDE) {
        int dir = core_playhead_base_get(pattern, track,
                                          CORE_PLAYHEAD_PARAM_DIRECTION);

        if (stride_ignored(dir))
            return;
    }
    if (param == CORE_PLAYHEAD_PARAM_PARAM) {
        int dir = core_playhead_base_get(pattern, track,
                                          CORE_PLAYHEAD_PARAM_DIRECTION);

        s_prob_acc = 0;
        s_prob_dir = 0;
        s_jump_acc = 0;
        s_jump_dir = 0;
        s_jump_rate = 0;
        s_jump_key = 0;

        if (dir < 0 || dir > CORE_PLAYHEAD_DIRECTION_SHUFFLE)
            dir = CORE_PLAYHEAD_DIRECTION_FWD;
        def = algo_default(dir);
    } else {
        def = param_default(param);
    }
    core_playhead_base_set(pattern, track, param, def);
    enc_reset_param(param);
    invalidate();
}

int core_setup_page_enc(void *page, void *event)
{
    int p2;
    void *pattern;
    int track;
    int len;
    int id;
    int param;
    int32_t delta;
    int step;
    int steps[16];
    int n;
    int i;

    if (!core_playhead_enabled)
        return PAGEENC(page, event);
    core_playhead_ui_debug[2]++;
    p2 = page_sync(page);
    core_playhead_ui_debug[4] = (uint32_t)(uintptr_t)page;
    core_playhead_ui_debug[5] = (uint32_t)(uintptr_t)s_page;
    core_playhead_ui_debug[6] = (uint32_t)p2;
    pattern = active_pattern();
    if (!p2)
        return PAGEENC(page, event);
    if (!pattern)
        return 1;
    track = current_track();
    if (track < 0)
        return 1;
    {
        uintptr_t la = (uintptr_t)pattern + (uint32_t)track * TRACK_STRIDE +
                       TRACK_LENGTH_OFF;

        len = ((int)rd8(la) << 8) | rd8(la + 1);
    }
    if (len < 1)
        len = 1;
    if (len > 128)
        len = 128;
    id = (int)rd32((uintptr_t)event + 0x0C);
    if (id < 1 || id > 8)
        return 1;
    param = encoder_param(id);
    delta = (int32_t)rd32((uintptr_t)event + 0x10);
    core_playhead_ui_debug[7] = ((uint32_t)id << 16) | ((uint32_t)delta & 0xFFFFu);
    if (!delta)
        return 1;
    /* One encoder event is one detent. Ignore the magnitude and the fast
     * flag; the per-parameter accumulator turns detents into value steps. */
    delta = (delta > 0) ? 1 : -1;
    if (s_enc_push == id)
        s_enc_push_moved = 1;
    if (!KEY_HELD(17)) {
        s_prob_acc = 0;
        s_prob_dir = 0;
        s_jump_acc = 0;
        s_jump_dir = 0;
        s_jump_rate = 0;
        s_jump_key = 0;
    }
    if (param == CORE_PLAYHEAD_PARAM_STRIDE) {
        int dir = core_playhead_base_get(pattern, track,
                                          CORE_PLAYHEAD_PARAM_DIRECTION);

        if (stride_ignored(dir))
            return 1;
    }

    n = (seq_rec_armed() &&
         (param == CORE_PLAYHEAD_PARAM_DIRECTION ||
          param == CORE_PLAYHEAD_PARAM_PARAM ||
          param == CORE_PLAYHEAD_PARAM_DIV))
            ? held_steps(steps)
            : 0;
    if (KEY_HELD(17)) {
        int cur;
        int target;

        cur = preview_param_value(pattern, track, param);
        if (cur == CORE_PLAYHEAD_NONE)
            cur = param_default(param);
        if (param == CORE_PLAYHEAD_PARAM_PARAM) {
            int dir = preview_direction(pattern, track);

            if (dir < 0 || dir > CORE_PLAYHEAD_DIRECTION_SHUFFLE)
                dir = CORE_PLAYHEAD_DIRECTION_FWD;
            if (dir == CORE_PLAYHEAD_DIRECTION_BRN) {
                /* Match BLOCK's normal encoder feel: six detents per
                 * position for FUNC+PROB. */
                if (s_prob_dir != delta) {
                    s_prob_dir = (int8_t)delta;
                    s_prob_acc = 0;
                }
                s_prob_acc = (int8_t)(s_prob_acc + delta);
                if (s_prob_acc >= 6) {
                    s_prob_acc = 0;
                    target = algo_clamp_value(dir, algo_jump(dir, cur, 1));
                } else if (s_prob_acc <= -6) {
                    s_prob_acc = 0;
                    target = algo_clamp_value(dir, algo_jump(dir, cur, -1));
                } else {
                    return 1;
                }
            } else {
                s_prob_acc = 0;
                s_prob_dir = 0;
                target = algo_clamp_value(dir, algo_jump(dir, cur, delta));
            }
        } else if (param == CORE_PLAYHEAD_PARAM_OFFSET ||
                   param == CORE_PLAYHEAD_PARAM_WINDOW) {
            step = func_jump_step(delta, func_jump_rate(len), param);
            if (!step)
                return 1;
            target = scan_jump(cur, step, len,
                               param == CORE_PLAYHEAD_PARAM_WINDOW);
        } else {
            target = param_jump(param, delta, len, cur,
                                stride_limit(pattern, track, len));
        }
        if (n > 0) {
            for (i = 0; i < n; i++) {
                if (param == CORE_PLAYHEAD_PARAM_PARAM) {
                    ensure_direction_lock(pattern, track, steps[i]);
                    core_playhead_lock_set(pattern, track, steps[i], param,
                                           target);
                    poc_marker_set_param(track, steps[i],
                                         CORE_PLAYHEAD_PARAM_DIRECTION);
                } else {
                    core_playhead_lock_set(pattern, track, steps[i], param,
                                           target);
                    if (param == CORE_PLAYHEAD_PARAM_DIV)
                        marker_refresh(pattern, track, steps[i]);
                    else
                        poc_marker_set_param(track, steps[i], param);
                }
            }
            s_enc_seen |= (uint8_t)(1u << param);
        } else {
            core_playhead_base_set(pattern, track, param, target);
        }
        enc_reset_param(param);
        invalidate();
        return 1;
    }
    if (n > 0) {
        /* First detent seeds the lock from the base; later detents move it.
         * PARAM is bundled with its direction: the lock always carries a
         * direction, and PARAM falls back to that direction's base value. */
        if (!(s_enc_seen & (uint8_t)(1u << param))) {
            s_enc_seen |= (uint8_t)(1u << param);
            for (i = 0; i < n; i++) {
                if (param == CORE_PLAYHEAD_PARAM_PARAM) {
                    ensure_direction_lock(pattern, track, steps[i]);
                    core_playhead_lock_set(
                        pattern, track, steps[i], param,
                        step_param_value(pattern, track, steps[i]));
                    poc_marker_set_param(track, steps[i],
                                         CORE_PLAYHEAD_PARAM_DIRECTION);
                } else if (param == CORE_PLAYHEAD_PARAM_DIV) {
                    int cur = core_playhead_lock_get(
                        pattern, track, steps[i], param);

                    if (cur == CORE_PLAYHEAD_NONE)
                        cur = core_playhead_base_get(pattern, track, param);
                    if (cur == CORE_PLAYHEAD_NONE)
                        continue;
                    core_playhead_lock_set(pattern, track, steps[i], param,
                                           cur);
                    marker_refresh(pattern, track, steps[i]);
                } else {
                    int cur = core_playhead_lock_get(
                        pattern, track, steps[i],
                        CORE_PLAYHEAD_PARAM_DIRECTION);

                    if (cur == CORE_PLAYHEAD_NONE)
                        cur = core_playhead_base_get(
                            pattern, track, CORE_PLAYHEAD_PARAM_DIRECTION);
                    if (cur == CORE_PLAYHEAD_NONE)
                        continue;
                    core_playhead_lock_set(
                        pattern, track, steps[i],
                        CORE_PLAYHEAD_PARAM_DIRECTION,
                        clamp_param(CORE_PLAYHEAD_PARAM_DIRECTION, cur, len,
                                    pattern, track));
                    poc_marker_set_param(track, steps[i],
                                         CORE_PLAYHEAD_PARAM_DIRECTION);
                }
            }
            invalidate();
            return 1;
        }
        {
            int rate = param_rate_ctx(pattern, track, param);

            if (param == CORE_PLAYHEAD_PARAM_PARAM) {
                int d = preview_direction(pattern, track);

                rate = (d == CORE_PLAYHEAD_DIRECTION_RND)
                           ? 3
                           : (d == CORE_PLAYHEAD_DIRECTION_BRN ? 1 : 6);
            }
            step = enc_step(param, delta, rate);
        }
        if (!step)
            return 1;
        for (i = 0; i < n; i++) {
            if (param == CORE_PLAYHEAD_PARAM_PARAM) {
                int d;
                int cur;
                int next;

                ensure_direction_lock(pattern, track, steps[i]);
                d = step_direction(pattern, track, steps[i]);
                cur = step_param_value(pattern, track, steps[i]);
                next = algo_clamp_value(d, algo_step(d, cur, step));
                core_playhead_lock_set(pattern, track, steps[i], param,
                                       next);
                poc_marker_set_param(track, steps[i],
                                     CORE_PLAYHEAD_PARAM_DIRECTION);
            } else if (param == CORE_PLAYHEAD_PARAM_DIV) {
                int cur = core_playhead_lock_get(
                    pattern, track, steps[i], param);
                int next;

                if (cur == CORE_PLAYHEAD_NONE)
                    cur = core_playhead_base_get(pattern, track, param);
                if (cur == CORE_PLAYHEAD_NONE)
                    continue;
                next = param_next(param, cur, step, len, pattern, track);
                core_playhead_lock_set(pattern, track, steps[i], param,
                                       next);
                marker_refresh(pattern, track, steps[i]);
            } else {
                int cur = core_playhead_lock_get(
                    pattern, track, steps[i], CORE_PLAYHEAD_PARAM_DIRECTION);
                int next;

                if (cur == CORE_PLAYHEAD_NONE)
                    cur = core_playhead_base_get(
                        pattern, track, CORE_PLAYHEAD_PARAM_DIRECTION);
                if (cur == CORE_PLAYHEAD_NONE)
                    continue;
                next = param_next(CORE_PLAYHEAD_PARAM_DIRECTION, cur, step,
                                  len, pattern, track);
                core_playhead_lock_set(pattern, track, steps[i],
                                       CORE_PLAYHEAD_PARAM_DIRECTION, next);
                poc_marker_set_param(track, steps[i],
                                     CORE_PLAYHEAD_PARAM_DIRECTION);
            }
        }
        invalidate();
        return 1;
    }

    step = enc_step(param, delta, param_rate_ctx(pattern, track, param));
    if (!step)
        return 1;
    {
        int cur = core_playhead_base_get(pattern, track, param);
        int next;

        if (cur == CORE_PLAYHEAD_NONE)
            return 1;
        next = param_next(param, cur, step, len, pattern, track);
        core_playhead_base_set(pattern, track, param, next);
        invalidate();
    }
    return 1;
}
