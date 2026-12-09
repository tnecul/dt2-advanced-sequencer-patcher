/* Playhead block loader/pattern-init entries for stage 1b. */
        .text
        .globl  core_playhead_loader_copy_entry
        .globl  core_playhead_loader_entry
        .globl  core_playhead_pattern_init_entry
        .globl  core_playhead_pattern_init_return

core_playhead_loader_copy_entry:
        jsr     0x40136388
        move.l  %d2,-(%sp)
        move.l  %a2,-(%sp)
        move.l  %a2,-(%sp)
        jsr     core_playhead_loader_pre
        addq.l  #4,%sp
        move.l  (%sp)+,%a2
        move.l  (%sp)+,%d2
        move.l  %a2,%d2
        jmp     0x400dc466

core_playhead_loader_entry:
        addq.l  #8,%sp
        move.l  %d0,-(%sp)
        move.l  %d3,-(%sp)
        jsr     core_playhead_loader_post
        addq.l  #4,%sp
        move.l  (%sp)+,%d0
        tst.b   %d0
        beq.s   1f
        jmp     0x400dc7c0
1:      jmp     0x400dc7b6

core_playhead_pattern_init_entry:
        move.l  4(%sp),-(%sp)
        lea     core_playhead_pattern_init_return,%a0
        move.l  %a0,-(%sp)
        move.l  %a2,-(%sp)
        move.l  #0x2000,%d0
        jmp     0x400e5ce4

core_playhead_pattern_init_return:
        move.l  (%sp),%a0
        lea     -24(%sp),%sp
        movem.l %d0-%d2/%a0-%a2,(%sp)
        suba.l  #0x6a50,%a0
        move.l  %a0,-(%sp)
        jsr     core_playhead_pattern_init
        addq.l  #4,%sp
        movem.l (%sp),%d0-%d2/%a0-%a2
        lea     24(%sp),%sp
        addq.l  #4,%sp
        rts
