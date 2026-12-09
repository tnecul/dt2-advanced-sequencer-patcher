/* SPDX-License-Identifier: GPL-2.0-or-later */
/* PoC: one Playhead parameter on the stock P-lock row pool.
 *
 * Runtime 69 is the marker row, runtime 70 is the SWING value row. Storage
 * IDs 77/78 are the reserved IDs the stock loader/saver see. The stock apply
 * hook clears the runtime map entries before the stock voice builder runs, so
 * these rows never reach a stock parameter. */
#include <stdint.h>

#include "mk2/seq-playhead.h"

#define ACTIVE_PATTERN (*(void **)0x4316501Cu)

#define ROWS_OFF 0x17E50u
#define MAP_OFF 0x50A0u
#define CNT_OFF 0x5510u
#define ROW_BYTES 0x102u
#define ROW_MAX 80u
#define MAP_STRIDE 0x47u
#define CNT_STRIDE 0x80u

#define TRACK_STRIDE 0x6A5u
#define TRACK_LEN_OFF 0x48Cu

#define POC_MARKER 69u
#define POC_VALUE 70u
#define POC_ID_MARKER 77u
#define POC_ID_VALUE 78u
#define POC_NONE (-1000)

#define RAM_LO 0x40000000u
#define RAM_HI 0x48000000u

/* The stock note-pool mirror: live project + 0x6A6C -> arena + 0x4D14.
 * The Playhead block at +0xF9C0 lies inside that 48 KiB copy. */
#define STOCK_MIRROR_SYNC ((void (*)(void *, uint32_t))0x401A3FE0u)
#define STOCK_MIRROR_OBJ 0x44FBE904u
#define ARENA_LO 0x4099D588u
#define ARENA_HI 0x41776C9Cu

static uint8_t rd8(uintptr_t a) { return *(volatile uint8_t *)a; }
static uint16_t rd16(uintptr_t a) { return *(volatile uint16_t *)a; }
static uint32_t rd32(uintptr_t a) { return *(volatile uint32_t *)a; }
static void wr8(uintptr_t a, uint8_t v) { *(volatile uint8_t *)a = v; }
static void wr16(uintptr_t a, uint16_t v) { *(volatile uint16_t *)a = v; }

static uint32_t pattern_base(void)
{
    uint32_t p = (uint32_t)(uintptr_t)ACTIVE_PATTERN;

    if (p < RAM_LO || p >= RAM_HI)
        return 0;
    return p;
}

static uint8_t s_mram_pending;

static void mram_save(void)
{
    s_mram_pending = 1;
}

/* Mark the live note pool dirty for the stock arena mirror.  The page LED
 * hook flushes this once per frame; the key hook also flushes it on NO and on
 * trig release. */
void poc_mram_mark(void)
{
    s_mram_pending = 1;
}

/* Copy the live note pool into the arena mirror, exactly as a stock note
 * edit does. The power-off path flushes the arena. */
void poc_mram_sync(void)
{
    uint32_t src, dst;

    if (!s_mram_pending)
        return;
    src = rd32(STOCK_MIRROR_OBJ + 16u);
    dst = rd32(STOCK_MIRROR_OBJ + 32u);
    if (src < RAM_LO || src >= RAM_HI || dst < ARENA_LO || dst >= ARENA_HI)
        return;
    s_mram_pending = 0;
    STOCK_MIRROR_SYNC((void *)(uintptr_t)STOCK_MIRROR_OBJ, 0);
}

static uintptr_t rows_of(uint32_t p)
{
    return (uintptr_t)p + ROWS_OFF;
}

static uintptr_t row_at(uint32_t p, uint32_t row)
{
    return rows_of(p) + row * ROW_BYTES;
}

static int row_find(uint32_t p, uint32_t track, uint32_t runtime)
{
    uint32_t i;

    for (i = 0; i < ROW_MAX; i++) {
        uintptr_t r = row_at(p, i);

        if (rd8(r) == runtime && rd8(r + 1u) == track)
            return (int)i;
    }
    return -1;
}

