#include "engine.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

void engine_init(Engine *e, const float *left, const float *right, int channels,
                 int64_t frames, int rate)
{
    memset(e, 0, sizeof *e);
    e->ch[0] = left;
    e->ch[1] = right;
    e->channels = channels;
    e->frames = frames;
    e->rate = rate;
    e->loop_end = frames;
    e->end_at = frames;
    e->wrap_at = frames;
    e->loop_on = true;
    e->fade_len = rate / 200 > 1 ? rate / 200 : 1; /* 5 ms */
    e->end_level = 1;
}

static int64_t clamp_pos(const Engine *e, int64_t pos)
{
    if (pos < 0) return 0;
    if (pos > e->frames - 1) return e->frames - 1;
    return pos;
}

static void blend_gains(const Engine *e, float *out, float *in)
{
    engine_fade_gains(e->xf_like, (double)e->xf_k / (double)(e->xf_len + 1), out, in);
}

/* How far a glide has the side fading out and the side fading in from the
 * frames they would otherwise be read at. */
static void blend_offsets(const Engine *e, double *out, double *in)
{
    *out = -(double)e->xf_lag * e->xf_glide;
    *in = (double)e->xf_lag * (1 - e->xf_glide);
}

/* Lets what was sounding fade out from where it was. */
static void leave_tail(Engine *e)
{
    if (e->playing) {
        e->tail_pos = e->pos;
        e->tail_left = e->fade_len - e->fade_in_left;
        e->tail_out = 1;
        e->tail_in = 0;
        e->tail_level = e->end_level;
        e->tail_off = e->tail_xoff = 0;
        if (e->xf_len) {
            e->tail_xpos = e->xf_pos;
            blend_gains(e, &e->tail_out, &e->tail_in);
            blend_offsets(e, &e->tail_off, &e->tail_xoff);
        }
    }
    e->xf_len = 0;
    e->end_on = false;
    e->end_level = 1;
}

/* The level the end fade has the frame about to be played at. */
static float end_level(Engine *e)
{
    int64_t left = e->end_at - e->pos;
    bool coming_round = e->loop_on && e->pos < e->wrap_at;
    if (e->end_fade > 0 && !coming_round && left <= e->end_fade) {
        if (!e->end_on) {
            e->end_on = true;
            e->end_span = left + 1;
            e->end_base = e->end_level;
        }
        e->end_level = e->end_base * (float)left / (float)e->end_span;
    } else {
        e->end_on = false;
        if (e->end_level < 1) {
            e->end_level += 1.0f / (float)e->fade_len;
            if (e->end_level > 1) e->end_level = 1;
        }
    }
    return e->end_level;
}

void engine_play(Engine *e, int64_t from)
{
    leave_tail(e);
    e->pos = clamp_pos(e, from);
    e->end_at = e->frames;
    e->wrap_at = e->loop_end;
    e->wrap_to = e->loop_start;
    e->fade_in_left = e->pos > 0 ? e->fade_len : 0; /* keep the note's own attack intact */
    e->playing = true;
}

void engine_stop(Engine *e)
{
    leave_tail(e);
    e->playing = false;
    e->fade_in_left = 0;
}

void engine_seek(Engine *e, int64_t pos)
{
    if (e->playing) {
        engine_play(e, pos);
        e->fade_in_left = e->fade_len;
    } else {
        e->pos = clamp_pos(e, pos);
        e->wrap_at = e->loop_end;
        e->wrap_to = e->loop_start;
    }
}

/* Brings round a pass that the loop end has been taken back from under, or
 * to less than a fade ahead of: it does not run on to where the end was. It
 * comes round as soon as there has been a whole fade, to the place inside
 * the loop that is a whole number of loop lengths back, so that a loop whose
 * end is in step with its start is come round in step. That place has a
 * whole fade between it and the loop end, or else is the loop start, which
 * the pass then waits for. With no fade the playhead goes there at once. */
static void come_round(Engine *e)
{
    int64_t len = e->loop_end - e->loop_start;
    int64_t n = engine_fade_len(e->xfade, e->loop_start, e->loop_end);
    if (!n) {
        e->pos = e->loop_start + (e->pos - e->loop_start) % len;
        e->wrap_at = e->loop_end;
        e->wrap_to = e->loop_start;
        return;
    }
    int64_t at = e->pos + n, to = e->loop_start + (at - e->loop_start) % len;
    if (to + n > e->loop_end && at + e->loop_end - to <= e->frames) {
        at += e->loop_end - to;
        to = e->loop_start;
    }
    if (at > e->frames) { /* the note ends first: over what there is of it */
        at = e->frames;
        to = e->loop_start + (at - e->loop_start) % len;
    }
    e->wrap_at = at;
    e->wrap_to = to;
}

