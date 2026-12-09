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
    int rate;

    int64_t loop_start, loop_end; /* loop plays frames [loop_start, loop_end) */
    bool loop_on;

    /* Where the pass being played jumps back to the loop start. Each pass
     * takes the loop end as it stands when the pass begins. The two differ
     * when the end is moved back during a pass; see engine_set_loop. */
    int64_t wrap_at;

    bool playing;
    int64_t pos;

    /* Loop fade. Over the last frames of a pass the stretch of the note that
     * leads up to the loop start is faded in while the end of the loop fades
     * out, so the jump back lands on sound that is already playing. Nothing
     * before the fade is touched: the attack and the body of the loop play
     * as recorded. The levels of the two sides are set so that the level of
     * the note holds through the fade; see engine_fade_gains. A pass that has
     * begun to blend is on its way round: it keeps its wrap point, its fade
     * length and the stretch it fades in, whatever is changed meanwhile. */
    int64_t xfade;  /* length asked for, in frames; 0 jumps without a fade */
    int64_t xf_len; /* length of the blend under way, 0 when there is none */
    int64_t xf_k;   /* how far in it is: xf_k / (xf_len + 1) of the way */
    int64_t xf_pos; /* next frame of the stretch being faded in */
    double xf_like; /* how alike its two sides are; see engine_fade_like */
    bool xf_dying;  /* fading back out, because looping was turned off */
    int64_t like_end, like_into, like_len; /* the fade xf_like was last measured for */

    /* Short fade that hides the click when playback is started, stopped or
     * moved by hand. */
    int fade_len;
    int fade_in_left;
    int64_t tail_pos, tail_xpos;
    float tail_out, tail_in; /* levels of the two in the tail, when a blend was cut off */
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
 * adjusting = false once it has come to rest. A pass that is already blending
 * into the loop start finishes where it was heading. */
void engine_set_loop(Engine *e, int64_t loop_start, int64_t loop_end, bool adjusting);
void engine_set_loop_on(Engine *e, bool on);

/* Sets how long the end of the loop blends into the loop start, in frames.
 * Takes effect on the pass being played unless it is already blending. */
void engine_set_fade(Engine *e, int64_t frames);
/* The fade a loop can actually have: no longer than the loop, and no longer
 * than the part of the note before the loop start, which is what fades in. */
int64_t engine_fade_len(int64_t want, int64_t loop_start, int64_t loop_end);
/* How alike the two sides of a fade are: the `len` frames before `end`, which
 * fade out, and the `len` frames before `into`, which fade in. 1 when they
 * are the same wave in step, down to 0 when they are unrelated or opposed.
 * Measured over at least 50 ms, so that a fade shorter than one cycle of a
 * low note still tells whether the two are in step. The figure is raised as
 * far as it takes to keep the levels it leads to from pushing any moment of
 * the fade past full scale. Needs len <= into. */
double engine_fade_like(const Engine *e, int64_t end, int64_t into, int64_t len);
/* The levels of the side fading out and the side fading in when the fade is
 * `x` of the way through, 0 to 1. For sides that are alike they are 1 - x and
 * x, which add up to the level of either. Sides that are not in step partly
 * cancel when added, the more so towards the middle, so both are raised by
 * what keeps the power of the sum steady: up to 3 dB in the middle for
 * unrelated sides, as in an equal-power crossfade, and never more. */
void engine_fade_gains(double like, double x, float *out, float *in);

/* Writes `frames` interleaved frames of e->channels channels. */
void engine_render(Engine *e, float *out, int frames);

#endif
