#include "engine.h"

#include <math.h>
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
    e->wrap_at = frames;
    e->loop_on = true;
    e->fade_len = rate / 200 > 1 ? rate / 200 : 1; /* 5 ms */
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

/* Lets what was sounding fade out from where it was. */
static void leave_tail(Engine *e)
{
    if (e->playing) {
        e->tail_pos = e->pos;
        e->tail_left = e->fade_len - e->fade_in_left;
        e->tail_out = 1;
        e->tail_in = 0;
        if (e->xf_len) {
            e->tail_xpos = e->xf_pos;
            blend_gains(e, &e->tail_out, &e->tail_in);
        }
    }
    e->xf_len = 0;
}

void engine_play(Engine *e, int64_t from)
{
    leave_tail(e);
    e->pos = clamp_pos(e, from);
    e->wrap_at = e->loop_end;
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
    }
}

void engine_set_loop(Engine *e, int64_t loop_start, int64_t loop_end, bool adjusting)
{
    if (loop_start < 0) loop_start = 0;
    if (loop_end > e->frames) loop_end = e->frames;
    if (loop_end <= loop_start)
        return;
    e->loop_start = loop_start;
    e->loop_end = loop_end;
    if (e->playing && e->xf_len && !e->xf_dying)
        return;

    bool in_pass = e->playing && e->pos < e->wrap_at;
    if (!in_pass || loop_end > e->wrap_at)
        e->wrap_at = loop_end;
    else if (loop_end > e->pos && !adjusting)
        e->wrap_at = loop_end;
}

void engine_set_loop_on(Engine *e, bool on)
{
    e->loop_on = on;
    if (!on && e->xf_len && !e->xf_dying) {
        /* The pass will not wrap after all: let go of the stretch being
         * faded in, and of the wrap point the blend was holding on to. */
        e->xf_dying = true;
        if (e->loop_end > e->wrap_at)
            e->wrap_at = e->loop_end;
    }
}

void engine_set_fade(Engine *e, int64_t frames)
{
    e->xfade = frames > 0 ? frames : 0;
}

int64_t engine_fade_len(int64_t want, int64_t loop_start, int64_t loop_end)
{
    int64_t n = want;
    if (n > loop_start) n = loop_start;
    if (n > loop_end - loop_start) n = loop_end - loop_start;
    return n > 0 ? n : 0;
}

double engine_fade_like(const Engine *e, int64_t end, int64_t into, int64_t len)
{
    int64_t m = len > e->rate / 20 ? len : e->rate / 20;
    if (m > into) m = into;
    if (m > end) m = end;
    double ab = 0, aa = 0, bb = 0;
    for (int c = 0; c < e->channels; c++) {
        const float *a = e->ch[c] + end - m, *b = e->ch[c] + into - m;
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
        const float *a = e->ch[c] + end - len, *b = e->ch[c] + into - len;
        for (int64_t j = 0; j < len; j++) {
            double x = (double)(j + 1) / (double)(len + 1);
            double sum = (1 - x) * a[j] + x * b[j];
            double need = 1 - (1 - sum * sum) / (2 * x * (1 - x));
            if (need > like) like = need;
        }
    }
    return like > 1 ? 1 : like;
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
            float g = (float)e->tail_left / (float)e->fade_len;
            for (int c = 0; c < nch; c++) {
                float a = e->tail_pos < e->frames ? e->ch[c][e->tail_pos] : 0;
                if (e->tail_in > 0) {
                    float b = e->tail_xpos < e->frames ? e->ch[c][e->tail_xpos] : 0;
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
                e->xf_pos = e->loop_start - e->xf_len;
                e->xf_k = 0;
                e->xf_dying = false;
                /* Measured once for a loop that goes round unchanged. */
                if (e->wrap_at != e->like_end || e->loop_start != e->like_into ||
                    e->xf_len != e->like_len) {
                    e->like_end = e->wrap_at;
                    e->like_into = e->loop_start;
                    e->like_len = e->xf_len;
                    e->xf_like = engine_fade_like(e, e->wrap_at, e->loop_start, e->xf_len);
                }
            }
            if (e->xf_len) {
                if (!e->xf_dying)
                    e->xf_k++;
                else if ((e->xf_k -= (e->xf_len + e->fade_len) / e->fade_len) <= 0 ||
                         e->xf_pos >= e->frames)
                    e->xf_len = 0;
            }

            float g = 1.0f;
            if (e->fade_in_left > 0) {
                g = 1.0f - (float)e->fade_in_left / (float)e->fade_len;
                e->fade_in_left--;
            }
            if (e->xf_len) {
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
                    e->pos = e->loop_start;
                } else {
                    /* Carry on with the stretch that was faded in: it has
                     * just reached the loop start it was heading for. */
                    e->pos = e->xf_pos;
                    e->xf_len = 0;
                    /* Unless the loop has since been moved to wholly before
                     * that start: go to the new one as for a move by hand. */
                    if (e->pos >= e->loop_end)
                        engine_seek(e, e->loop_start);
                }
                e->wrap_at = e->loop_end;
            } else if (e->pos >= e->frames) {
                e->playing = false;
                e->pos = e->frames;
                e->xf_len = 0;
            }
        }

        for (int c = 0; c < nch; c++)
            out[c] = v[c];
    }
}