void engine_set_loop(Engine *e, int64_t loop_start, int64_t loop_end)
{
    if (loop_start < 0) loop_start = 0;
    if (loop_end > e->frames) loop_end = e->frames;
    if (loop_end <= loop_start)
        return;
    e->loop_start = loop_start;
    e->loop_end = loop_end;
    if (e->playing && e->xf_len && !e->xf_dying)
        return;

    bool in_pass = e->playing && e->loop_on && e->pos < e->wrap_at;
    if (!in_pass || loop_end >= e->wrap_at ||
        (e->pos < loop_end &&
         e->pos + engine_fade_len(e->xfade, loop_start, loop_end) <= loop_end)) {
        e->wrap_at = loop_end;
        e->wrap_to = loop_start;
    } else {
        come_round(e);
    }
}

void engine_end_in(Engine *e, int64_t frames)
{
    int64_t at = frames < e->frames - e->pos ? e->pos + (frames > 1 ? frames : 1) : e->frames;
    engine_set_loop_on(e, false);
    if (at == e->end_at)
        return;
    e->end_at = at;
    e->end_on = false; /* a fade that had begun goes on from its level, to there */
}

void engine_set_loop_on(Engine *e, bool on)
{
    e->loop_on = on;
    if (on)
        e->end_at = e->frames;
    if (!on && e->xf_len && !e->xf_dying) {
        /* The pass will not wrap after all: let go of the stretch being
         * faded in, and of the wrap point the blend was holding on to. */
        e->xf_dying = true;
        if (e->loop_end > e->wrap_at) {
            e->wrap_at = e->loop_end;
            e->wrap_to = e->loop_start;
        }
    }
}

void engine_set_fade(Engine *e, int64_t frames)
{
    e->xfade = frames > 0 ? frames : 0;
}

void engine_set_end_fade(Engine *e, int64_t frames)
{
    e->end_fade = frames > 0 ? frames : 0;
}

int64_t engine_fade_len(int64_t want, int64_t loop_start, int64_t loop_end)
{
    int64_t n = want;
    if (n > loop_start) n = loop_start;
    if (n > loop_end - loop_start) n = loop_end - loop_start;
    return n > 0 ? n : 0;
}

double engine_fade_glide(double x)
{
    return x <= 0 ? 0 : x >= 1 ? 1 : x * x * (3 - 2 * x);
}

float engine_read(const float *ch, int64_t frames, double pos)
{
    double whole = floor(pos);
    int64_t i = (int64_t)whole;
    float t = (float)(pos - whole), y[4];
    for (int k = 0; k < 4; k++) {
        int64_t f = i - 1 + k;
        y[k] = ch[f < 0 ? 0 : f > frames - 1 ? frames - 1 : f];
    }
    if (t == 0)
        return y[1];
    float v = y[1] + 0.5f * t * (y[2] - y[0] +
                                 t * (2 * y[0] - 5 * y[1] + 4 * y[2] - y[3] +
                                      t * (3 * (y[1] - y[2]) + y[3] - y[0])));
    float lo = fminf(fminf(y[0], y[1]), fminf(y[2], y[3]));
    float hi = fmaxf(fmaxf(y[0], y[1]), fmaxf(y[2], y[3]));
    return v < lo ? lo : v > hi ? hi : v;
}

/* The two sides of a fade at its j-th frame, before their levels are set. */
static void fade_sides(const float *ch, int64_t frames, int64_t end, int64_t into, int64_t len,
                       int64_t lag, int64_t j, float *a, float *b)
{
    if (!lag) {
        *a = end - len + j < frames ? ch[end - len + j] : ch[frames - 1];
        *b = ch[into - len + j];
        return;
    }
    int64_t k = j < len ? j + 1 : len;
    double glide = engine_fade_glide((double)k / (double)(len + 1));
    *a = engine_read(ch, frames, (double)(end - len + j) - (double)lag * glide);
    *b = engine_read(ch, frames, (double)(into - len + j) + (double)lag * (1 - glide));
}

float engine_fade_frame(const float *ch, int64_t frames, int64_t end, int64_t into, int64_t len,
                        int64_t lag, double like, int64_t j)
{
    float a, b, go, gi;
    int64_t k = j < len ? j + 1 : len;
    fade_sides(ch, frames, end, into, len, lag, j, &a, &b);
    engine_fade_gains(like, (double)k / (double)(len + 1), &go, &gi);
    return go * a + gi * b;
}

