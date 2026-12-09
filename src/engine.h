#ifndef ENGINE_H
#define ENGINE_H

#include <stdbool.h>
#include <stdint.h>

/* Sampler-style playback of one note: plays from any frame, and once the
 * playhead reaches the loop end it jumps back to the loop start for as long as
 * looping is on. The loop may be moved at any time while it plays; moving it
 * never makes the playhead jump.
 * Not thread safe: the caller serialises render against the other calls. */
typedef struct {
    const float *ch[2];
    int channels;
    int64_t frames;

    int64_t loop_start, loop_end; /* loop plays frames [loop_start, loop_end) */
    bool loop_on;

    /* Where the pass being played jumps back to the loop start. Each pass
     * takes the loop end as it stands when the pass begins. The two differ
     * when the end is moved back during a pass; see engine_set_loop. */
    int64_t wrap_at;

    bool playing;
    int64_t pos;

    /* Short fade that hides the click when playback is started, stopped or
     * moved by hand. The loop's own jump is never smoothed, so what you hear
     * at the seam is the loop exactly as set. */
    int fade_len;
    int fade_in_left;
    int64_t tail_pos;
    int tail_left;
} Engine;

void engine_init(Engine *e, const float *left, const float *right, int channels,
                 int64_t frames, int rate);
void engine_play(Engine *e, int64_t from);
void engine_stop(Engine *e);
void engine_seek(Engine *e, int64_t pos);
/* Moves the loop. A later end is used by the pass being played at once. An
 * earlier end never cuts that pass short: if the playhead is already past it,
 * the pass finishes where it was heading and the new end applies from the next
 * pass. If the new end is still ahead of the playhead the pass ends there,
 * unless `adjusting` says the end is still being moved (a marker mid-drag
 * sweeps through places nobody chose as an end); call again with
 * adjusting = false once it has come to rest. */
void engine_set_loop(Engine *e, int64_t loop_start, int64_t loop_end, bool adjusting);
void engine_set_loop_on(Engine *e, bool on);

/* Writes `frames` interleaved frames of e->channels channels. */
void engine_render(Engine *e, float *out, int frames);

#endif
