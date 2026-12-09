/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Advanced Sequencer: Playhead direction engine.
 *
 * The stock sequencer is the only clock.  The stock selects a track's current
 * step, advances it at that track's speed, starts/pauses/stops the transport
 * and queues the pattern-cycle boundary.  The engine only maps the stock step
 * to a Playhead step; it keeps no clock of its own and never writes the
 * pattern clock, start positions or click counters.
 *
 * A phase advances exactly when the track's stock step changes.  Start,
 * resume and the stock pattern boundary are observed from those stock steps
 * and from the stock's own boundary queue, so another track's speed cannot
 * move this track's phase or reset.
 *
 * DIRECTION is FWD, REV, PEN, BRN, RND or SHUFFLE.  OFFSET is the start of
 * the playback window and WINDOW is its length (0 = the whole track).  FWD
 * at OFFSET 0 is identical to the stock order; REV walks backwards; PEN is
 * the pendulum mode with EDGE hold; BRN is a probability-guided walk; RND
 * uses a bounded memory; SHUFFLE permutes blocks of the window.  The direction position is stored
 * per stock phase so the audio builder and the grid always agree.
 */
#include <stdint.h>

#include "mk2/core.h"
#include "mk2/seq-playhead.h"

#define PATTERN_MODE_OFF 0x1DB79u
#define TRACK_STRIDE 0x6A5u
#define TRACK_LENGTH_OFF 0x48Cu

#define TRANSPORT (*(volatile uint32_t *)0x43164F94u)
#define PATTERN_STEP (*(volatile uint16_t *)0x43164F98u)
#define PATTERN_STEP_B (*(volatile uint16_t *)0x43164F9Cu)
#define STEP_TICK (*(volatile uint8_t *)0x43164F9Au)
#define PREV_STEP ((volatile uint8_t *)0x43165000u)   /* sounding step */
#define STEP_TICKS ((volatile uint8_t *)0x43164FF0u)  /* elapsed ticks */
#define START_STEP (*(volatile uint16_t *)0x431650ECu)
#define START_TICK (*(volatile uint8_t *)0x431650EEu)
#define START_POS ((volatile uint8_t *)0x431650EFu)
#define START_POS_TICK ((volatile uint8_t *)0x431650FFu)
/* Live metronome beat/tick counters and the saved pair the stock play
 * restores.  A fresh start must restore 0/0 so the stock play queues its
 * on-time start click; otherwise the click grid resumes at the press-time
 * phase and every trig sits between clicks. */
#define CLICK_STEP_NOW (*(volatile uint8_t *)0x43165014u)
#define CLICK_TICK_NOW (*(volatile uint8_t *)0x43165015u)
#define CLICK_STEP_SAVED (*(volatile uint8_t *)0x4316510Fu)
#define CLICK_TICK_SAVED (*(volatile uint8_t *)0x43165110u)
/* The stock sets this long when it queues a pattern cycle boundary; the base
 * calls core_playhead_pattern_arm() from that exact write.  It stays set
 * through the boundary step's tick-0 builds and is cleared when the stock
 * processes the boundary. */
#define PATTERN_BOUNDARY (*(volatile uint32_t *)0x43165128u)
#define STOCK_PAUSE ((void (*)(void))0x400D7466u)
#define STOCK_PLAY ((void (*)(int))0x400D624Au)
#define STOCK_PREVIEW ((void (*)(int))0x400D7244u)

static uint32_t s_phase[16];
static uint8_t s_phase_valid[16];
static uint8_t s_resolved[16];
/* The physical step that is sounding now.  The builder is one step ahead,
 * so the grid must use the previous resolved step, not the step just built.
 * This cache follows the engine phase across a stock pattern reset, where the
 * stock native position can wrap before a FREE/PTN CHG playhead does. */
static uint8_t s_display_step[16];
static uint8_t s_display_valid[16];
/* The stock step that is phase 0 for each track.  The stock grid and the
 * pause expose the sounding stock step; (native - anchor) mod length is
 * therefore the sounding phase, independent of track speed, direction,
 * offset and length changes made while running. */
static uint8_t s_stock_first[16];
/* A reset build creates the event for the next boundary; its new anchor must
 * not change the phase of the step that is still sounding.  Apply it on the
 * following build, when the reset step itself is sounding. */
static uint8_t s_stock_first_pending[16];
static uint8_t s_stock_pending[16];
static uint8_t s_reset_pending[16];

/* Direction state.  FWD/REV/PEN are pure functions of the route index;
 * BRN/RND/SHUFFLE keep algorithm-specific history. */
static uint32_t s_seed0[16];
static uint32_t s_rng[16];
static uint32_t s_total[16];
/* A DIRECTION Playhead Lock latches after its step is built and holds until
 * STOP or the pattern RESET signal, as in the MD15 lock path. */
static uint8_t s_latch_on[16];
static uint8_t s_latch_dir[16];
static uint8_t s_latch_step[16];
/* A DIVIDE Playhead Lock is a second, independent latch.  It changes the
 * clock divider until another DIV lock plays or the base value takes over
 * on STOP, pattern RESET or pattern change. */
static uint8_t s_div_latch_on[16];
static uint8_t s_div_latch_step[16];
static uint8_t s_div_need[16];
/* The stock builder's return verdict is the event pointer.  It is zero when
 * a conditional trig or probability suppresses the step, so the latch must
 * wait for that verdict instead of latching on the builder entry. */
static int s_call_track;
static int s_call_step;
static uint8_t s_call_preview;
static uint8_t s_call_valid;
/* RND gets a fresh permutation on every Playhead reset and every RND cycle.
 * s_seed0 alone is not enough: a PTN RST reset zeroes s_total, so the old
 * hash would replay the first cycle with the same seed. */
