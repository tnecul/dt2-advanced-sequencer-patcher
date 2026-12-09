/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Advanced Sequencer: per-pattern Playhead block (see seq-playhead.h).
 *
 * The block is a reserved tail of the pattern's 6-byte step-value pool:
 *   pattern + 0x6a50 + 0x17e8 * 6 = pattern + 0xf9c0
 * The stock step-value loader is bounded to 0x17e8 rows in base.json; its
 * bitmap words 0xbf..0xff are cleared here so the stock allocator skips the
 * reserved slots after every load/init/paste.
 */
#include <stdint.h>

#include "mk2/core.h"
#include "mk2/seq-playhead.h"

#define PATTERN_COUNT 128u
#define BLOCK_OFF 0xF9C0u
#define BLOCK_SIZE 0x3090u
#define BASE_OFF 0x10u
#define LOCKS_OFF 0x90u
#define LOCK_BYTES 6u
#define ROW_BYTES 6u
#define ROW_POOL_OFF 0x6A50u
#define ROW_COUNT 0x2000u
#define BITMAP_OFF 0x17A50u
#define RESERVED_FIRST 0x17E8u
#define RESERVED_LAST 0x1FFFu

#define ACTIVE_PATTERN (*(void **)0x4316501Cu)

/* The stock note-pool mirror; see poc-lock.c.  Every block write marks the
 * live pool dirty so the page's LED hook can copy it into the arena before a
 * power cycle. */
void poc_mram_mark(void);
void poc_mram_sync(void);

/* TEST ONLY: keep the block in module RAM so the stock step pool cannot
 * overwrite it. Not persistent across a power cycle; used to isolate the
 * storage overlap from the traversal engine. The build switch is in
 * mk2/seq-playhead.h so the engine and UI see the same mode. */

#define HEADER_MAGIC 0x41535131u /* ASQ1 */
#define HEADER_VERSION CORE_PLAYHEAD_BLOCK_VERSION
#define HEADER_SIZE 16u

static uint8_t *block_of(const void *pattern);
static uint8_t *base_of(const void *pattern);

static uint32_t s_checked[4]; /* one bit per pattern: block validated */
/* A saved Playhead block is moved here while the stock loader rebuilds the
 * pattern's row chains and bitmap, then copied back by the post hook. */
static uint8_t s_loader_stage[BLOCK_SIZE];
static void *s_loader_stage_pattern;
static uint8_t s_loader_stage_valid;

volatile uint32_t core_playhead_base_seed = 0x243F6A88u;
volatile uint8_t core_playhead_enabled = 0;
volatile uint8_t core_playhead_engine_on = 0;
/* The base carries the storage hooks even when the engine package is absent.
 * Until the engine package enables storage, leave a pattern without a saved
 * Playhead block exactly as the stock loader built it. */
volatile uint8_t core_playhead_storage_on = 0;

void core_playhead_enable(int on)
{
    core_playhead_enabled = on ? 1 : 0;
}

void core_playhead_engine_enable(int on)
{
    core_playhead_engine_on = on ? 1 : 0;
}

void core_playhead_storage_enable(int on)
{
    core_playhead_storage_on = on ? 1 : 0;
}

static int in_pattern_array(const void *pattern)
{
    uintptr_t base = (uintptr_t)fw_patterns;
    uintptr_t p = (uintptr_t)pattern;
    uint32_t stride = (uint32_t)(uintptr_t)fw_pattern_size;

    return p >= base && stride && (p - base) % stride == 0 &&
           (p - base) / stride < PATTERN_COUNT;
}

static uint8_t *block_of(const void *pattern)
{
    if (!in_pattern_array(pattern))
        return 0;
    return (uint8_t *)pattern + BLOCK_OFF;
}

static uint8_t *base_of(const void *pattern)
{
    uint8_t *b = block_of(pattern);

    return b ? b + BASE_OFF : 0;
}

static uint8_t *locks_of(const void *pattern)
{
    uint8_t *b = block_of(pattern);

    return b ? b + LOCKS_OFF : 0;
}

