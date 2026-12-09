/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Advanced Sequencer: the installed Playhead grid display hook.
 *
 * The stock grid still decides which LED is the playhead and which page it
 * belongs to.  The engine feeds the stock display-step cache through
 * core_playhead_grid_step(); this hook stays as a pass-through for the base
 * sites that already redirect the stock step -> logical-LED table.
 */
#include <stdint.h>

#include "mk2/core.h"
#include "mk2/seq-playhead.h"

#define GRIDMAP ((int (*)(int))0x400309F6u)

int core_playhead_grid_map(int step)
{
    return GRIDMAP(step);
}