static int row_alloc(uint32_t p, uint32_t track, uint32_t runtime)
{
    uint32_t i;

    for (i = 0; i < ROW_MAX; i++) {
        uintptr_t r = row_at(p, i);
        uint32_t s;

        if (rd8(r) != 0xFFu)
            continue;
        wr8(r, (uint8_t)runtime);
        wr8(r + 1u, (uint8_t)track);
        for (s = 0; s < 128u; s++)
            wr16(r + 2u + s * 2u, 0xFFFFu);
        return (int)i;
    }
    return -1;
}

static int row_value(uint32_t p, uint32_t track, uint32_t runtime, uint32_t step)
{
    int row = row_find(p, track, runtime);

    if (row < 0)
        return POC_NONE;
    return (int16_t)rd16(row_at(p, (uint32_t)row) + 2u + step * 2u);
}

static void row_set(uint32_t p, uint32_t track, uint32_t runtime, uint32_t step,
                    int value)
{
    int row = row_find(p, track, runtime);

    if (value == POC_NONE) {
        if (row >= 0)
            wr16(row_at(p, (uint32_t)row) + 2u + step * 2u, 0xFFFFu);
        return;
    }
    if (row < 0)
        row = row_alloc(p, track, runtime);
    if (row < 0)
        return;
    wr16(row_at(p, (uint32_t)row) + 2u + step * 2u, (uint16_t)value);
}

static void row_free_empty(uint32_t p, uint32_t track, uint32_t runtime)
{
    int row = row_find(p, track, runtime);
    uint32_t s;

    if (row < 0)
        return;
    for (s = 0; s < 128u; s++) {
        if (rd16(row_at(p, (uint32_t)row) + 2u + s * 2u) != 0xFFFFu)
            return;
    }
    wr8(row_at(p, (uint32_t)row), 0xFFu);
    wr8(row_at(p, (uint32_t)row) + 1u, 0xFFu);
}

static void count_rebuild(uint32_t p, uint32_t track, uint32_t step)
{
    uintptr_t counts = rows_of(p) + CNT_OFF + track * CNT_STRIDE + step;
    uint32_t i;
    uint32_t count = 0;

    for (i = 0; i < ROW_MAX; i++) {
        uintptr_t r = row_at(p, i);

        if (rd8(r) != 0xFFu && rd8(r + 1u) == track &&
            rd16(r + 2u + step * 2u) != 0xFFFFu)
            count++;
    }
    wr8(counts, (uint8_t)count);
}

/* The stock apply must never see the marker/value slots. */
static void map_clear(uint32_t p, uint32_t track)
{
    uintptr_t map = rows_of(p) + MAP_OFF + track * MAP_STRIDE;

    wr8(map + POC_MARKER, 0xFFu);
    wr8(map + POC_VALUE, 0xFFu);
}

int poc_marker_present(int track, int step)
{
    uint32_t p = pattern_base();
    int mask;

    if (!p || track < 0 || track > 15 || step < 0 || step > 127)
        return 0;
    mask = row_value(p, (uint32_t)track, POC_MARKER, (uint32_t)step);
    return mask > 0;
}

int poc_marker_set_param(int track, int step, int param)
{
    uint32_t p = pattern_base();
    int mask;

    if (!p || track < 0 || track > 15 || step < 0 || step > 127 ||
        param < 0 || param > 7)
        return 0;
    mask = 1 << param;
    row_set(p, (uint32_t)track, POC_MARKER, (uint32_t)step, mask);
    row_set(p, (uint32_t)track, POC_VALUE, (uint32_t)step, POC_NONE);
    map_clear(p, (uint32_t)track);
    count_rebuild(p, (uint32_t)track, (uint32_t)step);
    mram_save();
    return 1;
}

int poc_marker_clear_param(int track, int step, int param)
{
    uint32_t p = pattern_base();

    if (!p || track < 0 || track > 15 || step < 0 || step > 127 ||
        param < 0 || param > 7)
        return 0;
    row_set(p, (uint32_t)track, POC_MARKER, (uint32_t)step, POC_NONE);
    row_free_empty(p, (uint32_t)track, POC_MARKER);
    map_clear(p, (uint32_t)track);
    count_rebuild(p, (uint32_t)track, (uint32_t)step);
    mram_save();
    return 1;
}