static uint8_t *lock_at(const void *pattern, int track, int step)
{
    uint8_t *l = locks_of(pattern);

    if (!l)
        return 0;
    return l + (uint32_t)(track * CORE_PLAYHEAD_STEPS + step) * LOCK_BYTES;
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void fill(uint8_t *p, uint8_t v, uint32_t n)
{
    while (n--)
        *p++ = v;
}

static void copy_bytes(uint8_t *d, const uint8_t *s, uint32_t n)
{
    while (n--)
        *d++ = *s++;
}

/* CRC-32 (reflected, polynomial 0xedb88320), nibble table. */
static const uint32_t crc_nibble[16] = {
    0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
    0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
    0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
    0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu,
};

static uint32_t crc32(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xffffffffu;
    while (n--) {
        c ^= *p++;
        c = (c >> 4) ^ crc_nibble[c & 15u];
        c = (c >> 4) ^ crc_nibble[c & 15u];
    }
    return ~c;
}

void core_playhead_pattern_reserve(void *pattern)
{
    uint32_t *bitmap;
    uint32_t word;

    if (!in_pattern_array(pattern))
        return;
    bitmap = (uint32_t *)((uint8_t *)pattern + BITMAP_OFF);
    word = RESERVED_FIRST / 32u;
    bitmap[word] &= (1u << (RESERVED_FIRST % 32u)) - 1u;
    for (word++; word < RESERVED_LAST / 32u + 1u; word++)
        bitmap[word] = 0;
}

static void write_header(void *pattern)
{
    uint8_t *b = block_of(pattern);

    if (!b)
        return;
    put32(b, HEADER_MAGIC);
    b[4] = (uint8_t)(HEADER_VERSION >> 8);
    b[5] = (uint8_t)HEADER_VERSION;
    b[6] = (uint8_t)(HEADER_SIZE >> 8);
    b[7] = (uint8_t)HEADER_SIZE;
    put32(b + 8, BLOCK_SIZE);
    put32(b + 12, crc32(b + HEADER_SIZE, BLOCK_SIZE - HEADER_SIZE));
    poc_mram_mark();
}

int core_playhead_valid(const void *pattern)
{
    const uint8_t *b = block_of(pattern);

    if (!b)
        return 0;
    if (get32(b) != HEADER_MAGIC)
        return 0;
    if (((uint32_t)b[4] << 8 | b[5]) != HEADER_VERSION)
        return 0;
    if (((uint32_t)b[6] << 8 | b[7]) != HEADER_SIZE)
        return 0;
    if (get32(b + 8) != BLOCK_SIZE)
        return 0;
    return get32(b + 12) == crc32(b + HEADER_SIZE, BLOCK_SIZE - HEADER_SIZE);
}

void core_playhead_commit(void *pattern)
{
    if (block_of(pattern))
        write_header(pattern);
}

/* The base table keeps the proven 8-byte layout.  The direction algorithm
 * values live in otherwise unused bits of those bytes. */
#define ALG_WRAP_F_MASK 0x03u
#define ALG_WRAP_R_MASK 0x03u
#define ALG_EDGE_MASK 0x03u
#define ALG_PROB_MASK 0x7Fu
#define ALG_MEM_MASK 0x0Fu
#define ALG_BLOCK_MASK 0x07u

static uint32_t algo_bits_get(const uint8_t *b, int direction)
{
    switch (direction) {
    case CORE_PLAYHEAD_DIRECTION_FWD:
        return (b[0] >> 3) & ALG_WRAP_F_MASK;
    case CORE_PLAYHEAD_DIRECTION_REV:
        return (b[0] >> 5) & ALG_WRAP_R_MASK;
    case CORE_PLAYHEAD_DIRECTION_PEN:
        return ((b[0] >> 7) & 1u) | (((b[3] >> 2) & 1u) << 1);
    case CORE_PLAYHEAD_DIRECTION_BRN:
        return b[7] & ALG_PROB_MASK;
    case CORE_PLAYHEAD_DIRECTION_RND:
        return (b[3] >> 3) & ALG_MEM_MASK;
    case CORE_PLAYHEAD_DIRECTION_SHUFFLE:
        return ((b[3] >> 7) & 1u) | (((b[7] >> 7) & 1u) << 1) |
               (((b[1] >> 7) & 1u) << 2);
    default:
        return 0;
    }
}

static void algo_bits_set(uint8_t *b, int direction, uint32_t value)
{
    switch (direction) {
    case CORE_PLAYHEAD_DIRECTION_FWD:
        b[0] = (uint8_t)((b[0] & 0xE7u) |
                         ((value & ALG_WRAP_F_MASK) << 3));
        break;
    case CORE_PLAYHEAD_DIRECTION_REV:
        b[0] = (uint8_t)((b[0] & 0x9Fu) |
                         ((value & ALG_WRAP_R_MASK) << 5));
        break;
    case CORE_PLAYHEAD_DIRECTION_PEN:
        b[0] = (uint8_t)((b[0] & 0x7Fu) | ((value & 1u) << 7));
        b[3] = (uint8_t)((b[3] & 0xFBu) | (((value >> 1) & 1u) << 2));
        break;
    case CORE_PLAYHEAD_DIRECTION_BRN:
        b[7] = (uint8_t)((b[7] & 0x80u) | (value & ALG_PROB_MASK));
        break;
    case CORE_PLAYHEAD_DIRECTION_RND:
        b[3] = (uint8_t)((b[3] & 0x87u) |
                         ((value & ALG_MEM_MASK) << 3));
        break;
    case CORE_PLAYHEAD_DIRECTION_SHUFFLE:
        b[3] = (uint8_t)((b[3] & 0x7Fu) | ((value & 1u) << 7));
        b[7] = (uint8_t)((b[7] & 0x7Fu) | (((value >> 1) & 1u) << 7));
        b[1] = (uint8_t)((b[1] & 0x7Fu) | (((value >> 2) & 1u) << 7));
        break;
    default:
        break;
    }
}

static int algo_range(int direction, int *lo, int *hi, int *def)
{
    switch (direction) {
    case CORE_PLAYHEAD_DIRECTION_FWD:
    case CORE_PLAYHEAD_DIRECTION_REV:
        *lo = 0; *hi = 3; *def = 0; return 1; /* WRAP */
    case CORE_PLAYHEAD_DIRECTION_PEN:
        *lo = 0; *hi = 3; *def = 0; return 1; /* EDGE */
    case CORE_PLAYHEAD_DIRECTION_BRN:
        *lo = 0; *hi = 100; *def = 50; return 1; /* PROB */
    case CORE_PLAYHEAD_DIRECTION_RND:
        *lo = 0; *hi = 8; *def = 0; return 1; /* MEM */
    case CORE_PLAYHEAD_DIRECTION_SHUFFLE:
        *lo = 1; *hi = 4; *def = 1; return 1; /* BLOCK */
    default:
        *lo = 0; *hi = 0; *def = 0; return 0;
    }
}

int core_playhead_algo_default(int direction)
{
    int lo, hi, def;

    (void)lo;
    (void)hi;
    return algo_range(direction, &lo, &hi, &def) ? def : 0;
}

static int base_get_field(const uint8_t *b, int param)
{
    switch (param) {
    case CORE_PLAYHEAD_PARAM_DIRECTION:
        return b[0] & 0x07u;
    case CORE_PLAYHEAD_PARAM_OFFSET:
        return b[1] & 0x7Fu;
    case CORE_PLAYHEAD_PARAM_WINDOW:
        return b[2];
    case CORE_PLAYHEAD_PARAM_RESET:
        return b[3] & 0x03u;
    case CORE_PLAYHEAD_PARAM_DIV:
        return b[4] & 0x07u;
    case CORE_PLAYHEAD_PARAM_SWING:
        return b[5] & 0x1Fu;
    case CORE_PLAYHEAD_PARAM_STRIDE:
        return b[6] & 0x7Fu;
    default:
        return 0;
    }
}

static void base_set_field(uint8_t *b, int param, int value)
{
    switch (param) {
    case CORE_PLAYHEAD_PARAM_DIRECTION:
        b[0] = (uint8_t)((b[0] & 0xF8u) | (value & 0x07u));
        break;
    case CORE_PLAYHEAD_PARAM_OFFSET:
        b[1] = (uint8_t)((b[1] & 0x80u) | (value & 0x7Fu));
        break;
    case CORE_PLAYHEAD_PARAM_WINDOW:
        b[2] = (uint8_t)value;
        break;
    case CORE_PLAYHEAD_PARAM_RESET:
        b[3] = (uint8_t)((b[3] & 0xFCu) | (value & 0x03u));
        break;
    case CORE_PLAYHEAD_PARAM_DIV:
        b[4] = (uint8_t)((b[4] & 0xF8u) | (value & 0x07u));
        break;
    case CORE_PLAYHEAD_PARAM_SWING:
        b[5] = (uint8_t)((b[5] & 0xE0u) | (value & 0x1Fu));
        break;
    case CORE_PLAYHEAD_PARAM_STRIDE:
        b[6] = (uint8_t)((b[6] & 0x80u) | (value & 0x7Fu));
        break;
    default:
        break;
    }
}

int core_playhead_algo_get(const void *pattern, int track, int direction)
{
    uint8_t *base;
    int lo, hi, def, value;

    if (!pattern || track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        !algo_range(direction, &lo, &hi, &def))
        return CORE_PLAYHEAD_NONE;
    core_playhead_pattern_ready((void *)pattern);
    base = base_of(pattern);
    if (!base)
        return CORE_PLAYHEAD_NONE;
    base += (uint32_t)track * CORE_PLAYHEAD_PARAMS;
    value = (int)algo_bits_get(base, direction);
    if (value < lo)
        value = lo;
    if (value > hi)
        value = hi;
    return value;
}

int core_playhead_algo_set(void *pattern, int track, int direction, int value)
{
    uint8_t *base;
    int lo, hi, def;

    if (!pattern || track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        !algo_range(direction, &lo, &hi, &def))
        return -1;
    if (value < lo)
        value = lo;
    if (value > hi)
        value = hi;
    core_playhead_pattern_ready(pattern);
    base = base_of(pattern);
    if (!base)
        return -1;
    base += (uint32_t)track * CORE_PLAYHEAD_PARAMS;
    algo_bits_set(base, direction, (uint32_t)value);
    write_header(pattern);
    /* PARAM is a single base edit; mirror it before returning so a power
     * cut cannot lose the last detent. */
    poc_mram_sync();
    return value;
}

static void track_defaults(void *pattern, int track)
{
    uint8_t *base = base_of(pattern) + (uint32_t)track * CORE_PLAYHEAD_PARAMS;

    /* FWD, OFFSET 0, FULL, PTN RST, DIV OFF, SWING OFF, STRIDE OFF. */
    base[0] = CORE_PLAYHEAD_DIRECTION_FWD;
    base[1] = 0;
    base[2] = CORE_PLAYHEAD_WINDOW_FULL;
    base[3] = CORE_PLAYHEAD_RESET_PTN_RST;
    base[4] = CORE_PLAYHEAD_DIV_OFF;
    base[5] = CORE_PLAYHEAD_SWING_OFF;
    base[6] = CORE_PLAYHEAD_STRIDE_OFF;
    base[7] = 0;
    algo_bits_set(base, CORE_PLAYHEAD_DIRECTION_FWD, 0);
    algo_bits_set(base, CORE_PLAYHEAD_DIRECTION_REV, 0);
    algo_bits_set(base, CORE_PLAYHEAD_DIRECTION_PEN, 0);
    algo_bits_set(base, CORE_PLAYHEAD_DIRECTION_BRN, 50);
    algo_bits_set(base, CORE_PLAYHEAD_DIRECTION_RND, 0);
    algo_bits_set(base, CORE_PLAYHEAD_DIRECTION_SHUFFLE, 1);
}

static uint32_t pattern_index(const void *pattern)
{
    return (uint32_t)(((uintptr_t)pattern - (uintptr_t)fw_patterns) /
                      (uint32_t)(uintptr_t)fw_pattern_size);
}

static uint32_t checked_bit(uint32_t index)
{
    return 1u << (index & 31u);
}

static void set_checked(const void *pattern)
{
    uint32_t index = pattern_index(pattern);

    s_checked[index >> 5] |= checked_bit(index);
}

static void clear_checked(const void *pattern)
{
    uint32_t index = pattern_index(pattern);

    s_checked[index >> 5] &= ~checked_bit(index);
}

void core_playhead_pattern_init(void *pattern)
{
    int track;
    uint8_t *b = block_of(pattern);

    if (!b)
        return;
    /* A pattern that already carries an ASQ1 block is ours even before the
     * module has enabled storage.  This lets the project-load hook migrate a
     * version 1/2 block in the loader task instead of lazily inside the stock
     * builder.  A pattern without a block is left stock. */
    if (!core_playhead_storage_on && get32(b) != HEADER_MAGIC)
        return;
    for (track = 0; track < CORE_PLAYHEAD_TRACKS; track++)
        track_defaults(pattern, track);
    fill(b + LOCKS_OFF, 0xFFu,
         (uint32_t)CORE_PLAYHEAD_TRACKS * CORE_PLAYHEAD_STEPS * LOCK_BYTES);
    write_header(pattern);
    core_playhead_pattern_reserve(pattern);
    set_checked(pattern);
}

/* A project made by the stock OS can use the last 2,072 rows. Adopt any live
 * row there into a free row below the reservation and rebuild its stock
 * index/chain/bitmap entry before the Playhead block takes the tail. This is
 * the page-open counterpart of the loader copy hook. */
static void adopt_tail_rows(void *pattern)
{
    uint8_t *rows = (uint8_t *)pattern + ROW_POOL_OFF;
    int16_t *index = (int16_t *)(rows + 0xC000u);
    int16_t *chain = (int16_t *)(rows + 0xD000u);
    uint32_t *bitmap = (uint32_t *)((uint8_t *)pattern + BITMAP_OFF);
    uint32_t dst = 0;
    uint32_t row;

    for (row = RESERVED_FIRST; row < ROW_COUNT; row++) {
        uint8_t *src = rows + row * ROW_BYTES;
        uint8_t *to;
        int key;
        int priority;
        int prev;
        int cur;

        if (src[0] == 0xFFu)
            continue;
        if (src[0] >= CORE_PLAYHEAD_TRACKS ||
            src[1] >= CORE_PLAYHEAD_STEPS) {
            fill(src, 0xFFu, ROW_BYTES);
            bitmap[row >> 5] |= 1u << (row & 31u);
            continue;
        }
        while (dst < RESERVED_FIRST) {
            if (rows[dst * ROW_BYTES] == 0xFFu &&
                (bitmap[dst >> 5] & (1u << (dst & 31u))))
                break;
            dst++;
        }
        if (dst >= RESERVED_FIRST)
            return; /* no free low row: leave the rest to the stock path */
        to = rows + dst * ROW_BYTES;
        copy_bytes(to, src, ROW_BYTES);
        fill(src, 0xFFu, ROW_BYTES);
        bitmap[row >> 5] |= 1u << (row & 31u);
        bitmap[dst >> 5] &= ~(1u << (dst & 31u));
        key = (int)to[0] * 128 + to[1];
        priority = (int)(int8_t)to[5];
        cur = (int)index[key];
        prev = -1;
        while (cur >= 0 && cur < (int)ROW_COUNT) {
            if ((int)(int8_t)rows[(uint32_t)cur * ROW_BYTES + 5] < priority)
                break;
            prev = cur;
            cur = (int)chain[(uint32_t)cur];
        }
        chain[dst] = (int16_t)cur;
        if (prev < 0)
            index[key] = (int16_t)dst;
        else
            chain[(uint32_t)prev] = (int16_t)dst;
        dst++;
    }
}

void core_playhead_pattern_ready(void *pattern)
{
    uint32_t index;
    uint8_t *b;

    if (!in_pattern_array(pattern))
        return;
    index = pattern_index(pattern);
    b = block_of(pattern);
    if (!core_playhead_storage_on && (!b || get32(b) != HEADER_MAGIC))
        return;
    /* The stock row initializer and loader can rewrite the reserved tail
     * after an earlier validation without calling this module. Do not let a
     * stale checked bit hide that: a valid header is four cheap reads, and
     * only a header that still matches skips the full validation. */
    if ((s_checked[index >> 5] & checked_bit(index)) && b &&
        get32(b) == HEADER_MAGIC &&
        b[4] == (uint8_t)(HEADER_VERSION >> 8) &&
        b[5] == (uint8_t)HEADER_VERSION &&
        b[6] == (uint8_t)(HEADER_SIZE >> 8) &&
        b[7] == (uint8_t)HEADER_SIZE)
        return;
    clear_checked(pattern);
    if (core_playhead_storage_on && (!b || get32(b) != HEADER_MAGIC))
        adopt_tail_rows(pattern);
    core_playhead_pattern_reserve(pattern);
    if (!core_playhead_valid(pattern)) {
        core_playhead_pattern_init(pattern);
        return;
    }
    set_checked(pattern);
}

/* Called by the loader-copy trampoline after the stock loader has copied the
 * saved 0xC000-byte row pool into the pattern and before it rebuilds the step
 * index, row chains and bitmap. A live stock row that still sits in the
 * Playhead tail is moved to a free row below the reservation. A saved
 * Playhead block is staged in module RAM and restored by the post hook. */
void core_playhead_loader_pre(void *step_data)
{
    uint8_t *rows = (uint8_t *)step_data;
    uint8_t *block;
    uint8_t *pattern;
    uint32_t dst_row;
    uint32_t row;

    if (!rows)
        return;
    pattern = rows - ROW_POOL_OFF;
    if (!in_pattern_array(pattern))
        return;
    block = rows + RESERVED_FIRST * ROW_BYTES;
    if (get32(block) != HEADER_MAGIC && !core_playhead_storage_on)
        return;
    s_loader_stage_pattern = pattern;
    s_loader_stage_valid = 0;
    if (get32(block) == HEADER_MAGIC) {
        if (core_playhead_valid(pattern)) {
            copy_bytes(s_loader_stage, block, BLOCK_SIZE);
            s_loader_stage_valid = 1;
        }
        /* Never hand an ASQ1 block to the stock chain builder, even when its
         * version or checksum is not one we can use. */
        fill(block, 0xFFu, BLOCK_SIZE);
        return;
    }
    /* A row's row[0] is the track and row[1] the step. Anything else is not
     * a stock row and is dropped instead of reaching the stock chain builder,
     * which indexes a 2,048-entry table with track * 128 + step. */
    dst_row = 0;
    for (row = RESERVED_FIRST; row < ROW_COUNT; row++) {
        uint8_t *src = rows + row * ROW_BYTES;

        if (src[0] == 0xFFu)
            continue;
        if (src[0] >= CORE_PLAYHEAD_TRACKS ||
            src[1] >= CORE_PLAYHEAD_STEPS) {
            fill(src, 0xFFu, ROW_BYTES);
            continue;
        }
        while (dst_row < RESERVED_FIRST &&
               rows[dst_row * ROW_BYTES] != 0xFFu)
            dst_row++;
        if (dst_row >= RESERVED_FIRST)
            break; /* no free low row: keep what fits */
        copy_bytes(rows + dst_row * ROW_BYTES, src, ROW_BYTES);
        fill(src, 0xFFu, ROW_BYTES);
        dst_row++;
    }
    fill(block, 0xFFu, BLOCK_SIZE);
}

/* Called by the pattern-load trampoline with the loader's step-data argument
 * and verdict. A successful stock load rebuilds the free bitmap for the
 * unreserved rows only, so restore a staged block and reserve the tail here. */
void core_playhead_loader_post(void *step_data, uint32_t verdict)
{
    void *pattern;

    if (!verdict || !step_data)
        return;
    pattern = (uint8_t *)step_data - ROW_POOL_OFF;
    if (!in_pattern_array(pattern))
        return;
    if (s_loader_stage_pattern == pattern && s_loader_stage_valid)
        copy_bytes((uint8_t *)pattern + BLOCK_OFF, s_loader_stage, BLOCK_SIZE);
    else if (!core_playhead_storage_on) {
        s_loader_stage_pattern = 0;
        s_loader_stage_valid = 0;
        return;
    }
    s_loader_stage_pattern = 0;
    s_loader_stage_valid = 0;
    clear_checked(pattern);
    /* Validate or initialize in the loader task, not in the sequencer. */
    core_playhead_pattern_ready(pattern);
}

void core_playhead_init_all(void)
{
    uint8_t *p = (uint8_t *)(uintptr_t)fw_patterns;
    uint32_t stride = (uint32_t)(uintptr_t)fw_pattern_size;
    uint32_t i;

    if (!stride)
        return;
    /* Validate or initialize every block in the project-load task, so the
     * sequencer and page never pay a CRC or a 12 KB init on first use. */
    for (i = 0; i < PATTERN_COUNT; i++, p += stride) {
        if (core_playhead_storage_on || get32(p + BLOCK_OFF) == HEADER_MAGIC)
            core_playhead_pattern_ready(p);
    }
}

void *core_playhead_active_pattern(void)
{
    void *p = ACTIVE_PATTERN;
    return in_pattern_array(p) ? p : 0;
}

static int param_min(int param)
{
    switch (param) {
    case CORE_PLAYHEAD_PARAM_STRIDE:
        return CORE_PLAYHEAD_STRIDE_MIN;
    default:
        return 0;
    }
}

static int param_max(int param)
{
    switch (param) {
    case CORE_PLAYHEAD_PARAM_DIRECTION:
        return CORE_PLAYHEAD_DIRECTION_SHUFFLE;
    case CORE_PLAYHEAD_PARAM_OFFSET:
        return 127;
    case CORE_PLAYHEAD_PARAM_WINDOW:
        return 128;
    case CORE_PLAYHEAD_PARAM_RESET:
        return CORE_PLAYHEAD_RESET_FREE;
    case CORE_PLAYHEAD_PARAM_PARAM:
        return CORE_PLAYHEAD_ALGO_MAX;
    case CORE_PLAYHEAD_PARAM_DIV:
        return CORE_PLAYHEAD_DIV_MAX;
    case CORE_PLAYHEAD_PARAM_SWING:
        return CORE_PLAYHEAD_SWING_MAX;
    case CORE_PLAYHEAD_PARAM_STRIDE:
        return CORE_PLAYHEAD_STRIDE_MAX;
    default:
        return -1;
    }
}

static int clamp(int param, int value)
{
    int lo = param_min(param);
    int hi = param_max(param);

    if (hi < 0)
        return -1;
    if (value < lo)
        return lo;
    if (value > hi)
        return hi;
    return value;
}

int core_playhead_base_get(const void *pattern, int track, int param)
{
    const uint8_t *base;
    int v;
    int dir;

    if (!pattern || track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        param < 0 || param >= CORE_PLAYHEAD_PARAMS)
        return CORE_PLAYHEAD_NONE;
    core_playhead_pattern_ready((void *)pattern);
    base = base_of(pattern);
    if (!base)
        return CORE_PLAYHEAD_NONE;
    base += (uint32_t)track * CORE_PLAYHEAD_PARAMS;
    if (param == CORE_PLAYHEAD_PARAM_PARAM) {
        dir = base[0] & 0x07u;
        if (dir < 0 || dir > CORE_PLAYHEAD_DIRECTION_SHUFFLE)
            dir = CORE_PLAYHEAD_DIRECTION_FWD;
        return core_playhead_algo_get(pattern, track, dir);
    }
    v = base_get_field(base, param);
    return clamp(param, v);
}

int core_playhead_base_set(void *pattern, int track, int param, int value)
{
    uint8_t *base;
    int v;
    int dir;

    if (!pattern || track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        param < 0 || param >= CORE_PLAYHEAD_PARAMS)
        return -1;
    core_playhead_pattern_ready(pattern);
    base = base_of(pattern);
    if (!base)
        return -1;
    base += (uint32_t)track * CORE_PLAYHEAD_PARAMS;
    if (param == CORE_PLAYHEAD_PARAM_PARAM) {
        dir = base[0] & 0x07u;
        if (dir < 0 || dir > CORE_PLAYHEAD_DIRECTION_SHUFFLE)
            dir = CORE_PLAYHEAD_DIRECTION_FWD;
        return core_playhead_algo_set(pattern, track, dir, value);
    }
    v = clamp(param, value);
    base_set_field(base, param, v);
    write_header(pattern);
    poc_mram_sync();
    return v;
}

/* Lock record bit packing; see seq-playhead.h / the design document. */
struct lock_values {
    int direction;
    int reset;
    int div;
    int offset;
    int stride;
    int stride_on;
    int window;
    int param;
    int swing;
};

static void unpack_lock(const uint8_t *b, struct lock_values *v)
{
    v->direction = b[0] & 7u;
    v->reset = (b[0] >> 3) & 3u;
    v->div = (b[0] >> 5) & 7u;
    v->offset = b[1];
    v->stride = b[2] & 0x7Fu;
    v->stride_on = (b[2] & 0x80u) == 0;
    v->window = b[3];
    v->param = b[4];
    v->swing = b[5];
}

static void pack_lock(uint8_t *b, const struct lock_values *v)
{
    b[0] = (uint8_t)((v->direction & 7u) | ((v->reset & 3u) << 3) |
                     ((v->div & 7u) << 5));
    b[1] = (uint8_t)(v->offset & 0xFFu);
    b[2] = (uint8_t)((v->stride & 0x7Fu) | (v->stride_on ? 0u : 0x80u));
    b[3] = (uint8_t)(v->window & 0xFFu);
    b[4] = (uint8_t)v->param;
    b[5] = (uint8_t)(v->swing & 0xFFu);
}

static int lock_field(const struct lock_values *v, int param)
{
    switch (param) {
    case CORE_PLAYHEAD_PARAM_DIRECTION: return v->direction;
    case CORE_PLAYHEAD_PARAM_OFFSET: return v->offset;
    case CORE_PLAYHEAD_PARAM_WINDOW: return v->window;
    case CORE_PLAYHEAD_PARAM_RESET: return v->reset;
    case CORE_PLAYHEAD_PARAM_DIV: return v->div;
    case CORE_PLAYHEAD_PARAM_SWING: return v->swing;
    case CORE_PLAYHEAD_PARAM_STRIDE: return v->stride;
    case CORE_PLAYHEAD_PARAM_PARAM: return v->param;
    default: return -1;
    }
}

static int lock_sentinel(const struct lock_values *v, int param)
{
    switch (param) {
    case CORE_PLAYHEAD_PARAM_DIRECTION: return v->direction == 7;
    case CORE_PLAYHEAD_PARAM_OFFSET: return v->offset == 255;
    case CORE_PLAYHEAD_PARAM_WINDOW: return v->window == 255;
    case CORE_PLAYHEAD_PARAM_RESET: return v->reset == 3;
    case CORE_PLAYHEAD_PARAM_DIV: return v->div == 7;
    case CORE_PLAYHEAD_PARAM_SWING: return v->swing == 255;
    case CORE_PLAYHEAD_PARAM_STRIDE: return !v->stride_on;
    case CORE_PLAYHEAD_PARAM_PARAM: return v->param == 255;
    default: return 1;
    }
}

static void lock_set_sentinel(struct lock_values *v, int param)
{
    switch (param) {
    case CORE_PLAYHEAD_PARAM_DIRECTION: v->direction = 7; break;
    case CORE_PLAYHEAD_PARAM_OFFSET: v->offset = 255; break;
    case CORE_PLAYHEAD_PARAM_WINDOW: v->window = 255; break;
    case CORE_PLAYHEAD_PARAM_RESET: v->reset = 3; break;
    case CORE_PLAYHEAD_PARAM_DIV: v->div = 7; break;
    case CORE_PLAYHEAD_PARAM_SWING: v->swing = 255; break;
    case CORE_PLAYHEAD_PARAM_STRIDE: v->stride_on = 0; break;
    case CORE_PLAYHEAD_PARAM_PARAM: v->param = 255; break;
    default: break;
    }
}

static void lock_store(int param, struct lock_values *v, int value)
{
    switch (param) {
    case CORE_PLAYHEAD_PARAM_DIRECTION: v->direction = value; break;
    case CORE_PLAYHEAD_PARAM_OFFSET: v->offset = value; break;
    case CORE_PLAYHEAD_PARAM_WINDOW: v->window = value; break;
    case CORE_PLAYHEAD_PARAM_RESET: v->reset = value; break;
    case CORE_PLAYHEAD_PARAM_DIV: v->div = value; break;
    case CORE_PLAYHEAD_PARAM_SWING: v->swing = value; break;
    case CORE_PLAYHEAD_PARAM_STRIDE: v->stride = value; v->stride_on = 1; break;
    case CORE_PLAYHEAD_PARAM_PARAM: v->param = value; break;
    default: break;
    }
}

int core_playhead_lock_get(const void *pattern, int track, int step, int param)
{
    struct lock_values v;
    uint8_t *l;
    int value;

    if (!pattern || track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        step < 0 || step >= CORE_PLAYHEAD_STEPS ||
        param < 0 || param >= CORE_PLAYHEAD_PARAMS ||
        (param != CORE_PLAYHEAD_PARAM_DIRECTION &&
         param != CORE_PLAYHEAD_PARAM_PARAM &&
         param != CORE_PLAYHEAD_PARAM_DIV))
        return CORE_PLAYHEAD_NONE;
    core_playhead_pattern_ready((void *)pattern);
    l = lock_at(pattern, track, step);
    if (!l)
        return CORE_PLAYHEAD_NONE;
    unpack_lock(l, &v);
    if (lock_sentinel(&v, param))
        return CORE_PLAYHEAD_NONE;
    value = lock_field(&v, param);
    return clamp(param, value);
}

int core_playhead_lock_set(void *pattern, int track, int step, int param, int value)
{
    struct lock_values v;
    uint8_t *l;
    int clamped;

    if (!pattern || track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        step < 0 || step >= CORE_PLAYHEAD_STEPS ||
        param < 0 || param >= CORE_PLAYHEAD_PARAMS ||
        (param != CORE_PLAYHEAD_PARAM_DIRECTION &&
         param != CORE_PLAYHEAD_PARAM_PARAM &&
         param != CORE_PLAYHEAD_PARAM_DIV))
        return -1;
    clamped = clamp(param, value);
    core_playhead_pattern_ready(pattern);
    l = lock_at(pattern, track, step);
    if (!l)
        return -1;
    unpack_lock(l, &v);
    for (int i = 1; i < CORE_PLAYHEAD_PARAMS; i++) {
        /* DIV is an independent lock.  Keep it when PLAY or PARAM is
         * written, and keep the bundled PARAM when DIV is written. */
        if (i == CORE_PLAYHEAD_PARAM_DIV)
            continue;
        if (param == CORE_PLAYHEAD_PARAM_PARAM &&
            i == CORE_PLAYHEAD_PARAM_PARAM)
            continue;
        if (param == CORE_PLAYHEAD_PARAM_DIV &&
            i == CORE_PLAYHEAD_PARAM_PARAM)
            continue;
        lock_set_sentinel(&v, i);
    }
    lock_store(param, &v, clamped);
    pack_lock(l, &v);
    write_header(pattern);
    return clamped;
}

int core_playhead_lock_clear(void *pattern, int track, int step, int param)
{
    struct lock_values v;
    uint8_t *l;

    if (!pattern || track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        step < 0 || step >= CORE_PLAYHEAD_STEPS ||
        param < 0 || param >= CORE_PLAYHEAD_PARAMS ||
        (param != CORE_PLAYHEAD_PARAM_DIRECTION &&
         param != CORE_PLAYHEAD_PARAM_PARAM &&
         param != CORE_PLAYHEAD_PARAM_DIV))
        return -1;
    core_playhead_pattern_ready(pattern);
    l = lock_at(pattern, track, step);
    if (!l)
        return -1;
    unpack_lock(l, &v);
    if (param == CORE_PLAYHEAD_PARAM_DIRECTION) {
        /* PLAY removes its bundled PARAM but leaves an independent DIV. */
        for (int i = 0; i < CORE_PLAYHEAD_PARAMS; i++) {
            if (i == CORE_PLAYHEAD_PARAM_DIV)
                continue;
            lock_set_sentinel(&v, i);
        }
    } else {
        lock_set_sentinel(&v, param);
    }
    pack_lock(l, &v);
    write_header(pattern);
    return 0;
}

/* Rotate one track's lock records with the stock trig move.  The stock move
 * wraps at the track length, so the locks follow the same rotation. */
void core_playhead_move_locks(void *pattern, int track, int dir, int len)
{
    uint8_t *locks;
    uint8_t tmp[LOCK_BYTES];
    int step;

    if (!pattern || track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        len < 1 || len > CORE_PLAYHEAD_STEPS)
        return;
    core_playhead_pattern_ready(pattern);
    locks = locks_of(pattern);
    if (!locks)
        return;
    locks += (uint32_t)track * CORE_PLAYHEAD_STEPS * LOCK_BYTES;
    if (dir > 0) {
        copy_bytes(tmp, locks + (uint32_t)(len - 1) * LOCK_BYTES, LOCK_BYTES);
        for (step = len - 1; step > 0; step--)
            copy_bytes(locks + (uint32_t)step * LOCK_BYTES,
                       locks + (uint32_t)(step - 1) * LOCK_BYTES, LOCK_BYTES);
        copy_bytes(locks, tmp, LOCK_BYTES);
    } else {
        copy_bytes(tmp, locks, LOCK_BYTES);
        for (step = 0; step < len - 1; step++)
            copy_bytes(locks + (uint32_t)step * LOCK_BYTES,
                       locks + (uint32_t)(step + 1) * LOCK_BYTES, LOCK_BYTES);
        copy_bytes(locks + (uint32_t)(len - 1) * LOCK_BYTES, tmp, LOCK_BYTES);
    }
    write_header(pattern);
}

void core_playhead_lock_clear_step(void *pattern, int track, int step)
{
    uint8_t *l;

    if (!pattern || track < 0 || track >= CORE_PLAYHEAD_TRACKS ||
        step < 0 || step >= CORE_PLAYHEAD_STEPS)
        return;
    core_playhead_pattern_ready(pattern);
    l = lock_at(pattern, track, step);
    if (!l)
        return;
    fill(l, 0xFFu, LOCK_BYTES);
    write_header(pattern);
}

void core_playhead_lock_clear_track(void *pattern, int track)
{
    int step;

    if (!pattern || track < 0 || track >= CORE_PLAYHEAD_TRACKS)
        return;
    core_playhead_pattern_ready(pattern);
    for (step = 0; step < CORE_PLAYHEAD_STEPS; step++) {
        uint8_t *l = lock_at(pattern, track, step);
        if (l)
            fill(l, 0xFFu, LOCK_BYTES);
    }
    write_header(pattern);
}

void core_playhead_track_clear(void *pattern, int track)
{
    if (!pattern || track < 0 || track >= CORE_PLAYHEAD_TRACKS)
        return;
    core_playhead_pattern_ready(pattern);
    track_defaults(pattern, track);
    core_playhead_lock_clear_track(pattern, track);
    write_header(pattern);
}

void core_playhead_base_copy(void *dst, int dst_track, const void *src, int src_track)
{
    uint8_t *d;
    const uint8_t *s;
    int i;

    if (!dst || !src || dst_track < 0 || dst_track >= CORE_PLAYHEAD_TRACKS ||
        src_track < 0 || src_track >= CORE_PLAYHEAD_TRACKS)
        return;
    core_playhead_pattern_ready(dst);
    core_playhead_pattern_ready((void *)src);
    d = base_of(dst);
    s = base_of(src);
    if (!d || !s)
        return;
    d += (uint32_t)dst_track * CORE_PLAYHEAD_PARAMS;
    s += (uint32_t)src_track * CORE_PLAYHEAD_PARAMS;
    for (i = 0; i < CORE_PLAYHEAD_PARAMS; i++)
        d[i] = s[i];
    write_header(dst);
}

void core_playhead_track_copy(void *dst, int dst_track, const void *src, int src_track)
{
    int step;

    if (!dst || !src || dst_track < 0 || dst_track >= CORE_PLAYHEAD_TRACKS ||
        src_track < 0 || src_track >= CORE_PLAYHEAD_TRACKS)
        return;
    core_playhead_pattern_ready(dst);
    core_playhead_pattern_ready((void *)src);
    core_playhead_base_copy(dst, dst_track, src, src_track);
    for (step = 0; step < CORE_PLAYHEAD_STEPS; step++) {
        const uint8_t *s = lock_at(src, src_track, step);
        uint8_t *d = lock_at(dst, dst_track, step);
        int i;
        if (!s || !d)
            continue;
        for (i = 0; i < (int)LOCK_BYTES; i++)
            d[i] = s[i];
    }
    write_header(dst);
}
