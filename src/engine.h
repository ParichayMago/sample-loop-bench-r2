#ifndef ENGINE_H
#define ENGINE_H

#include <stdbool.h>
#include <stdint.h>

/* Sampler-style playback of one note: plays from any frame, and once the
 * playhead reaches the loop end it jumps back to the loop start for as long as
 * looping is on. The loop may be moved at any time while it plays; the note
 * is never cut off, and a playhead left outside the loop comes round into it
 * as it would at the loop end.
 * Not thread safe: the caller serialises render against the other calls. */
typedef struct {
    const float *ch[2];
    int channels;
    int64_t frames;
    int rate;

    int64_t loop_start, loop_end; /* loop plays frames [loop_start, loop_end) */
    bool loop_on;

    /* Where the pass being played jumps back, and where to: the loop end
     * and the loop start, except for a pass that the loop end was taken
     * back from under, which comes round a little way on from the playhead
     * to a place inside the loop; see engine_set_loop. */
    int64_t wrap_at;
    int64_t wrap_to;

    bool playing;
    int64_t pos;

    /* Loop fade. Over the last frames of a pass the stretch of the note that
     * leads up to the loop start is faded in while the end of the loop fades
     * out, so the jump back lands on sound that is already playing. Nothing
     * before the fade is touched: the attack and the body of the loop play
     * as recorded. The levels of the two sides are set so that the level of
     * the note holds through the fade; see engine_fade_gains. Where the end
     * of the loop is out of step with the lead-up to the loop start, the
     * fade glides into step rather than adding two waves that cancel; see
     * engine_fade_lag. A pass that has begun to blend is on its way round:
     * it keeps its wrap point, its fade length and the stretch it fades in,
     * whatever is changed meanwhile. */
    int64_t xfade;  /* length asked for, in frames; 0 jumps without a fade */
    int64_t xf_len; /* length of the blend under way, 0 when there is none */
    int64_t xf_k;   /* how far in it is: xf_k / (xf_len + 1) of the way */
    int64_t xf_pos; /* next frame of the stretch being faded in */
    int64_t xf_lag; /* how far its two sides are out of step; see engine_fade_lag */
    double xf_glide; /* how much of that the glide has made up, 0 to 1 */
    double xf_like; /* how alike its two sides are once in step; see engine_fade_like_at */
    bool xf_dying;  /* fading back out, because looping was turned off */
    int64_t like_end, like_into, like_len; /* the fade xf_lag and xf_like were last measured for */

    /* Short fade that hides the click when playback is started, stopped or
     * moved by hand. */
    int fade_len;
    int fade_in_left;
    int64_t tail_pos, tail_xpos;
    double tail_off, tail_xoff; /* how far a glide had the two off those places */
    float tail_out, tail_in; /* levels of the two in the tail, when a blend was cut off */
    float tail_level;        /* how far the end fade had it down by then */
    int tail_left;

    /* End fade. A playhead that is not going to come round, because looping
     * is off or it is past the loop, runs on to the end of the recording,
     * and the last frames of the recording are faded out, so that one that
     * stops short does not end on a click. It has nothing to do with the
     * loop fade, and a loop that comes round is never touched by it, where
     * ever it ends; see engine_set_end_fade. */
    int64_t end_fade;  /* length asked for, in frames; 0 leaves the end as recorded */
    int64_t end_at;    /* where the playhead stops: the end of the recording, or the
                        * place short of it that engine_end_in set */
    bool end_on;       /* the fade is under way */
    int64_t end_span;  /* frames there were to the end when it began, and one */
    float end_base;    /* the level it began from */
    float end_level;   /* the level it has the note at */
} Engine;

void engine_init(Engine *e, const float *left, const float *right, int channels,
                 int64_t frames, int rate);
void engine_play(Engine *e, int64_t from);
void engine_stop(Engine *e);
void engine_seek(Engine *e, int64_t pos);
/* Moves the loop. What plays from then on is the note and the loop as it now
 * is. A later end is used by the pass being played at once, and so is an
 * earlier one that the playhead still has a whole loop fade to go to. A pass
 * that has less than that left, or is past the new end already, does not run
 * on to where the end was, and is not cut off either: it comes round as soon
 * as there has been a whole fade, which is at once when there is no fade, to
 * the place inside the loop a whole number of loop lengths back. A loop whose
 * end is in step with its start is so come round in step, and one that is
 * out of step glides as it does at its seam. From there the loop plays as
 * set. A pass that is already blending into the loop finishes where it was
 * heading, and is brought round in the same way if that is past the end the
 * loop has by then. A playhead that is not on its way round, past the loop
 * when it was last set or with looping off, is left to play on. */
void engine_set_loop(Engine *e, int64_t loop_start, int64_t loop_end);
/* Turned on, the note is held in its loop again, and where engine_end_in
 * had it stop is forgotten. */
