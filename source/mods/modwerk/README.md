# Proposed Digitakt II sequencer note hook

> **RC2 note (2026-11-18, later):** the baseline is now
> `dt2-core11-native-p-locks-rc2.syx` (image SHA-256 `8185747f…`, base
> `3d42c1b6…`, 45 sites — one over RC1: the UI track-length accessor
> `0x40054a6c`). Four ownership rules from the RC1 hardware survey: the
> saved base LENGTH is the editable boundary on every screen (the accessor
> override; the p-lock drives only the playhead); a lock row is never
> written during the push event — the E/F push captures the steps and the
> tick writes the values, because the in-event write ate the held trig's
> physical release and jammed the transport keys as the held-trig combos;
> the LENGTH/SPEED latch rides the trig builder's return value (the
> condition/probability verdict) instead of the builder's head and the
> position-0 wraps; and the push feedback (the inverted-value box and the
> red PAGE LED) drops within one UI cycle of the push. The full record,
> emulator matrix and hardware checklist:
> `digitakt2-research/docs/handoffs/stage-04-native-p-locks-rc2.md`.

> **RC1 note (2026-11-18, superseded):** the LENGTH/SPEED behaviour below
> then shipped as the release candidate `dt2-core11-native-p-locks-rc1.syx`
> (image SHA-256 `1c551cc2…`, base `0289baaf…`). Three ownership rules were
> corrected after the v2 hardware survey: the base never rewrites event
> flags (the stock input task's bit2 double-tap marker must reach the grid
> untouched — v2's bit3 "repeat marking" broke the one-press delete);
> stock owns the whole release lifecycle (quick tap deletes, a real hold
> keeps — the base no longer consumes releases); and a lock row is never
> cleared through the stock writer while stock's hold is live (the E/F
> push captures the held steps and the tick clears the rows once the hold
> ends — clearing them live was the UI freeze the hardware survey called
> S13). Chord keys pressed during a hold stay on the page and never reach
> the stock grid; their steps are derived for authoring and removal.

## PAGE SETUP record grid

`SEQUENCER PAGE SETUP` stock has two ways to reach the 16 step LEDs: its own length bar, or, while live recording is engaged, the stock grid underneath it. The page's trig keys likewise either run its length quick-set or are left to the stock sequencer. Opening the page also increments the sequencer's record-view count (`seq+0x26c`), which clears `seq+0x269`; in that state the transport's `RECORD` handler does nothing and the page cannot arm the grid.

The base keeps the stock record view live while the page is open and teaches the page's own two checks the armed record mode:

| Site | Stock | Base |
| --- | --- | --- |
| `0x400801ac` | the page's record-view suspend (`jsr` to the count) | `rts`, so opening the page does not clear the stock record state |
| `0x40080e6a` | the page's trig-key record check | `jsr core_page_rec_check` |
| `0x40080242` | the page's LED-bar record check | `jsr core_page_rec_check` |

`core_page_rec_check` (`seq-page.c`) returns true for the stock live-record flags (`seq+0x2b5`/`+0x2b6`) or for the armed grid record mode (`seq+0x269 && seq+0x270`). With it, `RECORD` on the page runs the stock transport handler: LED 9 lights, `seq+0x270` toggles, and the page's trig keys reach the stock sequencer view. The page's 16-LED bar is skipped while armed, so the stock grid shows the pattern and playhead; with `RECORD` off the bar and the stock length quick-set return. The base adds no grid, key path or LED layer.

The emulator check uses the linked image `03e5efb2a60166dfa1c711b9afc37623b683456bbd180f95e07082df7e4cbd59` (CF ready at `1,188,485,675`, `8,560` DSP frames, zero missing blocks) and its ready snapshot `dt2-core11-stage3-1`: the page opens stock with `LENGTH 16/16` and the 16-LED bar; `RECORD` lights LED 9 and reveals the stock grid; `TRIG 1`, `TRIG 5` and `TRIG 9` write `0x0381` at steps 1, 5 and 9 and light LEDs 25, 29 and 33; `PLAY` shows the playhead (`0x71` on LED 25); `RECORD` off restores the bar and leaves the trigs; a trig with `RECORD` off still runs the page's quick-set (`LENGTH 16/16` to `2/16`) and leaves the pattern unchanged; closing and reopening the page, changing the pattern with `PTN` + trig, PER PATTERN and PER TRACK, and opening the page with `RECORD` already armed keep a consistent record state; the main TRIG page still places and removes trigs. No hardware run exists yet.

