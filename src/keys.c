#include "keys.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- note names ---------- */

static const char *const NAMES[12] = {"C", "C#", "D", "D#", "E", "F",
                                      "F#", "G", "G#", "A", "A#", "B"};

void note_name(int note, char *buf, size_t n)
{
    if (note < NOTE_MIN || note > NOTE_MAX) {
        snprintf(buf, n, "?");
        return;
    }
    snprintf(buf, n, "%s%d", NAMES[note % 12], note / 12 - 1);
}

bool note_is_black(int note)
{
    int pc = ((note % 12) + 12) % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}

bool note_parse(const char *text, int near, int *note)
{
    static const int letter[7] = {9, 11, 0, 2, 4, 5, 7}; /* A to G */
    const char *p = text;
    char *end;
    while (isspace((unsigned char)*p)) p++;

    int found;
    if (isdigit((unsigned char)*p)) {
        long v = strtol(p, &end, 10);
        if (v > NOTE_MAX)
            return false;
        found = (int)v;
        p = end;
    } else {
        int c = toupper((unsigned char)*p);
        if (c < 'A' || c > 'G')
            return false;
        int pc = letter[c - 'A'];
        p++;
        for (;; p++) {
            if (*p == '#') {
                pc++;
            } else if (*p == 'b') {
                pc--;
            } else if (!strncmp(p, "\u266f", 3)) {
                pc++;
                p += 2;
            } else if (!strncmp(p, "\u266d", 3)) {
                pc--;
                p += 2;
            } else {
                break;
            }
        }
        while (isspace((unsigned char)*p)) p++;
        if (*p == '-' || isdigit((unsigned char)*p)) {
            long oct = strtol(p, &end, 10);
            if (end == p || oct < -2 || oct > 10)
                return false;
            found = (int)(oct + 1) * 12 + pc;
            p = end;
        } else {
            /* The one of that name nearest to `near`; the lower of two that
             * are as near. */
            found = near + ((pc - near) % 12 + 12) % 12;
            if (found - near > 6) found -= 12;
            if (found > NOTE_MAX) found -= 12;
            if (found < NOTE_MIN) found += 12;
        }
    }
    while (isspace((unsigned char)*p)) p++;
    if (*p || found < NOTE_MIN || found > NOTE_MAX)
        return false;
    *note = found;
    return true;
}

int note_nearest(double hz)
{
    if (!(hz > 0))
        return -1;
    double n = round(69 + 12 * log2(hz / 440));
    return n < NOTE_MIN || n > NOTE_MAX ? -1 : (int)n;
}

double note_ratio(int note, int root)
{
    return note == root ? 1 : pow(2, (note - root) / 12.0);
}

void note_typing(int lowest, char keys[NOTE_MAX + 1])
{
    /* black[row][j] lies above and between white[row][j - 1] and
     * white[row][j]; the apostrophe is past the end of the lower row. */
    static const char *const white[2] = {"zxcvbnm,./", "qwertyuiop[]"};
    static const char *const black[2] = {"asdfghjkl;'", "1234567890-="};
    memset(keys, 0, NOTE_MAX + 1);
    int row = 0, j = 0;
    for (int note = lowest; note <= lowest + NOTE_REACH; note++) {
        char key;
        if (note_is_black(note)) {
            key = black[row][j];
        } else {
            if (!white[row][j]) {
                if (++row == 2)
                    break;
                j = 0;
            }
            key = white[row][j++];
        }
        if (key && note >= NOTE_MIN && note <= NOTE_MAX)
            keys[note] = key;
    }
}

/* ---------- the curve between frames ---------- */

#define KERN_RES 256 /* places in the table for each frame */
/* Where the curve begins to hold back what is too high to be played, as a
 * part of half the rate: a little under all of it, since it cannot cut off
 * sharply. */
#define KERN_CUT 0.93
#define KERN_BETA 8.0

static float kern[KEYS_ZC * KERN_RES + 2];
static bool kern_built;

static double bessel_i0(double x)
{
    double sum = 1, term = 1;
    for (int k = 1; k < 64; k++) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
        if (term < 1e-12 * sum)
            break;
    }
    return sum;
}

