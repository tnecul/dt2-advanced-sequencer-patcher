#include <stdint.h>

extern void core_playhead_enable(int on);
extern void core_playhead_engine_enable(int on);
extern void core_playhead_storage_enable(int on);
extern void core_playhead_stop(void);
extern void core_playhead_play(void);
extern void core_playhead_transport_tick(void);
extern void core_playhead_gc_locks(void);

#define KEYCODE ((int (*)(void *))0x40114984u)
#define KEYDOWN ((int (*)(void *))0x401149DCu)
#define KEY_STOP 21
#define KEY_PLAY 20

void asq_enable_tick(void *ctrl)
{
    (void)ctrl;
    core_playhead_enable(1);
    core_playhead_engine_enable(1);
    core_playhead_storage_enable(1);
    core_playhead_transport_tick();
    core_playhead_gc_locks();
}

int asq_enable_key(void *brain, void *event)
{
    (void)brain;
    core_playhead_enable(1);
    core_playhead_engine_enable(1);
    core_playhead_storage_enable(1);
    if (event && KEYDOWN(event)) {
        int code = KEYCODE(event);

        if (code == KEY_STOP)
            core_playhead_stop();
        else if (code == KEY_PLAY)
            core_playhead_play();
    }
    return 0;
}
