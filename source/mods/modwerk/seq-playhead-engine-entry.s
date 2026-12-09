/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Advanced Sequencer: the stock audio and MIDI trig builder entries.
 *
 * Each builder is entered with (track, pattern, pattern-copy, step, event,
 * out-duration, out-offset).  The wrapper asks the engine for the physical
 * step to play and rebuilds the stock call with arg 4 replaced.  A builder
 * that returns -2 keeps the stock step; a negative result returns no event.
 *
 * The engine's C ABI is different from the stock builder's, so the wrapper
 * saves the registers, calls C, restores them, and enters the stock body
 * after its prologue.  A stack return label gives the stock body a normal
 * rts target and then drops the seven rebuilt arguments.
 */
        .text
        .globl  core_playhead_audio_entry
        .globl  core_playhead_midi_entry
        .globl  core_playhead_pattern_arm_entry

/* Replaces the stock `movel %d2,0x43165128` that queues a pattern cycle
 * boundary.  It performs the same write, arms the engine's reset and
 * restores every register.  The stock instruction after the site is an
 * unconditional branch, so the condition codes need no restore. */
core_playhead_pattern_arm_entry:
        move.l  %d2,0x43165128
        lea     -60(%sp),%sp
        movem.l %d0-%d7/%a0-%a6,(%sp)
        jsr     core_playhead_pattern_arm
        movem.l (%sp),%d0-%d7/%a0-%a6
        lea     60(%sp),%sp
        rts

core_playhead_audio_entry:
        movea.l %sp,%a0
        move.l  %d2,-(%sp)
        move.l  %d3,-(%sp)
        move.l  %d4,-(%sp)
        move.l  %d5,-(%sp)
        move.l  %d6,-(%sp)
        move.l  %d7,-(%sp)
        move.l  %a2,-(%sp)
        move.l  %a3,-(%sp)
        move.l  %a4,-(%sp)
        move.l  %a5,-(%sp)
        move.l  %a6,-(%sp)
        move.l  (%a0),-(%sp)            /* arg 3: caller return address */
        move.l  16(%a0),-(%sp)          /* arg 2: stock step */
        move.l  4(%a0),-(%sp)           /* arg 1: track */
        jsr     core_playhead_builder_step
        lea     12(%sp),%sp
        move.l  %d0,%d1
        move.l  (%sp)+,%a6
        move.l  (%sp)+,%a5
        move.l  (%sp)+,%a4
        move.l  (%sp)+,%a3
        move.l  (%sp)+,%a2
        move.l  (%sp)+,%d7
        move.l  (%sp)+,%d6
        move.l  (%sp)+,%d5
        move.l  (%sp)+,%d4
        move.l  (%sp)+,%d3
        move.l  (%sp)+,%d2
        move.l  %d1,%d0
        cmpi.l  #-2,%d0
        beq.s   2f
        tst.l   %d0
        bmi.s   1f
        move.l  %d0,%d1
        movea.l %sp,%a0
        move.l  0x1c(%a0),-(%sp)        /* arg 7 */
        move.l  0x18(%a0),-(%sp)        /* arg 6 */
        move.l  0x14(%a0),-(%sp)        /* arg 5 */
        move.l  %d1,-(%sp)              /* arg 4: resolved step */
        move.l  0x0c(%a0),-(%sp)        /* arg 3 */
        move.l  0x08(%a0),-(%sp)        /* arg 2 */
        move.l  0x04(%a0),-(%sp)        /* arg 1 */
        lea     core_playhead_audio_return,%a0
        move.l  %a0,-(%sp)
        lea     -0x34(%sp),%sp
        movem.l %d2-%d7/%a2-%a6,(%sp)
        jmp     0x400d698a
2:      lea     -0x34(%sp),%sp
        movem.l %d2-%d7/%a2-%a6,(%sp)
        jmp     0x400d698a
1:      clr.l   %d0
        rts

core_playhead_audio_return:
        lea     -60(%sp),%sp
        movem.l %d0-%d7/%a0-%a6,(%sp)
        move.l  %d0,-(%sp)
        jsr     core_playhead_builder_return_verdict
        addq.l  #4,%sp
        jsr     core_playhead_swing_restore
        movem.l (%sp),%d0-%d7/%a0-%a6
        lea     60(%sp),%sp
        lea     0x1c(%sp),%sp
        rts

core_playhead_midi_entry:
        movea.l %sp,%a0
        move.l  %d2,-(%sp)
        move.l  %d3,-(%sp)
        move.l  %d4,-(%sp)
        move.l  %d5,-(%sp)
        move.l  %d6,-(%sp)
        move.l  %d7,-(%sp)
        move.l  %a2,-(%sp)
        move.l  %a3,-(%sp)
        move.l  %a4,-(%sp)
        move.l  %a5,-(%sp)
        move.l  %a6,-(%sp)
        move.l  (%a0),-(%sp)
        move.l  16(%a0),-(%sp)
        move.l  4(%a0),-(%sp)
        jsr     core_playhead_builder_step
        lea     12(%sp),%sp
        move.l  %d0,%d1
        move.l  (%sp)+,%a6
        move.l  (%sp)+,%a5
        move.l  (%sp)+,%a4
        move.l  (%sp)+,%a3
        move.l  (%sp)+,%a2
        move.l  (%sp)+,%d7
        move.l  (%sp)+,%d6
        move.l  (%sp)+,%d5
        move.l  (%sp)+,%d4
        move.l  (%sp)+,%d3
        move.l  (%sp)+,%d2
        move.l  %d1,%d0
        cmpi.l  #-2,%d0
        beq.s   2f
        tst.l   %d0
        bmi.s   1f
        move.l  %d0,%d1
        movea.l %sp,%a0
        move.l  0x1c(%a0),-(%sp)
        move.l  0x18(%a0),-(%sp)
        move.l  0x14(%a0),-(%sp)
        move.l  %d1,-(%sp)
        move.l  0x0c(%a0),-(%sp)
        move.l  0x08(%a0),-(%sp)
        move.l  0x04(%a0),-(%sp)
        lea     core_playhead_midi_return,%a0
        move.l  %a0,-(%sp)
        lea     -0x34(%sp),%sp
        movem.l %d2-%d7/%a2-%a6,(%sp)
        jmp     0x400d6e90
2:      lea     -0x34(%sp),%sp
        movem.l %d2-%d7/%a2-%a6,(%sp)
        jmp     0x400d6e90
1:      clr.l   %d0
        rts

core_playhead_midi_return:
        lea     -60(%sp),%sp
        movem.l %d0-%d7/%a0-%a6,(%sp)
        move.l  %d0,-(%sp)
        jsr     core_playhead_builder_return_verdict
        addq.l  #4,%sp
        jsr     core_playhead_swing_restore
        movem.l (%sp),%d0-%d7/%a0-%a6
        lea     60(%sp),%sp
        lea     0x1c(%sp),%sp
        rts