static void kern_build(void)
{
    int n = KEYS_ZC * KERN_RES;
    for (int i = 0; i <= n; i++) {
        double x = (double)i / KERN_RES, u = x / KEYS_ZC;
        double sinc = i ? sin(M_PI * KERN_CUT * x) / (M_PI * x) : KERN_CUT;
        kern[i] = (float)(sinc * bessel_i0(KERN_BETA * sqrt(1 - u * u)) / bessel_i0(KERN_BETA));
    }
    kern[n] = kern[n + 1] = 0;
    kern_built = true;
}

/* ---------- voices ---------- */

void keys_init(Keys *k, int rate)
{
    if (!kern_built)
        kern_build();
    memset(k, 0, sizeof *k);
    k->mode = KEYS_PLAY_OUT;
    k->tail = -1;
    k->release = rate * 6 / 100 > 1 ? rate * 6 / 100 : 1; /* 60 ms */
    k->cut = rate / 100 > 1 ? rate / 100 : 1;             /* 10 ms */
    k->limit = 1;
    k->hold = rate / 4;
    k->recover = (float)pow(2, 2.0 / rate); /* 12 dB a second */
}

/* Of two notes, the one that gives way first: one whose key has been let go
 * before one that is held, and of two alike the one let go, or pressed,
 * longer ago. */
static bool gives_way_first(const Voice *a, const Voice *b)
{
    return a->held == b->held ? a->order < b->order : !a->held;
}

void keys_note_on(Keys *k, const Engine *like, int note, double ratio)
{
    /* What is still playing out from the same key gives way to it: the key
     * plays its note afresh, not a second one over the rest of the first. */
    for (int i = 0; i < KEYS_SLOTS; i++) {
        Voice *c = &k->v[i];
        if (c->on && c->note == note && c->out && !c->rel_len && !c->cut_len)
            c->cut_left = c->cut_len = k->cut;
    }

    /* A voice that is free. There is one, unless more notes than there are
     * spare voices have had to give way within the few milliseconds that
     * takes; then the one that has all but done so, and failing that the
     * first to give way. */
    Voice *v = NULL;
    for (int i = 0; i < KEYS_SLOTS && !(v && !v->on); i++) {
        Voice *c = &k->v[i];
        if (!v || !c->on ||
            (c->cut_len ? !v->cut_len || c->cut_left < v->cut_left
                        : !v->cut_len && gives_way_first(c, v)))
            v = c;
    }

    engine_init(&v->eng, like->ch[0], like->ch[1], like->channels, like->frames, like->rate);
    engine_set_fade(&v->eng, like->xfade);
    engine_set_end_fade(&v->eng, like->end_fade);
    engine_set_loop(&v->eng, like->loop_start, like->loop_end);
    engine_set_loop_on(&v->eng, like->loop_on);
    engine_play(&v->eng, 0);
    k->channels = like->channels;
    v->on = v->held = true;
    v->out = false;
    v->note = note;
    v->order = ++k->order;
    v->ratio = ratio > 0 ? ratio : 1;
    v->at = 0;
    v->got = 0;
    v->have = v->quiet = 0;
    v->rel_left = v->rel_len = 0;
    v->cut_left = v->cut_len = 0;

    /* One note more than can sound at once: one gives way to it. */
    Voice *first = NULL;
    int sounding = 0;
    for (int i = 0; i < KEYS_SLOTS; i++) {
        Voice *c = &k->v[i];
        if (!c->on || c->cut_len)
            continue;
        sounding++;
        if (c != v && (!first || gives_way_first(c, first)))
            first = c;
    }
    if (sounding > KEYS_VOICES && first) {
        first->held = false;
        first->cut_left = first->cut_len = k->cut;
    }
}

/* Lets go of a note: it plays out, or dies away over `fade` frames. */
static void voice_release(Keys *k, Voice *v, bool play_out, int fade)
{
    if (!v->on || !v->held)
        return;
    v->held = false;
    v->order = ++k->order;
    if (play_out) {
        v->out = true;
        engine_set_loop_on(&v->eng, false);
        if (k->tail >= 0) {
            /* What the engine has played beyond where the note is heard to
             * be is part of the tail already. */
            int64_t ahead = v->ratio == 1 ? 0 : v->got - (int64_t)floor(v->at);
            if (k->tail > ahead)
                engine_end_in(&v->eng, k->tail - ahead);
            else
                engine_stop(&v->eng);
        }
    } else {
        v->rel_left = v->rel_len = fade;
    }
}

