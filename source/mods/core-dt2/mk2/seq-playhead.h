/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Advanced Sequencer: per-pattern Playhead base values and Playhead Locks.
 *
 * The block lives in the last 2,072 slots of the pattern's 6-byte step-value
 * pool. It is part of the pattern, so the stock pattern save, load, copy,
 * paste, clear and project save/load carry it without a new file section.
 * The loader trampoline moves live stock rows out of the reserved tail before
 * the stock row scan and the reserved bitmap bits are cleared, so the stock
 * allocator never reuses the block.
 *
 * Block address: pattern + 0xf9c0, size 0x3090.
 * Layout:
 *   0x000  16  header: 'ASQ1', version, header size, block size, CRC32
 *   0x010 128  base table: 16 tracks x 8 bytes
 *   0x090 12288 locks: 16 tracks x 128 steps x 6 bytes
 *   0x3090     end (the step index table follows)
 */
#ifndef MODWERK_DT2_SEQ_PLAYHEAD_H
#define MODWERK_DT2_SEQ_PLAYHEAD_H

#include <stdint.h>

#define CORE_PLAYHEAD_TRACKS 16
#define CORE_PLAYHEAD_STEPS 128
#define CORE_PLAYHEAD_PARAMS 8

#define CORE_PLAYHEAD_PARAM_DIRECTION 0
#define CORE_PLAYHEAD_PARAM_OFFSET 1
#define CORE_PLAYHEAD_PARAM_WINDOW 2
#define CORE_PLAYHEAD_PARAM_RESET 3
#define CORE_PLAYHEAD_PARAM_PARAM 4
#define CORE_PLAYHEAD_PARAM_STRIDE 5
#define CORE_PLAYHEAD_PARAM_DIV 6
#define CORE_PLAYHEAD_PARAM_SWING 7

/* Getter result when a value is absent or the arguments are invalid. */
#define CORE_PLAYHEAD_NONE (-1000)

/* Version 3 is the proven block layout.  The algorithm values are packed
 * into spare bits of the existing base bytes, so the block size and location
 * stay exactly as they were before PARAM. */
#define CORE_PLAYHEAD_BLOCK_VERSION 3

#define CORE_PLAYHEAD_DIRECTION_FWD 0
#define CORE_PLAYHEAD_DIRECTION_REV 1
#define CORE_PLAYHEAD_DIRECTION_PEN 2
#define CORE_PLAYHEAD_DIRECTION_BRN 3
#define CORE_PLAYHEAD_DIRECTION_RND 4
#define CORE_PLAYHEAD_DIRECTION_SHUFFLE 5
#define CORE_PLAYHEAD_DIRECTION_COUNT 6

#define CORE_PLAYHEAD_RESET_PTN_RST 0
#define CORE_PLAYHEAD_RESET_PTN_CHG 1
#define CORE_PLAYHEAD_RESET_FREE 2

/* DIV is a clock divider of the Playhead route against the stock step.
 * OFF is the stock 1:1 rate; /3 is the slowest.  The stored values 0..3 keep
 * their old meanings so existing blocks stay valid; /3 uses the spare DIV
 * bit. */
#define CORE_PLAYHEAD_DIV_25 0
#define CORE_PLAYHEAD_DIV_2 1
#define CORE_PLAYHEAD_DIV_15 2
#define CORE_PLAYHEAD_DIV_OFF 3
#define CORE_PLAYHEAD_DIV_1 CORE_PLAYHEAD_DIV_OFF
#define CORE_PLAYHEAD_DIV_3 4
#define CORE_PLAYHEAD_DIV_MAX CORE_PLAYHEAD_DIV_3

/* SWING is OFF (0) or the stock raw amount 1..30 (51..80%). */
#define CORE_PLAYHEAD_SWING_OFF 0
#define CORE_PLAYHEAD_SWING_MIN 1
#define CORE_PLAYHEAD_SWING_MAX 30

/* STRIDE is a route distance; 1 is normal. 0 is never stored. */
#define CORE_PLAYHEAD_STRIDE_OFF 1
#define CORE_PLAYHEAD_STRIDE_MIN 1
#define CORE_PLAYHEAD_STRIDE_MAX 127

/* PARAM is the direction-specific algorithm control.  Its range and meaning
 * are selected by DIRECTION; values are stored per track and direction. */
#define CORE_PLAYHEAD_ALGO_OFF 0
#define CORE_PLAYHEAD_ALGO_MAX 100

/* WINDOW is FULL (0) or 2..length-1, a contiguous run starting at OFFSET.
 * 1 is not offered (a one-step hold); length is the same as FULL.  Stored
 * values are not rewritten on a length change; readers clamp them. */