## Track LENGTH/SPEED locks

`seq-lock.c` owns the track LENGTH/SPEED P-locks and the native PAGE SETUP
LENGTH/SPEED UI. The reserved storage IDs 77/78 are the runtime map slots
69/70; the rows, map and per-step counts are the native ones
(`pattern + 0x17e50`, map `+0x50a0`, counts `+0x5510`). The base sites:

| Site | Stock | Base |
| --- | --- | --- |
| `0x400dc680` | loader accepts IDs 0..76 | 0..78 |
| `0x400daea2` | map bound 76 | 78 |
| `0x400daeba` | track table lookup and `D2` pop | `jmp core_lock_map`: 77/78 -> 69/70, then the stock lookup/D2 pop |
| `0x400dc856` | track reverse lookup and `move.b` | `jsr core_lock_save`: 69/70 -> 77/78, stock `move.b`, returns after it |
| `0x400d696e`, `0x400d6e76` | audio/MIDI apply loops 71 slots | 69 slots (0..68) |
| `0x400d6982`, `0x400d6e88` | audio/MIDI trig builder prologue | entry wrapper |
| `0x401fb9c8` | page key vtable | `core_lock_page_key` |
| `0x401fba7c` | page LED vtable | `core_lock_page_led` |
| `0x401fba04`, `0x401fba1c` | page encoder vtable/interface | `core_lock_page_enc_entry` / `core_lock_page_enc_if_entry` |
| `0x40113dc8` | stock text renderer | native inverted-value flag for the held lock |
| `0x4007f83c`, `0x4007fc72` | page LENGTH/SPEED getters | saved base, or the held lock value |
| `0x400d7b9a` | vector-121 step prologue | LENGTH latch reset and step-0 apply |
| `0x400dc894`, `0x400dc944` | stock pattern saver entry/epilogue | swap the saved base around the save |

The API is `mk2/seq-lock.h`: `core_track_lock_set/get/clear/step`,
`core_track_value_get`, `core_track_page_track` and
`core_track_lock_ui_enable`. SET writes the native map/row/count; CLEAR writes
-1 and refreshes the count; STEP reads the lock (or the base), clamps and clears
when it reaches the base.

Lifecycle:

- **SPEED** is per stock trig-builder call: save the field, write the lock, run
  the builder, restore.
- **LENGTH** is latched: the lock is written at its trig and stays until
  another LENGTH lock, the stock pattern RESET wrap to 0, that track's position
  0, or STOP. The saved base is kept in RAM, is what the page getters show and
  is what the stock saver writes. A manual edit without a held trig becomes the
  new base and cancels that track's latch.

The page UI is fully native while the facility is enabled:

- page key: trig keys and PAGE go to the stock grid handler; PER TRACK trig
  keys are consumed for the held-preview/lock path, PER PATTERN trig keys stay
  stock;
- page LED: the stock grid painter while REC is armed, else the stock page bar;
- page encoder: the stock page dispatcher runs, then the base delta is turned
  into a lock row and the base is restored;
- text: the page's LENGTH/SPEED value calls get the stock invert-box flag when
  the held trig carries that lock;
- getters: saved base while playing, held lock while a trig is held;
- trig delete: after the stock grid removes a trig, its LENGTH/SPEED rows are
  cleared in the same press.

The final image `dt2-core11-native-p-locks.syx` (SHA-256
`248958396bca91e83b2bd11f96811149896f20b37dc4f079d9c321908adbcfe7`) was
cold-loaded in the zero-DSP emulator. The page frame without a lock is
`19e4e86baa6bd3b9`; the held native inverted-box frame is
`d16e7e72d940a3f7` (the same hash as the old SK01 native P-lock frame); the
lock rows are 69/70 with the page base staying 16/2; deleting the trig in one
press clears step word, rows, map and count. LENGTH becomes 15 at the step and
returns to 16 at position 0 and on a forced stop signal. The emulator did not
stop playback from the STOP key after a lock edit; that is the first hardware
check.

## Playback grid prototype