static uint32_t s_rnd_serial[16];
static uint8_t s_dir_pos[16][CORE_PLAYHEAD_STEPS];
/* Direction-specific history. */
static int8_t s_brn_dir[16];
static uint8_t s_brn_started[16];
static uint8_t s_rnd_hist[16][8];
static uint8_t s_rnd_hist_n[16];
/* SHUFFLE keeps one permutation per current window cycle. */
static uint8_t s_shuffle_pos[16][CORE_PLAYHEAD_STEPS];
static uint8_t s_shuffle_span[16];
static uint8_t s_shuffle_block[16];
static uint16_t s_shuffle_cycle[16];
static uint8_t s_shuffle_order[CORE_PLAYHEAD_STEPS];
static uint8_t s_last_pos[16];
/* FWD/REV/PEN route index.  s_total stays the advance counter for SHUFFLE
 * cycles; s_route is rebased from the current position whenever the effective
 * direction, window or PARAM changes, so a direction lock reverses from the
 * step that carried it instead of reinterpreting the global phase. */
static uint32_t s_route[16];
static uint8_t s_route_valid[16];
static uint8_t s_route_dir[16];
static uint16_t s_route_span[16];
static uint8_t s_route_param[16];
static int8_t s_pen_leg[16];
static uint32_t s_seed_serial;
static uint16_t s_last_len[16];
static uint8_t s_preview_seen[16];
static uint16_t s_last_stock[16];
/* The stock pattern-cycle boundary is armed by core_playhead_pattern_arm()
 * from the stock's own queue write.  A PTN RST track applies it at its first
 * tick-0 build (the boundary step) or its first build after the stock clears
 * the queue flag.  This never counts builder calls, so another track's speed
 * cannot move the reset. */
static uint8_t s_boundary_armed;
static uint8_t s_boundary_passed;
static uint8_t s_boundary_done[16];

/* DIV divider accumulator in half-steps. */
static uint8_t s_div_acc[16];

/* Stock swing override, active only while the stock builder runs. */
static uint8_t s_swing_active;
static uint8_t s_swing_track;
static uint8_t s_swing_value;
static uint8_t *s_swing_pat;
static uint8_t s_swing_saved;

static void *s_pattern;
static uint8_t s_stopped;
static uint8_t s_rebuild_preview;
static uint8_t s_last_transport;

static uint8_t rd8(uintptr_t a)
{
    return *(volatile uint8_t *)a;
}

static uint16_t rd16be(uintptr_t a)
{
    return (uint16_t)(((uint16_t)rd8(a) << 8) | rd8(a + 1u));
}

static int per_track(const void *p)
{
    return p && rd8((uintptr_t)p + PATTERN_MODE_OFF) == 1u;
}

static int track_length(const void *p, int track)
{
    int len = (int)rd16be((uintptr_t)p + (uint32_t)track * TRACK_STRIDE +
                          TRACK_LENGTH_OFF);

    if (len < 1)
        len = 1;
    if (len > CORE_PLAYHEAD_STEPS)
        len = CORE_PLAYHEAD_STEPS;
    return len;
}

static int direction(const void *p, int track)
{
    int v;

    if (s_latch_on[track] &&
        s_latch_dir[track] <= CORE_PLAYHEAD_DIRECTION_SHUFFLE)
        return s_latch_dir[track];
    v = core_playhead_base_get(p, track, CORE_PLAYHEAD_PARAM_DIRECTION);
    if (v < CORE_PLAYHEAD_DIRECTION_FWD || v > CORE_PLAYHEAD_DIRECTION_SHUFFLE)
        return CORE_PLAYHEAD_DIRECTION_FWD;
    return v;
}

static int reset_mode(const void *p, int track)
{
    int v = core_playhead_base_get(p, track, CORE_PLAYHEAD_PARAM_RESET);

    if (v < CORE_PLAYHEAD_RESET_PTN_RST || v > CORE_PLAYHEAD_RESET_FREE)
        return CORE_PLAYHEAD_RESET_PTN_RST;
    return v;
}

/* The window is a contiguous run of steps starting at OFFSET.  FULL (0) means
 * the whole track; WINDOW=0 means the whole run. */
static int window_span(const void *p, int track)
{
    int len = track_length(p, track);
    int w = core_playhead_base_get(p, track, CORE_PLAYHEAD_PARAM_WINDOW);

    /* FULL/full-length, the old L value and any too-large value all mean the
     * whole track.  The smallest meaningful window is 2; 1 is a hold and is
     * not offered.  L=2 therefore has only FULL. */
    if (w <= CORE_PLAYHEAD_WINDOW_FULL || w >= len)
        return len;
    if (w == 1)
        return (len > 2) ? 2 : len;
    return w;
}

static int window_offset(const void *p, int track)
{
    int len = track_length(p, track);
    int off = core_playhead_base_get(p, track, CORE_PLAYHEAD_PARAM_OFFSET);

    if (off < 0)
        return 0;
    if (off >= len)
        return len - 1;
    return off;
}

static uint32_t mix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