/* The longest stretch the two sides are compared over to find how far out of
 * step they are, and the furthest that is looked: enough for the half cycle
 * of a note of 40 Hz or so, and little enough to be worked out in passing
 * when a pass begins to fade. */
#define LAG_SPAN 1024
#define LAG_REACH 600
/* Sides that match no better than this anywhere are not the same wave out of
 * step, and are added as they lie; unless as they lie they are opposed by as
 * much, which they are when the fade is too short to reach where they match,
 * and some place within reach is better by as much again. */
#define LAG_MATCH 0.5
/* A place this close to the best match is as good, and the nearest is taken. */
#define LAG_SLACK 0.05

/* Looks for the lag, from lo to hi, at which the m frames from b0 + lag on
 * are most like the m frames from a0 on: the nearest one that is about as
 * good as the best. Returns false when the two are not the same wave out of
 * step. `fine`, when wanted, gets the lag to a fraction of a frame, from the
 * curve through the match there and on either side; it is left alone where
 * the match is still rising at the end of what was searched, or is too poor
 * to place. */
static bool lag_search(const Engine *e, int64_t a0, int64_t b0, int64_t m, int64_t lo,
                       int64_t hi, int64_t *found, double *fine)
{
    double like[2 * LAG_REACH + 1], aa = 0, bb = 0, best = -1;
    for (int c = 0; c < e->channels; c++) {
        const float *a = e->ch[c] + a0, *b = e->ch[c] + b0 + lo;
        for (int64_t i = 0; i < m; i++) {
            aa += (double)a[i] * a[i];
            bb += (double)b[i] * b[i];
        }
    }
    for (int64_t lag = lo; lag <= hi; lag++) {
        double ab = 0, here = aa > 0 && bb > 1e-12 ? 1 / sqrt(aa * bb) : 0;
        for (int c = 0; c < e->channels; c++) {
            const float *a = e->ch[c] + a0, *b = e->ch[c] + b0 + lag;
            float acc[4] = {0, 0, 0, 0}; /* four sums at once, for speed */
            int64_t i = 0;
            for (; i + 4 <= m; i += 4)
                for (int k = 0; k < 4; k++)
                    acc[k] += a[i + k] * b[i + k];
            for (; i < m; i++)
                acc[0] += a[i] * b[i];
            ab += (double)acc[0] + acc[1] + acc[2] + acc[3];
            if (lag < hi) /* the stretch for the next lag: one frame leaves, one joins */
                bb += (double)b[m] * b[m] - (double)b[0] * b[0];
        }
        here *= ab;
        like[lag - lo] = here;
        if (here > best) best = here;
    }
    if (best < LAG_MATCH && (like[-lo] > -LAG_MATCH || best - like[-lo] < LAG_MATCH))
        return false;

    /* The nearest place that matches about as well as the best one does. */
    int64_t reach = -lo > hi ? -lo : hi;
    for (int64_t d = 0; d <= reach; d++) {
        int64_t pick = 0;
        double got = 0;
        bool any = false;
        for (int sign = -1; sign <= 1; sign += 2) {
            int64_t lag = sign * d;
            if (lag < lo || lag > hi || (d == 0 && sign > 0))
                continue;
            double here = like[lag - lo];
            if (here < best - LAG_SLACK || (any && here <= got))
                continue;
            if ((lag > lo && like[lag - 1 - lo] > here) || (lag < hi && like[lag + 1 - lo] > here))
                continue;
            any = true;
            got = here;
            pick = lag;
        }
        if (!any)
            continue;
        *found = pick;
        if (fine && got >= LAG_MATCH && pick > lo && pick < hi) {
            double before = like[pick - 1 - lo], after = like[pick + 1 - lo];
            double bend = before - 2 * got + after;
            *fine = (double)pick + (bend < 0 ? 0.5 * (before - after) / bend : 0);
        }
        return true;
    }
    return false;
}

int64_t engine_fade_lag(const Engine *e, int64_t end, int64_t into, int64_t len)
{
    if (len <= 0)
        return 0;
    /* What is compared: the frames up to the end of the fade, or the middle
     * of a fade that is longer than that, where both sides are heard. */
    int64_t m = len > e->rate / 20 ? len : e->rate / 20;
    if (m > LAG_SPAN) m = LAG_SPAN;
    int64_t back = len > m ? (len - m) / 2 : 0;
    if (m > into - back) m = into - back;
    if (m > end - back) m = end - back;

    int64_t reach = (len + 1) / 2 < LAG_REACH ? (len + 1) / 2 : LAG_REACH;
    int64_t lo = -reach, hi = reach, lag = 0;
    if (lo < len - into) lo = len - into;                   /* the side fading in starts there */
    if (lo < end - e->frames) lo = end - e->frames;         /* the side fading out ends there */
    if (lo < m + back - into) lo = m + back - into;
    if (hi > e->frames - into) hi = e->frames - into;
    if (m < 8 || lo > 0 || hi < 0 || lo == hi)
        return 0;
    return lag_search(e, end - back - m, into - back - m, m, lo, hi, &lag, NULL) ? lag : 0;
}

