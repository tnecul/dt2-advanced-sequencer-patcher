/* SPDX-License-Identifier: GPL-2.0-or-later */
/* NOT BUILT.  This is the old combined entry file.  The current base uses
 * poc-block-entry.s for the pattern init/loader hooks and
 * seq-playhead-engine-entry.s for the audio/MIDI builders.  Kept only as
 * history; it does not link against the current engine. */
/* Advanced Sequencer: step-data initializer hook.
 *
 * FUN_400e5cdc(step_data) fills a pattern's 8,192 step-value rows with 0xff
 * and resets the index/free-list/bitmap. It runs on project/pattern creation,
 * pattern clear and a failed pattern load. After it returns, initialize or
 * reserve the Playhead block so the stock row fill cannot erase it and the
 * reserved bitmap bits are never handed to the stock allocator.
 *
 * The stock entry's first eight bytes are
 *       move.l %a2,-(%sp)
 *       move.l #0x2000,%d0
 * The wrapper copies the caller's step-data argument, rebuilds those two
 * instructions and jumps to entry+8. The return trampoline converts the
 * step-data pointer to the pattern base and calls the C initializer.
 */
        .text
        .globl  core_playhead_pattern_init_entry
        .globl  core_playhead_pattern_init_return
        .globl  core_playhead_loader_copy_entry
        .globl  core_playhead_loader_entry
        .globl  core_playhead_stop_entry
        .globl  core_playhead_preview_entry
        .globl  core_playhead_preview_frame_entry
        .globl  core_playhead_step_entry
        .globl  core_playhead_audio_entry
        .globl  core_playhead_audio_return
        .globl  core_playhead_midi_entry
        .globl  core_playhead_midi_return
        .globl  core_setup_page_enc_if_entry

/* Inactive-track preview (stock 0x400d7244). In PER TRACK the stock audition
 * can leave a sustained/retriggered note when the selection changes. Skip the
 * whole preview function while the Playhead engine is active; PER PATTERN
 * keeps the stock audition. */
core_playhead_preview_entry:
        jsr     core_playhead_preview_skip
        tst.l   %d0
        bne.s   1f
        lea     -0x50(%sp),%sp
        moveq   #0xf,%d0
        jmp     0x400d724a
1:      rts

/* Track preview frame (stock 0x4004335c): updates the selected track's live
 * preview voice every UI frame. Skip it in PER TRACK; the stock preview voice
 * can otherwise retrigger the current trig at the step rate. */
core_playhead_preview_frame_entry:
        jsr     core_playhead_preview_skip
        tst.l   %d0
        bne.s   1f
        lea     -0x10(%sp),%sp
        movem.l %d2-%d3/%a2-%a3,(%sp)
        jmp     0x40043364
1:      rts

/* STOP key path (stock 0x4011f390): clear the Playhead latches, then run the
 * stock stop routine with its original arguments and return address. */
core_playhead_stop_entry:
        jsr     core_playhead_stop
        jmp     0x400d7988

/* Page encoder interface (stock 0x400801a4): adjust the object pointer by -4
 * and call the setup page encoder with the event. */
core_setup_page_enc_if_entry:
        subq.l  #4,4(%sp)
        movea.l %sp,%a0
        move.l  8(%a0),-(%sp)           /* event */
        move.l  4(%a0),-(%sp)           /* adjusted page */
        jsr     core_setup_page_enc
        lea     8(%sp),%sp
        rts

/* Step-row copy inside the stock loader (stock 0x400dc460). The caller has
 * already pushed the copy length, source and destination. Run the stock copy,
 * then let the C pre-hook move live stock rows out of the Playhead tail and
 * stage a saved Playhead block. The loader's own argument cleanup still runs
 * after the stock code resumes, so leave its arguments on the stack. */
core_playhead_loader_copy_entry:
        jsr     0x40136388              /* stock row copy, same arguments */
        move.l  %d2,-(%sp)
        move.l  %a2,-(%sp)
        move.l  %a2,-(%sp)              /* C argument: destination row pool */
        jsr     core_playhead_loader_pre
        addq.l  #4,%sp
        move.l  (%sp)+,%a2
        move.l  (%sp)+,%d2
        move.l  %a2,%d2                 /* scan the compacted destination rows */
        jmp     0x400dc466

/* Pattern load (stock 0x400dc7b0): the stock step-value loader has returned
 * with its verdict in D0 and its step-data argument still in D3. Drop the two
 * arguments, reserve the Playhead block when the load succeeded, then take the
 * stock success or failure branch. The failure branch calls the stock row
 * initializer, which the pattern-init wrapper above already handles. */