`ev_seq_grid` observes the audio constructor before stock tests for a trig. It uses the existing playback detour and returns immediately when the collection is empty. The callback receives the originating pattern, track and step plus four adjacent deadlines in stock musical time. The base derives these from the stock tick, lookahead, speed table and per-step swing flags. The callback is read-only.

The prototype covers ordinary audio tracks during playback. On initial PLAY, the existing queue bridge publishes step zero when stock created an audio source event. It skips mapped and Euclidean tracks and non-pattern sources. The stock constructor chooses which pattern supplies a step during a pattern switch. The four read-only callbacks run in subscription order in the sequencer context. The collection uses an Elekloader symbol.

Digikit `d6de4d0` reported 50 windows at swung 2× and 26 at straight 1×, including the PLAY source and rests. All 40 captured playback notes matched their grid onset. The empty, observer and renderer builds preserved the stock relative queue deadlines in the swung 2× fixture. The renderer used the Chord Arp engine at 1/32 and generated 174 checked note requests. It submitted no events. The renderer image SHA-256 was `570640af06a9fa642badb5c7515bb911df98da467720e25a326d6f0fe1010190`.

## Audio phrase proposal

```c
void observe(const struct dt2_seq_grid_window *window);
uint32_t phrase(const struct dt2_seq_grid_window *window, uint32_t pitch,
                uint32_t velocity, struct dt2_seq_phrase_note *notes);
```

`ev_seq_grid` observes the existing PLAY and audio constructor bridges listed below. `ev_seq_audio_phrase` runs at the existing PLAY bridge and at the stock audio submission call on OS 1.17, address `0x400d82f8`, one instruction and six bytes, SHA-256 `74cb3c143b6a825d695e48fbac2bca8e5ce59700baca9721a368828f7bbba81e`. Both collections run synchronously on stock sequencer deadlines. Chord Arp's private diagnostic now subscribes to the draft collections. The existing Euclidean pitch callback keeps its current interface and path.

The base calls up to four phrase subscribers in subscription order. Zero passes the source through to the next subscriber. A return of `DT2_SEQ_PHRASE_REST` consumes the source trig. A valid count from one to eight requests replacement with bounded note-on and release pairs. The first valid request owns the source. Invalid requests pass through and an allocation refusal preserves stock. The base reserves queue space and event records before committing. The module never sees a stock queue pointer or takes ownership of an event record.

Ordinary trigs use the stock pitch and velocity fields, including explicit per-trig values. Initial PLAY can replace a source whose startup payload is empty. The base allocates its own payload for those generated notes. Microtimed trigs, MIDI, and playback through source rests fall back to stock. The empty collection takes the stock submission path.

Digikit fixtures exercised PLAY and subsequent loops, two concurrent tracks, 2× swing, stock tempo nudging, STOP, mute and pattern changes. At simultaneous pressure on all 16 tracks, six received complete eight-hit phrases at each tested window and ten retained their stock trigs. Hardware qualification of this proposal remains open.

## Pitch callback

`ev_seq_note` is a pitch-only callback for the OS 1.17 sequencer. The base calls it after stock constructs the note and before the event enters the stock queue. PLAY and subsequent steps use the same callback contract. The base passes the pattern that generated the note, the sounding track, the stock step, root and a twelve-bit scale mask relative to that root. The base sets `DT2_SEQ_NOTE_EUCLIDEAN` for the verified Euclidean event shape on the audio path.

Subscribers receive a read-only context and the current pitch. The linker orders the callbacks by subscription order. Each receives the previous callback's accepted result. A result outside 0–127 retains the current pitch. There are four slots, and an empty collection preserves the incoming pitch. The dispatcher does no allocation or timing work and changes no pattern records.

The [base recipe](../base.json) builds this draft beside the unchanged imported core. `seq-note-entry.s` bridges the PLAY queue and the audio note constructor used during playback. It preserves the stock arguments and continuation at each site. The constructor receives the pattern for the queued note before the active-pattern pointer switches. `seq-note-bridge.c` validates the event and pattern pools and constructs the callback context. It passes through events with a stock trig override index, since stock sources those notes from the override record. The public interface awaits review.

The bridge uses the OS 1.17 regions below. The scale rows are read in place using the stock keyboard predicate's layout. The bridge does not ship a copy of that data.