bool engine_loop_lag(const Engine *e, int64_t loop_start, int64_t loop_end, double *lag)
{
    /* The frames that lead up to the two points, and where the note begins
     * too soon before the loop start for that, the frames that follow them. */
    int64_t span = e->rate / 20 < LAG_SPAN ? e->rate / 20 : LAG_SPAN;
    int64_t before = span < loop_start ? span : loop_start, after = span - before;
    if (after > e->frames - loop_end) after = e->frames - loop_end;
    int64_t m = before + after, len = loop_end - loop_start;

    /* A loop is out of step by less than its own length. */
    int64_t lo = -LAG_REACH, hi = LAG_REACH < len - 1 ? LAG_REACH : len - 1, whole = 0;
    if (lo < before - loop_start) lo = before - loop_start;
    if (hi > e->frames - loop_start - after) hi = e->frames - loop_start - after;
    if (len < 2 || m < 8 || lo > 0 || hi < 0 || lo == hi)
        return false;
    double fine = NAN;
    if (!lag_search(e, loop_end - before, loop_start - before, m, lo, hi, &whole, &fine) ||
        isnan(fine))
        return false;
    *lag = fine;
    return true;
}

bool engine_loop_cents(const Engine *e, int64_t loop_start, int64_t loop_end, double *cents)
{
    double lag, len = (double)(loop_end - loop_start);
    if (!engine_loop_lag(e, loop_start, loop_end, &lag) || lag >= len)
        return false;
    *cents = 1200 * log2((len - lag) / len);
    return true;
}

double engine_fade_like_at(const Engine *e, int64_t end, int64_t into, int64_t len, int64_t lag)
{
    int64_t m = len > e->rate / 20 ? len : e->rate / 20;
    if (m > into + lag) m = into + lag;
    if (m > end) m = end;
    double ab = 0, aa = 0, bb = 0;
    for (int c = 0; c < e->channels; c++) {
        const float *a = e->ch[c] + end - m, *b = e->ch[c] + into + lag - m;
        for (int64_t i = 0; i < m; i++) {
            ab += (double)a[i] * b[i];
            aa += (double)a[i] * a[i];
            bb += (double)b[i] * b[i];
        }
    }
    if (aa <= 0 || bb <= 0)
        return 1; /* a silent side has nothing to cancel */
    double like = ab / sqrt(aa * bb);
    if (like < 0) like = 0;

    /* Sides that are unalike on the whole can still pile up at some moment
     * of the fade. The lift must not take that moment past full scale, which
     * the plain sum of the two never passes: lift = 1 / sqrt(1 - 2 (1 - like)
     * x (1 - x)) <= 1 / |sum| gives the least `like` that keeps it so. */
    for (int c = 0; c < e->channels; c++) {
        for (int64_t j = 0; j < len; j++) {
            float a, b;
            fade_sides(e->ch[c], e->frames, end, into, len, lag, j, &a, &b);
            double x = (double)(j + 1) / (double)(len + 1);
            double sum = (1 - x) * a + x * b;
            double need = 1 - (1 - sum * sum) / (2 * x * (1 - x));
            if (need > like) like = need;
        }
    }
    return like > 1 ? 1 : like;
}

double engine_fade_like(const Engine *e, int64_t end, int64_t into, int64_t len)
{
    return engine_fade_like_at(e, end, into, len, 0);
}

void engine_fade_gains(double like, double x, float *out, float *in)
{
    /* The power of (1 - x) a + x b, for a and b of equal power and
     * correlation `like`, is 1 - 2 (1 - like) x (1 - x) times that power. */
    double lift = like < 1 ? 1 / sqrt(1 - 2 * (1 - like) * x * (1 - x)) : 1;
    *out = (float)((1 - x) * lift);
    *in = (float)(x * lift);
}