int poc_marker_clear_all(int track, int step)
{
    uint32_t p = pattern_base();

    if (!p || track < 0 || track > 15 || step < 0 || step > 127)
        return 0;
    row_set(p, (uint32_t)track, POC_VALUE, (uint32_t)step, POC_NONE);
    row_set(p, (uint32_t)track, POC_MARKER, (uint32_t)step, POC_NONE);
    map_clear(p, (uint32_t)track);
    count_rebuild(p, (uint32_t)track, (uint32_t)step);
    row_free_empty(p, (uint32_t)track, POC_VALUE);
    row_free_empty(p, (uint32_t)track, POC_MARKER);
    mram_save();
    return 1;
}

/* Clear a Playhead lock when its stock trig disappears. Called once per page
 * LED frame, so a normal stock trig delete also removes the marker/value. */
void poc_lock_sync_trigs(int track)
{
    static uint32_t last[4];
    static int last_track = -1;
    uint32_t p = pattern_base();
    uint32_t now[4] = { 0, 0, 0, 0 };
    int step;

    if (!p || track < 0 || track > 15)
        return;
    for (step = 0; step < 128; step++) {
        uint16_t ev = rd16((uintptr_t)p + (uint32_t)track * TRACK_STRIDE +
                           (uint32_t)step * 2u);

        if (ev & 0x0005u)
            now[step >> 5] |= 1u << (step & 31);
    }
    if (track == last_track) {
        for (step = 0; step < 128; step++) {
            uint32_t bit = 1u << (step & 31);

            if ((last[step >> 5] & bit) && !(now[step >> 5] & bit)) {
                int param;

                for (param = 0; param < CORE_PLAYHEAD_PARAMS; param++)
                    core_playhead_lock_clear((void *)(uintptr_t)p, track, step,
                                             param);
                mram_save();
                poc_marker_clear_all(track, step);
            }
        }
    }
    last[0] = now[0];
    last[1] = now[1];
    last[2] = now[2];
    last[3] = now[3];
    last_track = track;
}

/* Stock loader: storage id -> runtime index. */
uint32_t poc_id_map(uint32_t track, uint32_t id)
{
    if (track > 0x10u)
        return 0;
    if (track == 0x10u) {
        if (id < 0x2Eu)
            return rd32(0x40213998u + id * 4u);
        return 0;
    }
    if (id == POC_ID_MARKER)
        return POC_MARKER;
    if (id == POC_ID_VALUE)
        return POC_VALUE;
    if (id < 0x4Du)
        return rd32(0x40213B64u + id * 4u);
    return 0;
}

/* Stock saver: runtime index -> storage id, all 80 rows. */
uint32_t poc_save_rows(uint8_t *storage, uint8_t *runtime)
{
    uint32_t i;

    if (!storage || !runtime)
        return 0;
    for (i = 0; i < ROW_MAX; i++) {
        uint8_t id = runtime[0];
        uint8_t track = runtime[1];

        if (id == 0xFFu || track == 0xFFu) {
            storage[0] = 0xFFu;
            storage[1] = 0xFFu;
        } else {
            uint8_t sid;

            if (id == POC_MARKER)
                sid = POC_ID_MARKER;
            else if (id == POC_VALUE)
                sid = POC_ID_VALUE;
            else if (track == 0x10u)
                sid = (uint8_t)(rd32(0x40213880u + (uint32_t)id * 4u) & 0xFFu);
            else
                sid = (uint8_t)(rd32(0x40213A50u + (uint32_t)id * 4u) & 0xFFu);
            storage[0] = sid;
            storage[1] = track;
            for (uint32_t k = 0; k < 0x100u; k++)
                storage[2u + k] = runtime[2u + k];
        }
        storage += ROW_BYTES;
        runtime += ROW_BYTES;
    }
    return 1;
}

/* Stock apply hook: hide the two rows from the stock voice parameter list. */
void poc_apply(uint32_t track, uint32_t voice, uint32_t rows, uint32_t kit,
               uint32_t step)
{
    (void)voice;
    (void)kit;
    (void)step;
    if (track > 15u || rows < RAM_LO || rows >= RAM_HI)
        return;
    wr8((uintptr_t)rows + MAP_OFF + track * MAP_STRIDE + POC_MARKER, 0xFFu);
    wr8((uintptr_t)rows + MAP_OFF + track * MAP_STRIDE + POC_VALUE, 0xFFu);
}