| Region | Address | Length | SHA-256 |
| --- | --- | --- | --- |
| PLAY queue call and stack cleanup | `0x400d6632` | 3 instructions, 6 bytes | `99ffb4255cee5ce97ab12b419a0363d57b6cec99f924416364629a96d93a8f0e` |
| Audio step constructor arguments and call | `0x400d81fc` | 3 instructions, 8 bytes | `51280ae0eb20244d34b609595a75a5a3f34301c01e6e27eed44875d43075d7a4` |
| Stock scale membership rows | `0x402258c4` | 35 rows, 455 bytes | `7c99f5c1ce7e99dfd6a514304e08d982a58d7b85aa9c1f8de88dd9c5d6d01adc` |

Local Windows C11 checks exercised empty and full subscriber collections. They verified the eight-byte context layout on the host, callback order, handling of invalid pitches, and that pitch zero is accepted. The firmware bridge and target ABI still need a ColdFire build and emulator verification.

The Windows C dispatcher also ran through a host-side digikit probe on stock Digitakt II OS 1.17. With no subscribers, all 18,636 captured frame headers after the playback anchor matched stock byte for byte. With a test subscriber, the F Mixolydian reroll changed pitches, repeated across loops, and preserved the timing of all 61 note-ons and 37 note-offs. The F-sharp Mixolydian fixture quantized F5 to E5 with all 22 note event times preserved. With a live tempo and swing change, all 41 note-ons and 29 note-offs matched the equivalent stock run. The regular-trig control matched stock across all 4,545 captured frame headers.

A separate, fixture-only ColdFire bridge was assembled and linked with GCC 13.1.0 for MCF54455. In digikit, both guarded entry points called the C dispatcher, including on PLAY. A subscriber changed all 13 F5 note-ons to E5, with all 22 note event times matching stock. The empty collection and regular-trig cases retained every captured header byte and note event time. Five empty-collection non-note frames shifted by at most nine emulator instructions. The subscriber image also saved coupled ColdFire and SHARC ready snapshots after 8,540 frames, with zero missing blocks and no halt.

The general bridge was tested in a private OS 1.17 diagnostic image built with the same toolchain (`bea5da9d47385e19a7054dfcaa107a014404c9aba27a9032af9d9e24b6a98996`). Two simultaneous Euclidean tracks and direct PLAY on A02 track 2 used the expected context. A01 to A02 switched scales on A02's first note. The empty collection and regular-trig controls preserved all captured header bytes. Note-event times matched stock in those cases and across 35 PLAY, pause, resume and restart events. With track 2 at 2× and live changes to tempo and swing, all 133 note events stayed in the same DSP frames. One frame send shifted by 97 emulator instructions. The image passed framing, checksum and HMAC checks and saved both coupled ready snapshots after 8,540 frames with zero missing blocks and no halt. The diagnostic subscriber and images are local emulator test material. They do not qualify the base or the module for hardware.

The next diagnostic used the kit-pinned Elekloader SDK `3b31ef3` and the Windows GCC 13.1.0/binutils 2.40 toolchain. Elekloader linked the hook into the normal `core-dt2` 1.1 package, with zero or one subscriber. The package retained the 1.0 reference sites and interface entries listed in the recipe. Both released perform packages also linked separately and together with this base. Both images passed framing, packet checksum and HMAC checks and kept every non-MAIN OS section byte-identical. The linked subscriber image (`8f6b5c8212b69a8d1e34feb2c7a67b895859efbfbefb1e657abb5e780baaaf1c`) saved both ready snapshots after 7,750 frames with zero missing blocks and no DSP halt.

On that linked build, the empty collection preserved all 5,909 captured playback frame headers. The subscriber changed stock note-ons at 60 to 61 or 62. All 32 note events stayed in the stock DSP frames in both runs, with one frame send 12 emulator instructions apart. A panel-edited Euclidean trig fixture reached the bridge 21 times and the dispatcher 18 times. The three events with an override index skipped the dispatcher, and both override notes in the audible window kept stock pitch 60. Playback started one DSP frame later relative to the panel anchor. From the first note, all 32 note-event times matched stock exactly. This checks the stock override path for that fixture. A distinct manually entered pitch lock and other lock types still need tests.

