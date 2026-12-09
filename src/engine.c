#include "engine.h"

#include <string.h>

void engine_init(Engine *e, const float *left, const float *right, int channels,
                 int64_t frames, int rate)
{
    memset(e, 0, sizeof *e);
    e->ch[0] = left;
    e->ch[1] = right;
    e->channels = channels;
    e->frames = frames;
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

/* Lets what was sounding fade out from where it was. */
static void leave_tail(Engine *e)
{
    if (e->playing) {
        e->tail_pos = e->pos;
        e->tail_left = e->fade_len - e->fade_in_left;
    }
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

    bool in_pass = e->playing && e->pos < e->wrap_at;
    if (!in_pass || loop_end > e->wrap_at)
        e->wrap_at = loop_end;
    else if (loop_end > e->pos && !adjusting)
        e->wrap_at = loop_end;
}

void engine_set_loop_on(Engine *e, bool on)
{
    e->loop_on = on;
}

void engine_render(Engine *e, float *out, int frames)
{
    int nch = e->channels;
    for (int i = 0; i < frames; i++, out += nch) {
        float v[2] = {0, 0};

        if (e->playing) {
            float g = 1.0f;
            if (e->fade_in_left > 0) {
                g = 1.0f - (float)e->fade_in_left / (float)e->fade_len;
                e->fade_in_left--;
            }
            for (int c = 0; c < nch; c++)
                v[c] = g * e->ch[c][e->pos];
            e->pos++;
            if (e->loop_on && e->pos == e->wrap_at) {
                e->pos = e->loop_start;
                e->wrap_at = e->loop_end;
            } else if (e->pos >= e->frames) {
                e->playing = false;
                e->pos = e->frames;
            }
        }

        if (e->tail_left > 0) {
            if (e->tail_pos < e->frames) {
                float g = (float)e->tail_left / (float)e->fade_len;
                for (int c = 0; c < nch; c++)
                    v[c] += g * e->ch[c][e->tail_pos];
                e->tail_pos++;
            }
            e->tail_left--;
        }

        for (int c = 0; c < nch; c++)
            out[c] = v[c];
    }
}