static uint32_t rng_next(uint32_t *state)
{
    uint32_t x = *state;

    if (x == 0)
        x = 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static int algo_clamp(int dir, int v)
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

static int algo_value(const void *p, int track)
{
    int dir = direction(p, track);
    int v = CORE_PLAYHEAD_NONE;

    if (s_latch_on[track])
        v = core_playhead_lock_get(p, track, s_latch_step[track],
                                   CORE_PLAYHEAD_PARAM_PARAM);
    if (v == CORE_PLAYHEAD_NONE)
        v = core_playhead_algo_get(p, track, dir);
    if (v == CORE_PLAYHEAD_NONE)
        return 0;
    return algo_clamp(dir, v);
}

static int route_len_for(int dir, int span, int param)
{
    if (span < 1)
        span = 1;
    if (dir == CORE_PLAYHEAD_DIRECTION_FWD ||
        dir == CORE_PLAYHEAD_DIRECTION_REV)
        return span + (param > 0 ? param : 0);
    if (dir == CORE_PLAYHEAD_DIRECTION_PEN) {
        int n = 2 * span - 2;

        if (n < 1)
            n = 1;
        return n + (param > 0 ? 2 * param : 0);
    }
    return span;
}

static int route_stride(const void *p, int track, int n)
{
    int s = core_playhead_base_get(p, track, CORE_PLAYHEAD_PARAM_STRIDE);

    if (s < CORE_PLAYHEAD_STRIDE_MIN)
        s = CORE_PLAYHEAD_STRIDE_MIN;
    /* Leave at least one position between a stride jump and normal
     * playback: the longest useful stride is route_len - 2. */
    if (n > 1) {
        int hi = n - 2;

        if (hi < CORE_PLAYHEAD_STRIDE_MIN)
            hi = CORE_PLAYHEAD_STRIDE_MIN;
        if (s > hi)
            s = hi;
    }
    return s;
}

static int route_pos(const void *p, int track, int dir, int span,
                     uint32_t step)
{
    int param = algo_value(p, track);
    int n = route_len_for(dir, span, param);
    int s = route_stride(p, track, n);
    int q;

    if (span < 1)
        span = 1;
    if (n < 1)
        n = 1;
    q = (int)(((step % (uint32_t)n) * (uint32_t)s) % (uint32_t)n);
    if (dir == CORE_PLAYHEAD_DIRECTION_REV)
        return (q < span) ? (span - 1 - q) : (span - 1);
    if (dir == CORE_PLAYHEAD_DIRECTION_PEN) {
        if (span <= 1)
            return 0;
        if (param <= 0) {
            if (q < span)
                return q;
            return (2 * span - 2) - q;
        }
        if (q < span)
            return q;
        q -= span;
        if (q < param)
            return span - 1;
        q -= param;
        if (q < span - 1)
            return span - 2 - q;
        return 0;
    }
    /* FWD, including the extra start-position repeats of WRAP. */
    return (q < span) ? q : 0;
}

static void shuffle_make(int track, int span, uint32_t cycle, int block)
{
    uint32_t rng;
    int groups;
    int i;

    if (span < 1)
        span = 1;
    if (span > CORE_PLAYHEAD_STEPS)
        span = CORE_PLAYHEAD_STEPS;
    if (block != 2 && block != 4)
        block = 1;
    groups = (span + block - 1) / block;
    rng = mix32(s_seed0[track] ^ (0x9E3779B9u * (cycle + 1u)) ^
                0xD1B54A35u);
    if (rng == 0)
        rng = 0x6D2B79F5u;
    for (i = 0; i < groups; i++)
        s_shuffle_order[i] = (uint8_t)i;
    for (i = groups - 1; i > 0; i--) {
        int j = (int)(rng_next(&rng) % (uint32_t)(i + 1));
        uint8_t t = s_shuffle_order[i];

        s_shuffle_order[i] = s_shuffle_order[j];
        s_shuffle_order[j] = t;
    }
    {
        int out = 0;
        int g;

        for (g = 0; g < groups; g++) {
            int base = (int)s_shuffle_order[g] * block;
            int j;

            for (j = 0; j < block && base + j < span; j++)
                s_shuffle_pos[track][out++] = (uint8_t)(base + j);
        }
    }
    s_shuffle_span[track] = (uint8_t)span;
    s_shuffle_block[track] = (uint8_t)block;
    s_shuffle_cycle[track] = (uint16_t)cycle;
}

static int rnd_choose(const void *p, int track, int span)
{
    uint8_t eligible[CORE_PLAYHEAD_STEPS];
    int mem = algo_value(p, track);
    int hist = s_rnd_hist_n[track];
    int count = 0;
    int pos;

    if (span < 1)
        span = 1;
    if (mem < 0)
        mem = 0;
    if (mem > span - 1)
        mem = span - 1;
    if (hist > mem)
        hist = mem;
    for (pos = 0; pos < span; pos++) {
        int recent = 0;
        int h;

        for (h = 0; h < hist; h++) {
            if ((int)s_rnd_hist[track][h] == pos) {
                recent = 1;
                break;
            }
        }
        if (!recent)
            eligible[count++] = (uint8_t)pos;
    }
    if (count < 1)
        return 0;
    pos = (int)eligible[rng_next(&s_rng[track]) % (uint32_t)count];
    if (s_rnd_hist_n[track] < 8)
        s_rnd_hist_n[track]++;
    for (hist = s_rnd_hist_n[track] - 1; hist > 0; hist--)
        s_rnd_hist[track][hist] = s_rnd_hist[track][hist - 1];
    s_rnd_hist[track][0] = (uint8_t)pos;
    return pos;
}

static int brn_step(const void *p, int track, int span)
{
    int prob = algo_value(p, track);
    int distance = route_stride(p, track, span);
    uint32_t r = rng_next(&s_rng[track]);
    int dir;
    int pos;

    if (span < 1)
        span = 1;
    if (prob < 0)
        prob = 0;
    if (prob > 100)
        prob = 100;
    pos = (int)s_last_pos[track];
    if (pos < 0 || pos >= span)
        pos %= span;
    if (pos < 0)
        pos += span;
    if (!s_brn_started[track]) {
        dir = (r & 1u) ? 1 : -1;
        s_brn_started[track] = 1;
    } else {
        dir = ((int)(r % 100u) < prob) ? s_brn_dir[track]
                                       : -s_brn_dir[track];
        if (dir == 0)
            dir = (r & 1u) ? 1 : -1;
    }
    pos += dir * distance;
    if (pos < 0) {
        pos = -pos;
        dir = 1;
    } else if (pos >= span) {
        pos = 2 * (span - 1) - pos;
        dir = -1;
    }
    if (pos < 0)
        pos = 0;
    if (pos >= span)
        pos = span - 1;
    s_brn_dir[track] = (int8_t)dir;
    return pos;
}

static int start_pos(const void *p, int track)
{
    int dir = direction(p, track);
    int span = window_span(p, track);

    if (dir == CORE_PLAYHEAD_DIRECTION_RND)
        return rnd_choose(p, track, span);
    if (dir == CORE_PLAYHEAD_DIRECTION_SHUFFLE) {
        int block = algo_value(p, track);

        shuffle_make(track, span, 0, block);
        return (int)s_shuffle_pos[track][0];
    }
    if (dir == CORE_PLAYHEAD_DIRECTION_BRN)
        return 0;
    return route_pos(p, track, dir, span, 0);
}

static int pos_for_phase(const void *p, int track, uint32_t phase)
{
    int len = track_length(p, track);

    (void)p;
    return (int)s_dir_pos[track][phase % (uint32_t)len];
}

static int physical_from_pos(const void *p, int track, int pos)
{
    int len = track_length(p, track);
    int span = window_span(p, track);
    int off = window_offset(p, track);

    if (span < 1)
        span = 1;
    pos %= span;
    if (pos < 0)
        pos += span;
    pos += off;
    pos %= len;
    return pos;
}

/* Find the route index that produces POS in DIR.  The next advance then
 * continues from the current step instead of reinterpreting the phase.  The
 * search keeps the existing WRAP/EDGE/STRIDE route math intact. */
static int route_rebase(const void *p, int track, int dir, int span,
                        int pos, int leg)
{
    int param = algo_value(p, track);
    int n = route_len_for(dir, span, param);
    int fallback = -1;
    int i;

    if (span < 1)
        span = 1;
    if (pos < 0)
        pos = 0;
    if (pos >= span)
        pos = span - 1;
    if (n < 1)
        n = 1;
    for (i = 0; i < n; i++) {
        int here = route_pos(p, track, dir, span, (uint32_t)i);
        int next;

        if (here != pos)
            continue;
        next = route_pos(p, track, dir, span, (uint32_t)(i + 1));
        if (dir != CORE_PLAYHEAD_DIRECTION_PEN)
            return i;
        if (leg > 0) {
            if (next > pos || (pos == span - 1 && next <= pos))
                return i;
        } else {
            if (next < pos || (pos == 0 && next >= pos))
                return i;
        }
        if (fallback < 0)
            fallback = i;
    }
    return fallback < 0 ? 0 : fallback;
}

static int route_step(const void *p, int track, int dir, int span)
{
    int param = algo_value(p, track);
    int leg = s_pen_leg[track];
    int pos = (int)s_last_pos[track];

    if (!s_route_valid[track] || s_route_dir[track] != dir ||
        s_route_span[track] != (uint16_t)span ||
        s_route_param[track] != (uint8_t)param) {
        if (s_route_dir[track] == CORE_PLAYHEAD_DIRECTION_REV)
            leg = -1;
        else if (s_route_dir[track] == CORE_PLAYHEAD_DIRECTION_PEN)
            leg = s_pen_leg[track];
        else
            leg = 1;
        if (dir == CORE_PLAYHEAD_DIRECTION_PEN)
            s_pen_leg[track] = (int8_t)leg;
        s_route[track] =
            (uint32_t)route_rebase(p, track, dir, span, pos, leg);
        s_route_dir[track] = (uint8_t)dir;
        s_route_valid[track] = 1;
        s_route_span[track] = (uint16_t)span;
        s_route_param[track] = (uint8_t)param;
    }
    s_route[track]++;
    {
        int next = route_pos(p, track, dir, span, s_route[track]);

        if (dir == CORE_PLAYHEAD_DIRECTION_PEN) {
            if (next > pos)
                s_pen_leg[track] = 1;
            else if (next < pos)
                s_pen_leg[track] = -1;
        }
        return next;
    }
}

static void rnd_reseed(int track)
{
    uint32_t seed;

    s_rnd_serial[track]++;
    seed = mix32(core_playhead_base_seed ^
                 (0x9E3779B9u * (s_seed_serial + 1u)) ^
                 (0x85EBCA6Bu * ((uint32_t)track + 1u)) ^
                 (0x27D4EB2Fu * s_rnd_serial[track]));
    s_seed0[track] = seed ? seed : 0x6D2B79F5u;
    s_rng[track] = mix32(s_seed0[track] ^ 0xA5A5A5A5u);
    if (s_rng[track] == 0)
        s_rng[track] = 0x6D2B79F5u;
}

static int advance_pos(const void *p, int track, uint32_t phase)
{
    int dir = direction(p, track);
    int span = window_span(p, track);
    int len = track_length(p, track);
    int pos;

    if (dir == CORE_PLAYHEAD_DIRECTION_RND) {
        pos = rnd_choose(p, track, span);
    } else if (dir == CORE_PLAYHEAD_DIRECTION_BRN) {
        pos = brn_step(p, track, span);
    } else if (dir == CORE_PLAYHEAD_DIRECTION_SHUFFLE) {
        int block = algo_value(p, track);
        uint32_t cycle = (span > 0) ? s_total[track] / (uint32_t)span : 0u;

        if (span > 0 && (s_total[track] % (uint32_t)span == 0u ||
                         s_shuffle_span[track] != (uint8_t)span ||
                         s_shuffle_block[track] != (uint8_t)block ||
                         s_shuffle_cycle[track] != (uint16_t)cycle))
            shuffle_make(track, span, cycle, block);
        pos = (int)s_shuffle_pos[track][span > 0 ?
                                   s_total[track] % (uint32_t)span : 0u];
    } else {
        pos = route_step(p, track, dir, span);
    }
    s_last_pos[track] = (uint8_t)pos;
    s_dir_pos[track][phase % (uint32_t)len] = (uint8_t)pos;
    return pos;
}

/* DIV is a clock divider: the route advances only when the accumulator
 * reaches the selected number of half-steps.  An active DIV lock overrides
 * the base value until another DIV lock plays or the base takes over. */
static int effective_div(const void *p, int track)
{
    int div = CORE_PLAYHEAD_NONE;

    if (s_div_latch_on[track])
        div = core_playhead_lock_get(p, track, (int)s_div_latch_step[track],
                                     CORE_PLAYHEAD_PARAM_DIV);
    if (div == CORE_PLAYHEAD_NONE)
        div = core_playhead_base_get(p, track, CORE_PLAYHEAD_PARAM_DIV);
    if (div < 0 || div > CORE_PLAYHEAD_DIV_MAX)
        div = CORE_PLAYHEAD_DIV_OFF;
    return div;
}

/* A held stock step suppresses the builder and stores the held position so
 * the grid stays on it. */
static int live_event(const void *p, int track, uint32_t phase, int *pos)
{
    static const uint8_t units[CORE_PLAYHEAD_DIV_MAX + 1] = { 5, 4, 3, 2, 6 };
    int div = effective_div(p, track);
    int need;

    need = units[div];
    /* Keep the fractional /2.5 and /1.5 remainder while the divider is
     * unchanged; start a clean interval when the effective value changes. */
    if (s_div_need[track] != (uint8_t)need) {
        s_div_need[track] = (uint8_t)need;
        s_div_acc[track] = 0;
    }
    s_div_acc[track] = (uint8_t)(s_div_acc[track] + 2u);
    if (s_div_acc[track] >= need) {
        s_div_acc[track] = (uint8_t)(s_div_acc[track] - need);
        s_total[track]++;
        *pos = advance_pos(p, track, phase);
        return 1;
    }
    *pos = (int)s_last_pos[track];
    s_dir_pos[track][phase % CORE_PLAYHEAD_STEPS] = (uint8_t)*pos;
    return 0;
}

static void clear_track(int track)
{
    int i;

    s_phase[track] = 0;
    s_phase_valid[track] = 0;
    s_resolved[track] = 0;
    s_stock_first[track] = 0;
    s_stock_first_pending[track] = 0;
    s_stock_pending[track] = 0;
    s_reset_pending[track] = 0;
    s_preview_seen[track] = 0;
    s_last_stock[track] = 0;
    s_total[track] = 0;
    s_last_pos[track] = 0;
    s_last_len[track] = 0;
    s_div_acc[track] = 0;
    s_div_need[track] = 0;
    s_route[track] = 0;
    s_route_valid[track] = 0;
    s_route_dir[track] = CORE_PLAYHEAD_DIRECTION_FWD;
    s_route_span[track] = 0;
    s_route_param[track] = 0;
    s_pen_leg[track] = 1;
    s_boundary_done[track] = 0;
    s_display_step[track] = 0;
    s_display_valid[track] = 0;
    s_brn_dir[track] = 0;
    s_brn_started[track] = 0;
    s_rnd_hist_n[track] = 0;
    s_latch_on[track] = 0;
    s_latch_dir[track] = CORE_PLAYHEAD_DIRECTION_FWD;
    s_latch_step[track] = 0;
    s_div_latch_on[track] = 0;
    s_div_latch_step[track] = 0;
    s_shuffle_span[track] = 0;
    s_shuffle_block[track] = 0;
    s_shuffle_cycle[track] = 0;
    for (i = 0; i < CORE_PLAYHEAD_STEPS; i++)
        s_dir_pos[track][i] = 0;
    s_rnd_serial[track] = 0;
    rnd_reseed(track);
}

static void clear_all(void)
{
    int track;

    s_seed_serial++;
    for (track = 0; track < CORE_PLAYHEAD_TRACKS; track++)
        clear_track(track);
    s_boundary_armed = 0;
    s_boundary_passed = 0;
    s_pattern = 0;
}

void core_playhead_stop(void)
{
    /* Arm a reset, but not after a preview has already built the stop/start
     * phase.  The key hook can run after the stock preview. */
    if (!s_preview_seen[0])
        s_stopped = 1;
}

void core_playhead_play(void)
{
    /* The key hook may run after the stock key handler.  It must not clear
     * the phase; core_playhead_start_call handles a fresh start. */
}

static int start_for_track(const void *p, int track);

/* Call-site wrapper for the stock PLAY/resume function.  On a fresh start
 * (transport 0) use the stock pause/play pair: pause builds the preview
 * event set for the direction start, play reschedules it at the first tick
 * and starts the live sequence at the following step.  A resume from pause
 * (transport 2) goes straight to the stock play. */
void core_playhead_start_call(int param)
{
    void *p = core_playhead_active_pattern();
    int active = core_playhead_enabled && core_playhead_engine_on &&
                 p && per_track(p);
    int fresh = active && (TRANSPORT == 0);
    int sel_first = 0;
    int track;

    if (!active || !fresh) {
        STOCK_PLAY(param);
        return;
    }

    clear_all();
    s_stopped = 0;
    sel_first = start_for_track(p, 0);
    PATTERN_STEP = (uint16_t)sel_first;
    PATTERN_STEP_B = (uint16_t)sel_first;
    START_STEP = (uint16_t)sel_first;
    STEP_TICK = 0;
    START_TICK = 0;
    /* The pause copies the live click counters into the saved pair.  Zero
     * them first, then force the saved pair again after the preview, so the
     * stock play queues its start click at the start time and anchors the
     * click grid at step 0. */
    CLICK_STEP_NOW = 0;
    CLICK_TICK_NOW = 0;

    STOCK_PAUSE();
    s_rebuild_preview = 1;
    STOCK_PREVIEW(-1);
    s_rebuild_preview = 0;
    /* The stock pause builds the preview position from the global pattern
     * tick, which is not a step boundary for a track whose speed differs.
     * Put every FWD/REV track on its own direction start, tick 0, so the
     * stock play schedules the preview event at the start time and the
     * first live build at the first real boundary. */
    for (track = 0; track < CORE_PLAYHEAD_TRACKS; track++) {
        int first = start_for_track(p, track);

        START_POS[track] = (uint8_t)first;
        START_POS_TICK[track] = 0;
        s_stock_first[track] = (uint8_t)first;
        s_stock_pending[track] = 0;
        s_last_len[track] = (uint16_t)track_length(p, track);
    }
    CLICK_STEP_SAVED = 0;
    CLICK_TICK_SAVED = 0;
    STOCK_PLAY(param);
    s_last_transport = 1;
    s_stopped = 0;
}

void core_playhead_transport_tick(void)
{
    /* TRANSPORT is read directly where it is needed; the module hook only
     * keeps the engine and storage enabled. */
}

/* Called from the stock write that queues a pattern cycle boundary.  This is
 * the stock's own reset signal; the engine does not infer or count pattern
 * steps.  The boundary stays armed until every PTN RST track has applied it
 * at its next build. */
void core_playhead_pattern_arm(void)
{
    void *p = core_playhead_active_pattern();
    int track;

    if (!p || !per_track(p))
        return;
    s_boundary_armed = 1;
    s_boundary_passed = 0;
    for (track = 0; track < CORE_PLAYHEAD_TRACKS; track++)
        s_boundary_done[track] = 0;
}

void core_playhead_gc_locks(void)
{
    /* Direction locks are not part of this stage. */
}

/* The stock swing getter (0x400d6014) is replaced by this function.  It
 * returns the per-track override while the stock builder is running and the
 * original stock value otherwise. */
int core_playhead_stock_swing_getter(void)
{
    if (s_swing_active && s_swing_track < CORE_PLAYHEAD_TRACKS &&
        s_swing_value > 0)
        return (int)s_swing_value;
    if (*(volatile uintptr_t *)0x4316513Cu == 0x402A1BF8u) {
        uintptr_t pattern = *(volatile uintptr_t *)0x4316501Cu;

        if (!pattern)
            return 0;
        return (int)*(volatile int8_t *)(pattern + 0x1DB78u);
    }
    {
        int (*first)(void) = (int (*)(void))0x40138E64u;
        int (*second)(void) = (int (*)(void))0x40138E78u;
        int a = first();
        int b;

        if (!a)
            return 0;
        b = second();
        return (int)*(volatile int8_t *)((uintptr_t)a + 0x33u +
                                         (uint32_t)b * 0x25u);
    }
}

void core_playhead_swing_end(void)
{
    s_swing_active = 0;
}

void core_playhead_swing_restore(void)
{
    if (s_swing_pat) {
        *s_swing_pat = s_swing_saved;
        s_swing_pat = 0;
    }
}

static int start_for_track(const void *p, int track)
{
    return physical_from_pos(p, track, start_pos(p, track));
}

/* The stock builder supplies the track's current stock step.  A phase is
 * advanced exactly when that step changes.  The first call after a stop is
 * phase 0, so the stock's own first build becomes the direction start. */
int core_playhead_builder_step(int track, int stock_step, uint32_t caller)
{
    void *p;
    int len;
    int phase;
    int pos;
    int step;
    int changed;
    int preview;
    int pause_preview;
    int pause_tick;
    int suppressed;
    int start_built;
    uint8_t valid_before;

    s_swing_active = 0;
    suppressed = 0;
    start_built = 0;
    s_call_valid = 0;
    s_call_track = track;
    s_call_step = stock_step;
    s_call_preview = 0;
    if (!core_playhead_enabled || !core_playhead_engine_on)
        return -2;
    if (track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        stock_step < 0 || stock_step >= CORE_PLAYHEAD_STEPS)
        return -2;
    p = core_playhead_active_pattern();
    if (!p || !per_track(p))
        return -2;
    /* Dropping the source lock releases its latch immediately. */
    if (s_latch_on[track] &&
        core_playhead_lock_get(p, track, (int)s_latch_step[track],
                               CORE_PLAYHEAD_PARAM_DIRECTION) ==
            CORE_PLAYHEAD_NONE)
        s_latch_on[track] = 0;
    if (s_div_latch_on[track] &&
        core_playhead_lock_get(p, track, (int)s_div_latch_step[track],
                               CORE_PLAYHEAD_PARAM_DIV) ==
            CORE_PLAYHEAD_NONE)
        s_div_latch_on[track] = 0;
    /* The stock audio/MIDI builder has exactly two callers: the preview
     * builder FUN_400d7244 and the live step handler FUN_400d7b92.  The
     * return address distinguishes them exactly.  Transport state does not:
     * a page, speed or pattern operation can run a preview build while the
     * transport is playing, and counting that as a live step was what made
     * speed changes drift. */
    preview = caller >= 0x400D7244u && caller < 0x400D7466u;
    s_call_preview = (uint8_t)preview;
    {
        uint8_t tr = (uint8_t)TRANSPORT;

        if (tr == 1 && s_last_transport == 0) {
            /* A full stop returned the stock transport to 0; the next play is
             * a fresh sequence.  Pause is 2, so a resume keeps the phase. */
            clear_all();
            s_stopped = 0;
        }
        s_last_transport = tr;
    }
    if (s_stopped) {
        clear_all();
        s_stopped = 0;
    }

    valid_before = s_phase_valid[track];
    /* A reset's new anchor applies when the reset step is sounding, i.e. on
     * the first live build after the reset build.  A preview before that
     * still belongs to the step before the reset. */
    if (!preview && s_stock_pending[track]) {
        s_stock_first[track] = s_stock_first_pending[track];
        s_stock_pending[track] = 0;
    }
    pause_preview = preview && valid_before && !s_rebuild_preview &&
                    TRANSPORT == 2;
    /* A preview while playing (page, speed or pattern operation) must not
     * advance the live phase.  Leave the live sequence alone; the next live
     * build rebuilds the event. */
    if (preview && valid_before && !s_rebuild_preview && !pause_preview)
        return -1;

    if (p != s_pattern) {
        int t;
        for (t = 0; t < CORE_PLAYHEAD_TRACKS; t++) {
            s_latch_on[t] = 0;
            s_div_latch_on[t] = 0;
            s_div_acc[t] = 0;
            s_div_need[t] = 0;
            if (reset_mode(p, t) == CORE_PLAYHEAD_RESET_PTN_CHG)
                s_reset_pending[t] = 1;
        }
        s_pattern = p;
    }

    /* The stock's pattern-boundary flag is the reset signal.  The arm hook
     * runs where the stock queues it.  A track with PTN RST applies it on its
     * first build at global tick 0 (the boundary step) or on its first build
     * after the stock clears the flag.  Nothing here counts steps or builder
     * calls, so another track's speed cannot move or duplicate the reset. */
    if (!preview && !pause_preview && !s_rebuild_preview) {
        if (s_boundary_armed && !s_boundary_passed && !PATTERN_BOUNDARY)
            s_boundary_passed = 1;
        if (reset_mode(p, track) == CORE_PLAYHEAD_RESET_PTN_RST &&
            s_boundary_armed && !s_boundary_done[track] &&
            (STEP_TICK == 0 || s_boundary_passed)) {
            s_reset_pending[track] = 1;
            s_boundary_done[track] = 1;
            s_latch_on[track] = 0;
            s_div_latch_on[track] = 0;
        }
    }

    changed = !s_phase_valid[track] || stock_step != s_last_stock[track];

    len = track_length(p, track);
    /* A length change invalidates the stored stock-step anchor.  The phase
     * itself is preserved: s_phase is the phase the engine will advance
     * from (after a pause preview it already names the resume step), so
     * map that same phase onto the sounding stock step in the new length. */
    if (s_last_len[track] != len) {
        int sounding = (int)(s_phase[track] % (uint32_t)len);
        int prev = (int)PREV_STEP[track] % len;
        int anchor = (prev - sounding) % len;

        if (anchor < 0)
            anchor += len;
        s_stock_first[track] = (uint8_t)anchor;
        s_phase[track] = (uint32_t)sounding;
        s_last_len[track] = (uint16_t)len;
    }
    /* A pattern boundary can arm after the last stock step already built
     * the route start for the boundary step.  The reset below must then
     * resolve the following step, not the start a second time, or REV holds
     * the start step across the boundary.  The phase can be 0 on the first
     * cycle or len-1 after an earlier boundary; the built position is the
     * anchor, not the phase value. */
    if (!preview && s_reset_pending[track] && s_phase_valid[track] &&
        s_last_stock[track] == (uint16_t)(len - 1) &&
        (int)s_last_pos[track] == start_pos(p, track))
        start_built = 1;
    pause_tick = 0;
    if (preview) {
        if (pause_preview) {
            /* The stock pause's preview builder has just written
             * START_POS/START_POS_TICK from the global pattern position,
             * which is not the track's position when its speed differs.
             * Use the stock's own per-track state instead: PREV_STEP is
             * the sounding step, STEP_TICKS the elapsed ticks in it.
             * Rebuild the start position so the stock play resumes at the
             * track's next boundary with the correct step and time. */
            int anchor;
            int cur;

            pause_tick = (int)STEP_TICKS[track];
            anchor = s_stock_first[track];
            if (pause_tick != 0 && s_stock_pending[track])
                anchor = s_stock_first_pending[track];
            cur = ((int)PREV_STEP[track] - anchor) % len;
            if (cur < 0)
                cur += len;
            if (s_reset_pending[track]) {
                /* A reset is already in flight; do not undo it with the
                 * previous phase.  The stock preview position is kept. */
                phase = 0;
                pos = start_pos(p, track);
                s_div_acc[track] = 0;
            } else if (pause_tick == 0) {
                phase = cur;
                START_POS[track] = PREV_STEP[track];
                START_POS_TICK[track] = 0;
                pos = pos_for_phase(p, track, (uint32_t)phase);
            } else {
                phase = (cur + 1) % len;
                START_POS[track] =
                    (uint8_t)(((uint32_t)PREV_STEP[track] + 1u) %
                              (uint32_t)len);
                START_POS_TICK[track] = (uint8_t)pause_tick;
                pos = pos_for_phase(p, track, (uint32_t)phase);
            }
            s_last_pos[track] = (uint8_t)pos;
            s_route_valid[track] = 0;
            s_route_dir[track] = (uint8_t)direction(p, track);
        } else {
            phase = 0;
            pos = start_pos(p, track);
            s_total[track] = 0;
            s_div_acc[track] = 0;
            s_last_pos[track] = (uint8_t)pos;
            s_route_valid[track] = 0;
            s_route_dir[track] = (uint8_t)direction(p, track);
            s_dir_pos[track][0] = (uint8_t)pos;
        }
        s_preview_seen[track] = 1;
        s_reset_pending[track] = 0;
    } else if (s_preview_seen[track]) {
        /* The preview was the first beat; the first live build is the
         * following step even when the stock step value repeats. */
        s_preview_seen[track] = 0;
        s_reset_pending[track] = 0;
        phase = (int)((s_phase[track] + 1u) % (uint32_t)len);
        if (!live_event(p, track, (uint32_t)phase, &pos))
            suppressed = 1;
    } else if (!s_phase_valid[track] || s_reset_pending[track]) {
        if (s_reset_pending[track]) {
            s_latch_on[track] = 0;
            s_div_latch_on[track] = 0;
            rnd_reseed(track);
            s_brn_started[track] = 0;
            s_brn_dir[track] = 0;
            s_rnd_hist_n[track] = 0;
            s_shuffle_span[track] = 0;
            s_shuffle_block[track] = 0;
            s_shuffle_cycle[track] = 0;
        }
        phase = 0;
        pos = start_pos(p, track);
        s_total[track] = 0;
        s_div_acc[track] = 0;
        s_last_pos[track] = (uint8_t)pos;
        s_route_valid[track] = 0;
        s_route_dir[track] = (uint8_t)direction(p, track);
        s_dir_pos[track][0] = (uint8_t)pos;
        s_stock_first_pending[track] = (uint8_t)stock_step;
        s_stock_pending[track] = 1;
        if (start_built) {
            /* The start is already the resolved event for the boundary
             * step; resolve the following step for the next stock step. */
            if (!live_event(p, track, 0, &pos))
                suppressed = 1;
        }
    } else if (changed) {
        phase = (int)((s_phase[track] + 1u) % (uint32_t)len);
        if (!live_event(p, track, (uint32_t)phase, &pos))
            suppressed = 1;
    } else {
        phase = (int)s_phase[track];
        pos = pos_for_phase(p, track, (uint32_t)phase);
    }

    s_reset_pending[track] = 0;
    s_phase[track] = (uint32_t)phase;
    s_phase_valid[track] = 1;
    s_last_stock[track] = (uint16_t)stock_step;
    if (suppressed) {
        s_resolved[track] = 0xFFu;
        return -1;
    }
    step = physical_from_pos(p, track, pos);
    s_resolved[track] = (step < 0) ? 0xFFu : (uint8_t)step;
    /* The live builder builds the step that starts at this stock boundary.
     * It is the sounding step for the grid now; a suppressed DIV build
     * returned above and keeps the held step.  The preview is also the
     * sounding step. */
    s_display_step[track] = (uint8_t)((step < 0) ? 0 : step);
    s_display_valid[track] = 1;
    if (!preview && s_resolved[track] < 0x80u)
        s_call_valid = 1;
    if (s_resolved[track] < 0x80u) {
        int sw = core_playhead_base_get(p, track,
                                        CORE_PLAYHEAD_PARAM_SWING);

        if (sw > 0 && sw <= CORE_PLAYHEAD_SWING_MAX) {
            uint8_t *sp = (uint8_t *)p + 0x1DB78u;

            if (s_swing_pat)
                core_playhead_swing_restore();
            s_swing_pat = sp;
            s_swing_saved = *sp;
            *sp = (uint8_t)sw;
        }
    }
    return (int)s_resolved[track];
}

/* The stock builder's return value: nonzero when it produced an event.
 * Conditional trigs and probability can leave it zero even though the step
 * was built, so a DIRECTION lock may only latch after this verdict. */
void core_playhead_builder_return_verdict(int verdict)
{
    int track = s_call_track;
    int step;
    void *p;
    int lk;
    int dv;

    if (!s_call_valid || s_call_preview || !verdict) {
        s_call_valid = 0;
        return;
    }
    step = (int)s_resolved[track];
    s_call_valid = 0;
    if (!core_playhead_enabled || !core_playhead_engine_on)
        return;
    if (track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        step < 0 || step >= CORE_PLAYHEAD_STEPS)
        return;
    p = core_playhead_active_pattern();
    if (!p || !per_track(p))
        return;
    lk = core_playhead_lock_get(p, track, step,
                                CORE_PLAYHEAD_PARAM_DIRECTION);
    if (lk >= CORE_PLAYHEAD_DIRECTION_FWD &&
        lk <= CORE_PLAYHEAD_DIRECTION_SHUFFLE) {
        s_latch_on[track] = 1;
        s_latch_dir[track] = (uint8_t)lk;
        s_latch_step[track] = (uint8_t)step;
    }
    dv = core_playhead_lock_get(p, track, step, CORE_PLAYHEAD_PARAM_DIV);
    if (dv >= 0 && dv <= CORE_PLAYHEAD_DIV_MAX) {
        s_div_latch_on[track] = 1;
        s_div_latch_step[track] = (uint8_t)step;
    }
}

/* Replacement for the stock display-step source FUN_400d67fe.  That leaf is
 * called only by FUN_400f561c, which copies the result into the stock grid's
 * per-track display cache.  Feeding it the engine's sounding step makes the
 * stock grid's own page/LED logic follow the Playhead without touching the
 * stock step, clock or audio path. */
int core_playhead_grid_step(int track)
{
    void *p = core_playhead_active_pattern();

    if (core_playhead_enabled && core_playhead_engine_on &&
        p && per_track(p) &&
        track >= 0 && track < CORE_PLAYHEAD_TRACKS &&
        s_display_valid[track])
        return (int)s_display_step[track];
    if (track >= 0 && track < CORE_PLAYHEAD_TRACKS)
        return (int)PREV_STEP[track];
    return (int)PATTERN_STEP_B;
}

/* The physical step that is sounding now, cached from the engine's build
 * sequence.  Unlike the native stock step it survives a stock pattern reset
 * for FREE/PTN CHG Playheads. */
int core_playhead_display_step(int track)
{
    void *p;

    if (!core_playhead_enabled || !core_playhead_engine_on)
        return -1;
    p = core_playhead_active_pattern();
    if (!p || !per_track(p))
        return -1;
    if (track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        !s_display_valid[track])
        return -1;
    return (int)s_display_step[track];
}

/* The stock grid's native step is PREV_STEP, the step that is sounding now.
 * Its phase is the number of stock steps since the phase-0 anchor, so this
 * works at any track speed and follows direction, offset, length and speed
 * changes without a cached display phase. */
int core_playhead_display_step_at(int track, int native)
{
    void *p;
    int len;
    int phase;

    if (!core_playhead_enabled || !core_playhead_engine_on)
        return -1;
    if (track < 0 || track >= CORE_PLAYHEAD_TRACKS || !s_phase_valid[track])
        return -1;
    p = core_playhead_active_pattern();
    if (!p || !per_track(p))
        return -1;
    len = track_length(p, track);
    if (s_last_len[track] != len && s_last_len[track] > 0) {
        /* The builder has not re-anchored yet.  The old anchor and old
         * length are still consistent with the native step, so derive the
         * sounding phase from them and fold it into the new length.  This
         * keeps the LED on the sounding step even before the next build. */
        int old_len = (int)s_last_len[track];

        phase = ((native & 0x7F) - (int)s_stock_first[track]) % old_len;
        if (phase < 0)
            phase += old_len;
        phase %= len;
    } else {
        phase = ((native & 0x7F) - (int)s_stock_first[track]) % len;
        if (phase < 0)
            phase += len;
    }
    return physical_from_pos(p, track,
                             pos_for_phase(p, track, (uint32_t)phase));
}