void engine_set_loop_on(Engine *e, bool on);
/* Has the playhead leave its loop and stop `frames` further on, having
 * played that many more, or at the end of the recording if that comes
 * first. The end fade ends there, as it would at the end of the recording:
 * what is played of those frames is the recording up to the fade and then
 * the fade, and with fewer frames to go than the fade is long, the note is
 * faded from the level it has over those there are. Playing from another
 * place, or turning looping on again, undoes it. */
void engine_end_in(Engine *e, int64_t frames);

/* Sets how long the end of the loop blends into the loop start, in frames.
 * Takes effect on the pass being played unless it is already blending. */
void engine_set_fade(Engine *e, int64_t frames);
/* Sets how long the end of the recording takes to fade out when the playhead
 * runs on to it rather than coming round, in frames; 0, which an engine
 * begins with, plays the end as recorded. The frame that has `left` frames
 * to the end, itself among them, is played at left / (frames + 1) of its
 * level once left <= frames: all but full for the first of them, and all
 * but nothing for the last.
 *
 * A playhead that comes to be on its way to the end when it is already
 * within that many frames of it, because looping was turned off there or
 * the fade was made longer, is faded from the level it has over the frames
 * that are left. One that is no longer on its way to the end, because
 * looping was turned on again, comes back up to full level over the 5 ms of
 * the engine's short fade. */
void engine_set_end_fade(Engine *e, int64_t frames);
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
/* How far the two sides of a fade are out of step: the number of frames by
 * which the stretch that fades in would have to be taken later (or, when
 * negative, earlier) to be the same wave as the stretch that fades out. 0
 * for a loop whose end lines up with its start, and for sides that are not
 * the same wave anywhere near (two unrelated sounds, or a wave and noise).
 * Moving the loop end back by this many frames, or the loop start on by as
 * many, brings the two into step.
 *
 * Sides that are out of step cancel where a fade adds them, at worst to
 * silence in the middle of it. So the fade does not add them as they lie: it
 * starts with the stretch that fades in taken `lag` frames off, where it is in
 * step with the loop end, and over its length lets both slide, by the same
 * amount at every moment so that they stay in step with each other, until
 * the stretch that fades in is back where it belongs just as the fade ends
 * on it. The note is heard to bend for the length of the fade, by lag / len
 * of its pitch on average, and nothing is lost of its level. A loop that is
 * in step is not bent at all.
 *
 * The lag is looked for within half the fade, which keeps either side from
 * being played slower than a quarter or faster than seven quarters of its
 * speed, and within what there is of the note to read. */
int64_t engine_fade_lag(const Engine *e, int64_t end, int64_t into, int64_t len);
/* How far the end of a loop is out of step with its start, to a fraction of
 * a frame and whatever the fade: the loop is that much longer (or, when
 * negative, shorter) than the whole number of cycles of the note nearest to
 * its length. Measured on the recording, as far as 600 frames either way, on
 * the 50 ms that lead up to the two points. False when it cannot be
 * told: the two ends of the loop are not the same wave, or are further out
 * of step than was looked. */
bool engine_loop_lag(const Engine *e, int64_t loop_start, int64_t loop_end, double *lag);
/* How far the pitch of the held loop is from the pitch of the note as it was
 * recorded, in cents; above zero is sharp. A loop goes round once in its
 * length, so what it holds has the pitch of a whole number of cycles in that
 * length, while the recording takes engine_loop_lag frames fewer for them. A
 * fade that glides plays exactly that; with no fade, or one too short to
 * glide all the way, it is still the pitch the loop repeats at. False when
 * engine_loop_lag is. */
bool engine_loop_cents(const Engine *e, int64_t loop_start, int64_t loop_end, double *cents);
/* engine_fade_like for a fade that glides by `lag`: how alike its sides are
 * once they are in step, which is what they are added as. */
double engine_fade_like_at(const Engine *e, int64_t end, int64_t into, int64_t len, int64_t lag);
/* How much of the lag the glide has made up when the fade is `x` of the way
 * through, 0 to 1: it sets off and arrives gently. The side fading out is
 * then read lag * engine_fade_glide(x) frames before where it is, and the
 * side fading in lag * (1 - engine_fade_glide(x)) frames after. */
double engine_fade_glide(double x);
/* One channel of the note at a place between two frames, as a glide reads
 * it: on a curve through the four frames around, kept within their range so
 * that it never passes a level the recording does not reach there. */
float engine_read(const float *ch, int64_t frames, double pos);
/* What a fade of `len` frames plays of channel `ch` at its j-th frame, 0 to
 * len - 1: the frame at end - len + j going out and the one at into - len + j
 * coming in, each read where the glide has it, at the levels of
 * engine_fade_gains. With j = len, where the fade was heading had it gone on
 * one frame more. */
float engine_fade_frame(const float *ch, int64_t frames, int64_t end, int64_t into, int64_t len,
                        int64_t lag, double like, int64_t j);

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
