/* PoC stock row hooks: loader id map, row saver, and apply guard. */
        .text
        .globl  poc_id_map_entry, poc_save_rows_entry, poc_apply_entry

/* Stock loader id map (0x400DAE88(track, id)). */
poc_id_map_entry:
        addql   #4,%sp
        moveal  %sp,%a0
        movel   %a0@(8),%sp@-          /* id */
        movel   %a0@(4),%sp@-          /* track */
        jsr     poc_id_map
        addql   #8,%sp
        rts

/* Stock row saver (0x400DC804(storage, runtime)). */
poc_save_rows_entry:
        addql   #4,%sp
        moveal  %sp,%a0
        movel   %a0@(8),%sp@-          /* runtime */
        movel   %a0@(4),%sp@-          /* storage */
        jsr     poc_save_rows
        addql   #8,%sp
        rts

/* Stock apply entry (0x400D6916(track, voice, rows, kit, step)). */
poc_apply_entry:
        addql   #4,%sp
        moveal  %sp,%a0
        movel   %a0@(20),%sp@-         /* step */
        movel   %a0@(16),%sp@-         /* kit */
        movel   %a0@(12),%sp@-         /* rows */
        movel   %a0@(8),%sp@-          /* voice */
        movel   %a0@(4),%sp@-          /* track */
        jsr     poc_apply
        lea     %sp@(20),%sp
        lea     (-0x18,%sp),%sp        /* displaced lea */
        moveq   #0x47,%d0              /* displaced moveq */
        jmp     0x400d691c             /* stock movem and body */