A MIDI Euclidean track on channel 1 reached the stock MIDI constructor 37 times in both builds and never called the audio pitch dispatcher. The bytes at the MIDI transmit entry matched stock for all 20 note-ons and 19 note-offs. Send times differed by up to 972 emulator instructions relative to the PLAY anchor.

The pinned GCC 16.2.0/binutils 2.47 base reproduced [the same package](../../base-binding.json) twice. It linked with each released perform package and with both together. Both diagnostic images passed framing, packet checksum and HMAC checks and preserved every non-MAIN section. The base-only image (`75ff5a0f6e9a09929103c2212dfb5d556d510106b6fc00d5451cf5e66db8ed27`) and the image linked with the existing GCC 13.1.0 fixture subscriber (`152e461d7974e4d0546343f1adf463bde6f9a7c9bc1daaefd4118aa81e09c0b3`) each saved coupled ready snapshots after 7,750 DSP frames with zero missing blocks and no halt.

The pinned base repeated the stock comparisons above in digikit `d6de4d0`: all 5,909 frame headers with an empty hook, 32 note events in the same DSP frames with the subscriber, three explicit override records skipped by the dispatcher, and all 39 stock MIDI note messages matched. The override fixture still started one DSP frame later relative to PLAY and matched all event times when aligned to the first note. Hardware qualification remains open.

## Active project generation

`project-generation.h` exposes a read-only generation for modules with temporary project state. Capture the generation when populating that state and compare it for equality before reading the state again. Saving the project does not replace the active project.

Two guarded OS 1.17 sites cover loading a saved project and initializing a new project. Both check that stock is operating on the active project and replay the displaced stock operations. The generation lives in RAM and adds no data to the project format.

The project-replacement entry points also clear each contributed kit-data block and notify its `changed(kit, 0)` callback. A saved load fills the blocks from its kit records. A new project starts with empty blocks even if it is saved before the UI ticks. `core_project_kitdata_generation` exposes the same generation on bases that provide this guarantee.

## Phrase continuation and project archives

Phrase subscribers can OR `DT2_SEQ_PHRASE_CARRY` into a note count to opt into callbacks on later empty steps. Those callbacks carry `DT2_SEQ_GRID_EMPTY` and use the source trig's pitch and velocity. An empty-step callback may return a plain count or OR in CARRY again. A zero return ends continuation. The base discards the retained event when the pattern or transport generation changes. It uses the actual stock deadline for supported microtimed trigs and bounds each phrase before the next step, including an early next trig.

`core_project_archive` accepts pointers to `dt2_project_archive_t` descriptors. Each descriptor provides a unique tag, a fixed four-byte-aligned block size, and save and load callbacks. The base stores the archive across the last 48 bytes of serialized kit records, outside the existing kit-data area. It skips blocks that do not fit, counts each skipped block as a conflict, checks the destination before writing, and validates the checksum before loading. Load callbacks receive a null pointer for a new project or when their block is absent. The archive follows the full active-project save and load paths. Claptom-music reported that official OS 1.17 reopened a project saved on Z117 on their Digitakt II and played both test patterns with their original samples and trigs.

Two isolated pinned builds produced base SHA-256 `c4992eba731456afa6254e28a3f51e681e98ce97bae2a6d919e0053cf4f49583`. The base retains the previous 18 sites and exports and links with both Perform modules separately and together. In digikit, Euclidean Scale restored its kit data on saved-project reload and cleared it on Create New. The combined image reached ColdFire and SHARC ready with zero missing blocks and no halt.

On 2026-11-08, Claptom-music reported that the combined K117 image `185fc6dbb84bb99f5477d22cead24ff7fc3e7f2e60c703168b83a207bf24bcf3` booted on their Digitakt II and restored the saved SCF switch and reroll melody after a scratch-project reload. Create New was verified in digikit.

Two isolated builds with GCC 16.2.0 and binutils 2.47 reproduced [the same base package](../../base-binding.json). The base kept the preceding package's sites and interface entries and linked with both released Perform modules, separately and together. In digikit `d6de4d0`, the exact build incremented the generation once on saved-project reload and once on **Create New**. Save and cancelled load kept the same generation. The base linked with Euclidean Scale reached ColdFire and SHARC ready after 7,750 DSP frames with no missing blocks or halt. Physical-unit verification is pending.