core_playhead_loader_entry:
        addq.l  #8,%sp                  /* pop the loader's two arguments */
        move.l  %d0,-(%sp)              /* verdict, pushed first */
        move.l  %d3,-(%sp)              /* step-data pointer, arg 1 */
        jsr     core_playhead_loader_post
        addq.l  #4,%sp                  /* drop the step-data pointer */
        move.l  (%sp)+,%d0              /* restore the loader verdict */
        tst.b   %d0
        beq.s   1f
        jmp     0x400dc7c0              /* loaded */
1:      jmp     0x400dc7b6              /* failed: stock initializer */

/* Vector-121 pre-step (stock 0x400d7b9a). The site is a jsr: drop its return
 * address, run the Playhead pre-step, then replay the displaced move and
 * continue the stock handler. */
core_playhead_step_entry:
        addq.l  #4,%sp
        jsr     core_playhead_step_pre
        move.l  #0xfdffffff,%d0
        jmp     0x400d7ba0

/* Audio trig builder (stock 0x400d6982). Ask the engine which physical step
 * to play; a negative answer suppresses the builder for this native step.
 * Otherwise rebuild the stock prologue with arg 4 replaced and continue at
 * the stock body. The return trampoline hands the builder verdict and the
 * original arguments to the engine after the stock body has run. */
core_playhead_audio_entry:
        /* DIAGNOSTIC AD49: substitute the resolved step and preserve every
         * callee-saved register across the C resolve call. */
        movea.l %sp,%a0
        move.l  (%a0),core_playhead_call_return
        lea     core_playhead_call_args,%a1
        move.l  4(%a0),(%a1)+
        move.l  8(%a0),(%a1)+
        move.l  12(%a0),(%a1)+
        move.l  16(%a0),(%a1)+
        move.l  20(%a0),(%a1)+
        move.l  24(%a0),(%a1)+
        move.l  28(%a0),(%a1)+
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
        move.l  16(%a0),-(%sp)          /* arg 2: stock step, pushed first */
        move.l  4(%a0),-(%sp)           /* arg 1: track */
        jsr     core_playhead_builder_step
        addq.l  #8,%sp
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
        move.l  %d0,-(%sp)              /* save the stock builder's event pointer */
        move.l  %d0,-(%sp)              /* verdict */
        jsr     core_playhead_builder_return_verdict
        addq.l  #4,%sp
        move.l  (%sp)+,%d0              /* return the stock event pointer */
        lea     0x1c(%sp),%sp
        rts

/* MIDI trig builder (stock 0x400d6e88), same contract. */
core_playhead_midi_entry:
        /* DIAGNOSTIC AD49: same register preservation as the audio entry. */
        movea.l %sp,%a0
        move.l  (%a0),core_playhead_call_return
        lea     core_playhead_call_args,%a1
        move.l  4(%a0),(%a1)+
        move.l  8(%a0),(%a1)+
        move.l  12(%a0),(%a1)+
        move.l  16(%a0),(%a1)+
        move.l  20(%a0),(%a1)+
        move.l  24(%a0),(%a1)+
        move.l  28(%a0),(%a1)+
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
        move.l  16(%a0),-(%sp)          /* arg 2: stock step, pushed first */
        move.l  4(%a0),-(%sp)           /* arg 1: track */
        jsr     core_playhead_builder_step
        addq.l  #8,%sp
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
        move.l  %d0,-(%sp)
        move.l  %d0,-(%sp)
        jsr     core_playhead_builder_return_verdict
        addq.l  #4,%sp
        move.l  (%sp)+,%d0
        lea     0x1c(%sp),%sp
        rts

core_playhead_pattern_init_entry:
        move.l  4(%sp),-(%sp)           /* copy the step-data argument */
        lea     core_playhead_pattern_init_return,%a0
        move.l  %a0,-(%sp)
        move.l  %a2,-(%sp)              /* displaced prologue */
        move.l  #0x2000,%d0
        jmp     0x400e5ce4

core_playhead_pattern_init_return:
        move.l  (%sp),%a0               /* copied step-data pointer */
        lea     -24(%sp),%sp
        movem.l %d0-%d2/%a0-%a2,(%sp)
        suba.l  #0x6a50,%a0             /* step data -> pattern base */
        move.l  %a0,-(%sp)
        jsr     core_playhead_pattern_init
        addq.l  #4,%sp
        movem.l (%sp),%d0-%d2/%a0-%a2
        lea     24(%sp),%sp
        addq.l  #4,%sp                  /* drop the copied argument */
        rts