void keys_set_release(Keys *k, int mode, int fade)
{
    k->mode = mode == KEYS_FADE ? KEYS_FADE : KEYS_PLAY_OUT;
    k->release = fade > 1 ? fade : 1;
    if (k->mode != KEYS_FADE)
        return;
    for (int i = 0; i < KEYS_SLOTS; i++) {
        Voice *v = &k->v[i];
        if (v->on && v->out && !v->rel_len)
            v->rel_left = v->rel_len = k->release;
    }
}

void keys_set_tail(Keys *k, int64_t frames)
{
    k->tail = frames < 0 ? -1 : frames;
}

void keys_note_off(Keys *k, int note)
{
    for (int i = 0; i < KEYS_SLOTS; i++)
        if (k->v[i].note == note)
            voice_release(k, &k->v[i], k->mode == KEYS_PLAY_OUT, k->release);
}

void keys_all_off(Keys *k)
{
    for (int i = 0; i < KEYS_SLOTS; i++)
        voice_release(k, &k->v[i], k->mode == KEYS_PLAY_OUT, k->release);
}

void keys_note_drop(Keys *k, int note)
{
    for (int i = 0; i < KEYS_SLOTS; i++)
        if (k->v[i].note == note)
            voice_release(k, &k->v[i], false, k->release);
}

void keys_set_loop(Keys *k, int64_t loop_start, int64_t loop_end)
{
    for (int i = 0; i < KEYS_SLOTS; i++)
        if (k->v[i].on)
            engine_set_loop(&k->v[i].eng, loop_start, loop_end);
}

void keys_set_loop_on(Keys *k, bool on)
{
    for (int i = 0; i < KEYS_SLOTS; i++)
        if (k->v[i].on && !k->v[i].out)
            engine_set_loop_on(&k->v[i].eng, on);
}

void keys_set_fade(Keys *k, int64_t frames)
{
    for (int i = 0; i < KEYS_SLOTS; i++)
        if (k->v[i].on)
            engine_set_fade(&k->v[i].eng, frames);
}

void keys_set_end_fade(Keys *k, int64_t frames)
{
    for (int i = 0; i < KEYS_SLOTS; i++)
        if (k->v[i].on)
            engine_set_end_fade(&k->v[i].eng, frames);
}

const Voice *keys_newest(const Keys *k)
{
    const Voice *v = NULL;
    for (int i = 0; i < KEYS_SLOTS; i++) {
        const Voice *c = &k->v[i];
        if (c->on && c->held && (!v || c->order > v->order))
            v = c;
    }
    return v;
}

const Voice *keys_shown(const Keys *k)
{
    const Voice *v = keys_newest(k);
    for (int i = 0; i < KEYS_SLOTS && !(v && v->held); i++) {
        const Voice *c = &k->v[i];
        if (c->on && !c->cut_len && (!v || c->order > v->order))
            v = c;
    }
    return v;
}

int keys_sounding(const Keys *k)
{
    int n = 0;
    for (int i = 0; i < KEYS_SLOTS; i++)
        n += k->v[i].on;
    return n;
}

static bool engine_silent(const Engine *e)
{
    return !e->playing && e->tail_left <= 0;
}

/* The level of a note for its next frame: full, unless it is dying away or
 * giving way to a newer note, and then one frame less is left of that. */
static float voice_gain(Voice *v)
{
    float g = 1;
    if (v->rel_len) {
        float t = (float)v->rel_left / (float)v->rel_len;
        if (--v->rel_left <= 0)
            v->on = false;
        g = t * t;
    }
    if (v->cut_len) {
        float t = (float)v->cut_left / (float)v->cut_len;
        if (--v->cut_left <= 0)
            v->on = false;
        g *= t * t;
    }
    return g;
}

#define CHUNK 256