void engine_render(Engine *e, float *out, int frames)
{
    int nch = e->channels;
    for (int i = 0; i < frames; i++, out += nch) {
        float v[2] = {0, 0};

        if (e->tail_left > 0) {
            float g = e->tail_level * (float)e->tail_left / (float)e->fade_len;
            for (int c = 0; c < nch; c++) {
                float a = e->tail_pos >= e->frames ? 0
                          : e->tail_off ? engine_read(e->ch[c], e->frames, e->tail_pos + e->tail_off)
                                        : e->ch[c][e->tail_pos];
                if (e->tail_in > 0) {
                    float b = e->tail_xpos >= e->frames ? 0
                              : e->tail_xoff ? engine_read(e->ch[c], e->frames,
                                                           e->tail_xpos + e->tail_xoff)
                                             : e->ch[c][e->tail_xpos];
                    a = e->tail_out * a + e->tail_in * b;
                }
                v[c] += g * a;
            }
            e->tail_pos++;
            e->tail_xpos++;
            e->tail_left--;
        }

        if (e->playing) {
            /* Start blending once the pass is within the fade of its wrap
             * point; later than that if the fade or the loop was only now
             * changed to reach the playhead, and then over what is left. */
            if (e->loop_on && !e->xf_len && e->pos < e->wrap_at &&
                e->wrap_at - e->pos <= engine_fade_len(e->xfade, e->loop_start, e->loop_end)) {
                e->xf_len = e->wrap_at - e->pos;
                e->xf_pos = e->wrap_to - e->xf_len;
                e->xf_k = 0;
                e->xf_glide = 0;
                e->xf_dying = false;
                /* Measured once for a loop that goes round unchanged. */
                if (e->wrap_at != e->like_end || e->wrap_to != e->like_into ||
                    e->xf_len != e->like_len) {
                    e->like_end = e->wrap_at;
                    e->like_into = e->wrap_to;
                    e->like_len = e->xf_len;
                    e->xf_lag = engine_fade_lag(e, e->wrap_at, e->wrap_to, e->xf_len);
                    e->xf_like = engine_fade_like_at(e, e->wrap_at, e->wrap_to, e->xf_len,
                                                     e->xf_lag);
                }
            }
            if (e->xf_len && !e->xf_dying) {
                e->xf_k++;
                if (e->xf_lag)
                    e->xf_glide = engine_fade_glide((double)e->xf_k / (double)(e->xf_len + 1));
            } else if (e->xf_len) {
                /* What had faded in fades away, and the end of the loop
                 * glides back to where it is, no faster than at half as fast
                 * again or half as fast as it plays. */
                e->xf_k -= (e->xf_len + e->fade_len) / e->fade_len;
                if (e->xf_k < 0) e->xf_k = 0;
                if (e->xf_lag && e->xf_glide > 0) {
                    e->xf_glide -= 0.5 / (double)llabs(e->xf_lag);
                    if (e->xf_glide < 0) e->xf_glide = 0;
                } else {
                    e->xf_glide = 0;
                }
                if ((!e->xf_k && !e->xf_glide) || (!e->xf_lag && e->xf_pos >= e->frames))
                    e->xf_len = 0;
            }

            float g = end_level(e);
            if (e->fade_in_left > 0) {
                g *= 1.0f - (float)e->fade_in_left / (float)e->fade_len;
                e->fade_in_left--;
            }
            if (e->xf_len && e->xf_lag) {
                float go, gi;
                double off, xoff;
                blend_gains(e, &go, &gi);
                blend_offsets(e, &off, &xoff);
                for (int c = 0; c < nch; c++)
                    v[c] += g * (go * engine_read(e->ch[c], e->frames, e->pos + off) +
                                 gi * engine_read(e->ch[c], e->frames, e->xf_pos + xoff));
                e->xf_pos++;
            } else if (e->xf_len) {
                float go, gi;
                blend_gains(e, &go, &gi);
                for (int c = 0; c < nch; c++)
                    v[c] += g * (go * e->ch[c][e->pos] + gi * e->ch[c][e->xf_pos]);
                e->xf_pos++;
            } else {
                for (int c = 0; c < nch; c++)
                    v[c] += g * e->ch[c][e->pos];
            }
            e->pos++;
            if (e->loop_on && e->pos == e->wrap_at) {
                if (!e->xf_len || e->xf_dying) {
                    e->pos = e->wrap_to;
                } else {
                    /* Carry on with the stretch that was faded in: it has
                     * just reached the place it was heading for. */
                    e->pos = e->xf_pos;
                    e->xf_len = 0;
                }
                e->wrap_at = e->loop_end;
                e->wrap_to = e->loop_start;
                /* The loop may have been moved since, to end before that. */
                if (e->pos >= e->loop_end)
                    come_round(e);
            } else if (e->pos >= e->end_at) {
                e->playing = false;
                e->pos = e->end_at;
                e->xf_len = 0;
                e->end_on = false;
                e->end_level = 1;
            }
        }

        for (int c = 0; c < nch; c++)
            out[c] = v[c];
    }
}
