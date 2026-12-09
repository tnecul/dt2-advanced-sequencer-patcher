        .text
        .globl  core_setup_page_enc_if_entry

/* Page encoder interface (stock 0x400801a4): adjust the setup page object by
 * -4 and call the page encoder with the event. */
core_setup_page_enc_if_entry:
        subq.l  #4,4(%sp)
        movea.l %sp,%a0
        move.l  8(%a0),-(%sp)           /* event */
        move.l  4(%a0),-(%sp)           /* adjusted page */
        jsr     core_setup_page_enc
        lea     8(%sp),%sp
        rts