#define CORE_PLAYHEAD_WINDOW_FULL 0

/* Test-only base seed override; the emulator harness writes this before the
 * Playhead engine initializes. Normal builds keep the compile-time value. */
extern volatile uint32_t core_playhead_base_seed;

/* The module enables the Playhead engine and page; with the module removed
 * the base keeps the block but every stock path runs unchanged. */
extern volatile uint8_t core_playhead_enabled;
void core_playhead_enable(int on);

/* The base carries the storage hooks. Until the engine package turns storage
 * on, a pattern without a saved block is left exactly as stock built it. */
extern volatile uint8_t core_playhead_storage_on;
void core_playhead_storage_enable(int on);

/* The page and storage can run while the sequencer engine stays off. */
extern volatile uint8_t core_playhead_engine_on;
void core_playhead_engine_enable(int on);
void core_playhead_stop(void);
void core_playhead_play(void);
void core_playhead_transport_tick(void);
/* Called from the stock pattern-boundary queue write. */
void core_playhead_pattern_arm(void);

/* Validate, reserve or initialize every pattern in the active project. */
void core_playhead_init_all(void);

/* Validate, reserve or initialize one pattern. */
void core_playhead_pattern_ready(void *pattern);

/* Write defaults and reserve the block (used by pattern clear/create). */
void core_playhead_pattern_init(void *pattern);

/* Clear the reserved bitmap bits without changing the block data. */
void core_playhead_pattern_reserve(void *pattern);

/* Recompute the block checksum after a batch of edits. */
void core_playhead_commit(void *pattern);

/* 1 when the header and checksum are valid. */
int core_playhead_valid(const void *pattern);

/* Base values. Return the decoded value, or CORE_PLAYHEAD_NONE on a bad
 * argument or block. SWING is OFF or the stock raw amount 1..30. */
int core_playhead_base_get(const void *pattern, int track, int param);
int core_playhead_base_set(void *pattern, int track, int param, int value);

/* Direction-specific algorithm parameter, stored per track and direction. */
int core_playhead_algo_default(int direction);
int core_playhead_algo_get(const void *pattern, int track, int direction);
int core_playhead_algo_set(void *pattern, int track, int direction, int value);

/* Per-step Playhead Locks. Return the decoded value, or CORE_PLAYHEAD_NONE
 * when absent or invalid. */
int core_playhead_lock_get(const void *pattern, int track, int step, int param);
int core_playhead_lock_set(void *pattern, int track, int step, int param, int value);
int core_playhead_lock_clear(void *pattern, int track, int step, int param);

/* Rotate one track's locks with the stock FUNC+LEFT/RIGHT trig move. */
void core_playhead_move_locks(void *pattern, int track, int dir, int len);

/* Whole step / whole track operations (trig delete, CLEAR LOCKS, track clear). */
void core_playhead_lock_clear_step(void *pattern, int track, int step);
void core_playhead_lock_clear_track(void *pattern, int track);
void core_playhead_track_clear(void *pattern, int track);

/* Base-value copy for PAGE copy/paste; the full track copy also copies locks. */
void core_playhead_base_copy(void *dst, int dst_track, const void *src, int src_track);
void core_playhead_track_copy(void *dst, int dst_track, const void *src, int src_track);

/* The active pattern pointer, or 0. */
void *core_playhead_active_pattern(void);

/* The physical step the grid playhead should show for a track, or -1 when the
 * stock position should be used. */
int core_playhead_display_step_at(int track, int native);

/* The cached sounding physical step for a track, or -1 before the first build.
 * Follows the engine phase across a stock pattern reset. */
int core_playhead_display_step(int track);

/* Replacement for the stock grid display-step getter. */
int core_playhead_grid_step(int track);

/* Drop direction locks whose step no longer holds a trig. Sweeps one track
 * per call so the stock grid can remove trigs without leaving stale locks. */
void core_playhead_gc_locks(void);

/* Stock red grid playhead: map the stock 0..15 step through the stock LED
 * table after replacing it with the Playhead display step when active. */
int core_playhead_grid_map(int step);

/* Playhead engine hooks (called from the base wrappers).  CALLER is the
 * stock builder's return address: FUN_400d7244 is the preview builder and
 * FUN_400d7b92 is the live step handler. */
int core_playhead_builder_step(int track, int stock_step, uint32_t caller);

/* Stock swing hook.  The getter is not patched in this build; the engine
 * temporarily writes the pattern's global swing byte around the stock
 * builder and the builder return restores it. */
int core_playhead_stock_swing_getter(void);
void core_playhead_swing_end(void);
void core_playhead_swing_restore(void);

#endif