/* Has the engine play `n` frames more, onto the end of what is kept of it. */
static void voice_pull(Voice *v, int n)
{
    int nch = v->eng.channels;
    float tmp[CHUNK * 2];
    while (n > 0) {
        if (v->have == KEYS_BUF) {
            /* Keep as much as the curve can reach back over. */
            int keep = 2 * KEYS_HALF;
            for (int c = 0; c < nch; c++)
                memmove(v->buf[c], v->buf[c] + KEYS_BUF - keep, sizeof(float) * (size_t)keep);
            v->have = keep;
        }
        int m = n < CHUNK ? n : CHUNK;
        if (m > KEYS_BUF - v->have) m = KEYS_BUF - v->have;
        bool silent = engine_silent(&v->eng);
        engine_render(&v->eng, tmp, m);
        for (int c = 0; c < nch; c++)
            for (int i = 0; i < m; i++)
                v->buf[c][v->have + i] = tmp[i * nch + c];
        v->have += m;
        v->got += m;
        v->quiet = silent ? v->quiet + m : 0;
        n -= m;
    }
}

static void voice_render(Voice *v, float *out, int frames)
{
    int nch = v->eng.channels;

    if (v->ratio == 1) {
        /* The root key: the note as the engine plays it. */
        float tmp[CHUNK * 2];
        while (frames > 0 && v->on) {
            int m = frames < CHUNK ? frames : CHUNK;
            engine_render(&v->eng, tmp, m);
            for (int i = 0; i < m && v->on; i++) {
                float g = voice_gain(v);
                for (int c = 0; c < nch; c++)
                    out[i * nch + c] += g * tmp[i * nch + c];
            }
            out += m * nch;
            frames -= m;
            if (engine_silent(&v->eng))
                v->on = false;
        }
        return;
    }

    double stretch = v->ratio > 1 ? (v->ratio < KEYS_STRETCH ? v->ratio : KEYS_STRETCH) : 1;
    int half = (int)ceil(KEYS_ZC * stretch);
    float w[2 * KEYS_HALF];
    for (int i = 0; i < frames && v->on; i++, out += nch) {
        double whole = floor(v->at);
        int64_t i0 = (int64_t)whole;
        if (i0 + half >= v->got)
            voice_pull(v, (int)(i0 + half + 1 - v->got));

        /* The frames from i0 - half + 1 to i0 + half, each weighed by the
         * curve where it lies from the place being read. */
        double x = (whole - v->at - (half - 1)) / stretch, dx = 1 / stretch;
        float sum = 0;
        for (int j = 0; j < 2 * half; j++, x += dx) {
            double t = fabs(x) * KERN_RES;
            int n = (int)t;
            if (n >= KEYS_ZC * KERN_RES) {
                w[j] = 0;
                continue;
            }
            w[j] = kern[n] + (float)(t - n) * (kern[n + 1] - kern[n]);
            sum += w[j];
        }
        /* Frames from before the note began are silence. */
        int64_t first = i0 - half + 1, base = v->got - v->have;
        int j0 = first < 0 ? (int)-first : 0;
        float g = voice_gain(v) / sum;
        for (int c = 0; c < nch; c++) {
            const float *src = v->buf[c] + (first + j0 - base);
            float acc = 0;
            for (int j = j0; j < 2 * half; j++)
                acc += w[j] * src[j - j0];
            out[c] += g * acc;
        }
        v->at += v->ratio;
        /* The note has ended once all that the curve reaches is silence. */
        if (v->quiet > 2 * half)
            v->on = false;
    }
}

void keys_mix(Keys *k, float *out, int frames)
{
    int nch = k->channels;
    bool any = false;
    for (int i = 0; i < KEYS_SLOTS; i++) {
        if (!k->v[i].on)
            continue;
        any = true;
        voice_render(&k->v[i], out, frames);
    }
    if (!any && k->limit >= 1)
        return;
    for (int i = 0; i < frames; i++, out += nch) {
        float peak = fabsf(out[0]);
        if (nch > 1 && fabsf(out[1]) > peak) peak = fabsf(out[1]);
        if (peak * k->limit > 1)
            k->limit = 1 / peak;
        if (k->limit < 1) {
            for (int c = 0; c < nch; c++)
                out[c] *= k->limit;
            /* It stays down while the output goes on coming within 1 dB of
             * full scale, so that a chord is held at one level rather than
             * turned down afresh at each of its peaks. */
            if (peak * k->limit > 0.89f) {
                k->hold_left = k->hold;
            } else if (k->hold_left > 0) {
                k->hold_left--;
            } else {
                k->limit *= k->recover;
                if (k->limit > 1) k->limit = 1;
            }
        }
    }
}
