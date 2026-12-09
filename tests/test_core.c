/* Tests for WAV loading and saving, loop-point helpers and the playback engine.
 * Usage: test_core path/to/reed.wav */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "engine.h"
#include "sample.h"

static int failures;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        if (cond) {                                       \
            printf("ok   ");                              \
        } else {                                          \
            printf("FAIL ");                              \
            failures++;                                   \
        }                                                 \
        printf(__VA_ARGS__);                              \
        printf("\n");                                     \
    } while (0)

static char tmpdir[64];

static char *tmp_path(const char *name)
{
    static char buf[4][160];
    static int i;
    char *p = buf[i++ % 4];
    snprintf(p, 160, "%s/%s", tmpdir, name);
    return p;
}

static void put32(FILE *f, uint32_t v) { fwrite(&v, 4, 1, f); }
static void put16(FILE *f, uint16_t v) { fwrite(&v, 2, 1, f); }

/* Writes a WAV holding `frames` frames of a ramp that differs per channel. */
static void write_wav(const char *path, int tag, int bits, int channels, int frames)
{
    FILE *f = fopen(path, "wb");
    int bytes = bits / 8;
    uint32_t data = (uint32_t)(frames * channels * bytes);
    fwrite("RIFF", 1, 4, f);
    put32(f, 36 + data);
    fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16);
    put16(f, (uint16_t)tag);
    put16(f, (uint16_t)channels);
    put32(f, 8000);
    put32(f, (uint32_t)(8000 * channels * bytes));
    put16(f, (uint16_t)(channels * bytes));
    put16(f, (uint16_t)bits);
    fwrite("data", 1, 4, f);
    put32(f, data);
    for (int i = 0; i < frames; i++) {
        for (int c = 0; c < channels; c++) {
            double v = (c ? -1 : 1) * (i / (double)frames - 0.5);
            if (tag == 3 && bits == 32) {
                float x = (float)v;
                fwrite(&x, 4, 1, f);
            } else if (tag == 3) {
                fwrite(&v, 8, 1, f);
            } else if (bits == 8) {
                fputc((int)lrint(v * 127) + 128, f);
            } else {
                int32_t x = (int32_t)lrint(v * (pow(2, bits - 1) - 1));
                fwrite(&x, (size_t)bytes, 1, f);
            }
        }
    }
    fclose(f);
}

static void test_formats(void)
{
    static const struct { int tag, bits, channels; double tol; } cases[] = {
        {1, 8, 1, 0.01}, {1, 16, 2, 1e-4}, {1, 24, 1, 1e-6}, {1, 32, 2, 1e-6},
        {3, 32, 1, 1e-6}, {3, 64, 2, 1e-6}, {1, 16, 6, 1e-4},
    };
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        char *path = tmp_path("fmt.wav");
        int frames = 1000;
        write_wav(path, cases[k].tag, cases[k].bits, cases[k].channels, frames);
        char *err = NULL;
        Sample *s = sample_load(path, &err);
        int want_ch = cases[k].channels > 2 ? 2 : cases[k].channels;
        double worst = 1;
        if (s && s->frames == frames && s->channels == want_ch) {
            worst = 0;
            for (int i = 0; i < frames; i++)
                for (int c = 0; c < s->channels; c++)
                    worst = fmax(worst, fabs(s->ch[c][i] - (c ? -1 : 1) * (i / (double)frames - 0.5)));
        }
        CHECK(worst <= cases[k].tol, "loads %s %d-bit, %d channel(s)",
              cases[k].tag == 3 ? "float" : "PCM", cases[k].bits, cases[k].channels);
        sample_free(s);
        free(err);
    }
}

static void test_bad_files(void)
{
    char *err = NULL;
    char *path = tmp_path("bad.wav");
    FILE *f = fopen(path, "wb");
    fputs("this is not audio at all", f);
    fclose(f);
    Sample *s = sample_load(path, &err);
    CHECK(!s && err && strlen(err) > 0, "rejects a file that is not WAV: %s", err ? err : "");
    free(err);

    err = NULL;
    s = sample_load(tmp_path("missing.wav"), &err);
    CHECK(!s && err, "reports a missing file: %s", err ? err : "");
    free(err);

    err = NULL;
    write_wav(path, 1, 16, 1, 0);
    s = sample_load(path, &err);
    CHECK(!s && err, "rejects a WAV with no audio: %s", err ? err : "");
    free(err);

    err = NULL;
    write_wav(path, 7, 8, 1, 400);
    s = sample_load(path, &err);
    CHECK(!s && err, "rejects compressed WAV: %s", err ? err : "");
    free(err);

    /* A data chunk that claims more than the file holds still loads what is there. */
    write_wav(path, 1, 16, 1, 1000);
    if (truncate(path, 44 + 600 * 2) != 0)
        perror("truncate");
    err = NULL;
    s = sample_load(path, &err);
    CHECK(s && s->frames == 600, "loads the audio present in a cut-off file");
    sample_free(s);
    free(err);
}

static int count_chunks(const char *path, const char *id, long *data_off, long *data_len)
{
    FILE *f = fopen(path, "rb");
    unsigned char h[12];
    int n = 0;
    if (!f || fread(h, 1, 12, f) != 12)
        return -1;
    uint32_t riff;
    memcpy(&riff, h + 4, 4);
    fseek(f, 0, SEEK_END);
    long total = ftell(f);
    if ((long)riff + 8 != total)
        n = -100; /* RIFF size must match the file */
    fseek(f, 12, SEEK_SET);
    while (fread(h, 1, 8, f) == 8) {
        uint32_t size;
        memcpy(&size, h + 4, 4);
        if (!memcmp(h, id, 4))
            n++;
        if (!memcmp(h, "data", 4) && data_off) {
            *data_off = ftell(f);
            *data_len = (long)size;
        }
        fseek(f, (long)(size + (size & 1)), SEEK_CUR);
    }
    fclose(f);
    return n;
}

static void test_save(const Sample *s, const char *fixture)
{
    char *out = tmp_path("saved.wav"), *err = NULL;
    int64_t ls = 12345, le = 23456;
    CHECK(sample_save(s, out, ls, le, &err), "saves a copy with loop points");
    free(err);

    Sample *t = sample_load(out, &err);
    CHECK(t && t->has_loop && t->loop_start == ls && t->loop_end == le,
          "saved loop points are read back (%lld..%lld)",
          t ? (long long)t->loop_start : -1, t ? (long long)t->loop_end : -1);
    CHECK(t && t->frames == s->frames &&
          !memcmp(t->ch[0], s->ch[0], sizeof(float) * (size_t)s->frames),
          "saved audio is identical to the source");

    long off_a = 0, len_a = 0, off_b = 0, len_b = 0;
    count_chunks(fixture, "data", &off_a, &len_a);
    int smpl = count_chunks(out, "smpl", &off_b, &len_b);
    CHECK(smpl == 1 && len_a == len_b, "saved file is a well-formed WAV with one smpl chunk");

    /* Saving a file that already has a loop replaces the loop, keeps the root note. */
    if (t) {
        t->raw[12 + 8 + 16 + 8 + len_b + (len_b & 1) + 8 + 12] = 67; /* MIDI unity note */
        char *out2 = tmp_path("saved2.wav");
        CHECK(sample_save(t, out2, 100, 200, &err), "saves over an existing loop");
        Sample *u = sample_load(out2, &err);
        CHECK(u && u->has_loop && u->loop_start == 100 && u->loop_end == 200 &&
              count_chunks(out2, "smpl", NULL, NULL) == 1,
              "the old loop is replaced, not duplicated");
        long o = 0, l = 0;
        count_chunks(out2, "data", &o, &l);
        CHECK(u && u->raw[o + l + (l & 1) + 8 + 12] == 67, "the file's root note is kept");
        sample_free(u);

        /* Saving onto the file being edited must work too. */
        CHECK(sample_save(t, out, 300, 400, &err), "saves over its own source file");
        u = sample_load(out, &err);
        CHECK(u && u->loop_start == 300 && u->loop_end == 400 && u->frames == s->frames,
              "the overwritten file is intact");
        sample_free(u);
    }
    sample_free(t);

    err = NULL;
    CHECK(!sample_save(s, "/nonexistent-dir/x.wav", ls, le, &err) && err,
          "reports a save that cannot be written: %s", err ? err : "");
    free(err);
}

static int rising(const Sample *s, int64_t i)
{
    return i > 0 && i < s->frames && s->mix[i - 1] < 0 && s->mix[i] >= 0;
}

static void test_analysis(const Sample *s)
{
    int bad = 0;
    for (int t = 0; t < 400; t++) {
        int64_t a = rand() % s->frames, len = 1 + rand() % (t < 200 ? 300 : 30000);
        int64_t b = a + len > s->frames ? s->frames : a + len;
        float mn, mx;
        if (!sample_peaks(s, 0, a, b, &mn, &mx)) {
            bad++;
            continue;
        }
        /* Peaks may be taken over a slightly wider span, never a narrower one. */
        int64_t slack = (b - a) / 4 + 1, wa = a - slack < 0 ? 0 : a - slack;
        int64_t wb = b + slack > s->frames ? s->frames : b + slack;
        float tmn = INFINITY, tmx = -INFINITY, wmn = INFINITY, wmx = -INFINITY;
        for (int64_t i = wa; i < wb; i++) {
            float v = s->ch[0][i];
            if (i >= a && i < b) {
                tmn = fminf(tmn, v);
                tmx = fmaxf(tmx, v);
            }
            wmn = fminf(wmn, v);
            wmx = fmaxf(wmx, v);
        }
        if (mn > tmn || mx < tmx || mn < wmn || mx > wmx)
            bad++;
    }
    CHECK(bad == 0, "waveform peaks match the samples (%d bad ranges)", bad);
    float mn, mx;
    CHECK(!sample_peaks(s, 0, 50, 50, &mn, &mx) && !sample_peaks(s, 0, s->frames, s->frames + 9, &mn, &mx),
          "empty ranges have no peaks");

    bad = 0;
    for (int t = 0; t < 300; t++) {
        int64_t pos = rand() % s->frames, radius = 1 + rand() % 400;
        int64_t lo = rand() % 2 ? 0 : pos - rand() % 50, hi = rand() % 2 ? s->frames : pos + rand() % 50;
        int64_t z = sample_zero_near(s, pos, radius, lo, hi), best = -1;
        for (int64_t i = pos - radius; i <= pos + radius; i++) {
            if (i < lo || i > hi || !rising(s, i))
                continue;
            if (best < 0 || llabs(i - pos) < llabs(best - pos))
                best = i;
        }
        if ((z < 0) != (best < 0) || (z >= 0 && (!rising(s, z) || llabs(z - pos) != llabs(best - pos))))
            bad++;

        int dir = rand() % 2 ? 1 : -1;
        int64_t n = sample_zero_step(s, pos, dir, 0, s->frames), want = -1;
        for (int64_t i = pos + dir; i >= 0 && i <= s->frames; i += dir)
            if (rising(s, i)) {
                want = i;
                break;
            }
        if (n != want)
            bad++;
    }
    CHECK(bad == 0, "zero-crossing search finds the nearest and next crossings (%d wrong)", bad);

    int64_t ls, le;
    sample_default_loop(s, &ls, &le);
    double a = ls / (double)s->rate, b = le / (double)s->rate;
    CHECK(ls < le && a > 0.15 && b < 1.65 && b - a > 0.3 && rising(s, ls) && rising(s, le),
          "the starting loop sits in the sustain, on zero crossings (%.3f..%.3f s)", a, b);
}

static void test_engine(const Sample *s)
{
    enum { N = 6000 };
    static float out[N];
    Engine e;
    int64_t ls = 1000, le = 1800;

    engine_init(&e, s->ch[0], NULL, 1, s->frames, s->rate);
    engine_set_loop(&e, ls, le, false);
    engine_render(&e, out, 64);
    int silent = 1;
    for (int i = 0; i < 64; i++)
        silent &= out[i] == 0;
    CHECK(silent, "stopped engine is silent");

    engine_play(&e, 0);
    for (int i = 0; i < N; i += 37) /* uneven blocks, like a real device */
        engine_render(&e, out + i, i + 37 > N ? N - i : 37);
    int bad = 0;
    for (int i = 0; i < N; i++) {
        int64_t f = i < le ? i : ls + (i - ls) % (le - ls);
        bad += out[i] != s->ch[0][f];
    }
    CHECK(bad == 0, "plays the attack, then repeats the loop sample-exactly (%d wrong)", bad);
    CHECK(e.playing && e.pos == ls + (N - ls) % (le - ls), "playhead ends up inside the loop");

    /* Move the end later while playing: no jump, the longer loop is used. */
    int64_t at = e.pos;
    engine_set_loop(&e, ls, 2500, false);
    engine_render(&e, out, 2000);
    bad = 0;
    for (int i = 0; i < 2000; i++) {
        int64_t f = ls + (at - ls + i) % (2500 - ls);
        bad += out[i] != s->ch[0][f];
    }
    CHECK(bad == 0, "a later loop end takes effect without a jump");

    /* Drag the end back past the playhead: the marker sweeps down to and
     * past the playhead, yet the pass being played runs on to the end it was
     * heading for, and only then does the loop take its new, shorter length. */
    while (e.pos != 2200)
        engine_render(&e, out, 1);
    for (int64_t end = 2480; end >= 1500; end -= 20) {
        engine_set_loop(&e, ls, end, true);
        engine_render(&e, out, 1);
    }
    engine_set_loop(&e, ls, 1500, false);
    CHECK(e.playing && e.pos == 2250 && e.wrap_at == 2500,
          "dragging the loop end back past the playhead does not move the playhead");
    engine_render(&e, out, 3000);
    bad = 0;
    for (int i = 0; i < 3000; i++) {
        int64_t f = i < 250 ? 2250 + i : ls + (i - 250) % (1500 - ls);
        bad += out[i] != s->ch[0][f];
    }
    CHECK(bad == 0, "the current pass finishes at the old end, then the shorter loop repeats "
                    "(%d wrong)", bad);
    CHECK(e.pos >= ls && e.pos < 1500 && e.wrap_at == 1500, "the new end is in force after the wrap");

    /* A drag that goes on over several passes: each pass takes the end as it
     * stands when the pass begins. */
    engine_set_loop(&e, ls, 1400, true);
    engine_render(&e, out, (int)(1500 - e.pos));
    CHECK(e.pos == ls && e.wrap_at == 1400, "during a drag the pass under way keeps its length");
    engine_set_loop(&e, ls, 1300, true);
    engine_render(&e, out, 400);
    CHECK(out[399] == s->ch[0][1399] && e.pos == ls && e.wrap_at == 1300,
          "and each new pass takes the end where the marker then is");
    engine_set_loop(&e, ls, 1500, false);

    /* Dropped still ahead of the playhead: the current pass ends there. */
    while (e.pos != 1200)
        engine_render(&e, out, 1);
    engine_set_loop(&e, ls, 1400, true);
    engine_set_loop(&e, ls, 1300, true);
    CHECK(e.wrap_at == 1500, "a pass is not shortened while the end is still moving");
    engine_set_loop(&e, ls, 1300, false);
    engine_render(&e, out, 100);
    CHECK(out[99] == s->ch[0][1299] && e.pos == ls,
          "an end left ahead of the playhead applies to the current pass");

    /* While a pass is finishing past the marker, moving the end later than
     * where it is heading extends it at once. */
    engine_set_loop(&e, ls, 1500, false);
    while (e.pos != 1400)
        engine_render(&e, out, 1);
    engine_set_loop(&e, ls, 1200, true);
    engine_set_loop(&e, ls, 1600, true);
    engine_render(&e, out, 200);
    CHECK(out[199] == s->ch[0][1599] && e.pos == ls, "a later end takes effect at once");

    /* A finishing pass still gives way to a click elsewhere. */
    engine_set_loop(&e, ls, 1500, false);
    while (e.pos != 1400)
        engine_render(&e, out, 1);
    engine_set_loop(&e, ls, 1200, false);
    engine_seek(&e, 1050);
    engine_render(&e, out, 150);
    CHECK(e.pos == ls && e.wrap_at == 1200, "moving the playhead by hand drops the unfinished pass");
    engine_set_loop(&e, ls, 1500, false);

    /* Move the start past the playhead: it plays on and falls into the new loop. */
    engine_play(&e, 1100);
    engine_set_loop(&e, 1300, 1500, false);
    engine_render(&e, out, 3000);
    CHECK(e.playing && e.pos >= 1300 && e.pos < 1500, "a later loop start is picked up");

    /* Loop off: the note plays out to its end and stops. */
    engine_set_loop_on(&e, false);
    int64_t left = s->frames - e.pos;
    int rendered = 0;
    float last = 0;
    while (e.playing && rendered < s->frames + 10) {
        engine_render(&e, out, 1);
        last = out[0];
        rendered++;
    }
    CHECK(!e.playing && rendered == left && last == s->ch[0][s->frames - 1],
          "with looping off the note plays to its last sample and stops");
    engine_render(&e, out, 500);
    silent = 1;
    for (int i = 0; i < 500; i++)
        silent &= out[i] == 0;
    CHECK(silent, "nothing sounds after the note ends");

    /* Starting past the loop end plays the release, even with looping on. */
    engine_set_loop_on(&e, true);
    engine_play(&e, 1600);
    engine_render(&e, out, 2000);
    CHECK(e.pos == 3600, "playing from after the loop is not pulled back into it");

    /* Stop fades out quickly instead of cutting. */
    engine_stop(&e);
    engine_render(&e, out, 1000);
    int tail = 0;
    for (int i = 0; i < 1000; i++)
        if (out[i] != 0)
            tail = i + 1;
    CHECK(!e.playing && tail > 0 && tail <= e.fade_len && fabsf(out[tail - 1]) < 0.05f,
          "stop fades out within %d samples", e.fade_len);

    /* A loop that runs to the very end of the file wraps too. */
    engine_set_loop(&e, s->frames - 500, s->frames, false);
    engine_play(&e, s->frames - 100);
    engine_render(&e, out, 1000);
    CHECK(e.playing && e.pos >= s->frames - 500, "a loop ending at the last sample repeats");

    /* Stereo output is interleaved. */
    static float st[200];
    engine_init(&e, s->ch[0], s->ch[0] + 1, 2, s->frames - 1, s->rate);
    engine_play(&e, 0);
    engine_render(&e, st, 100);
    bad = 0;
    for (int i = 0; i < 100; i++)
        bad += st[2 * i] != s->ch[0][i] || st[2 * i + 1] != s->ch[0][i + 1];
    CHECK(bad == 0, "two channels are rendered interleaved");
}

/* Shortening a loop while it plays: the pass under way must come out exactly
 * as if nothing had been changed, and the very next pass must wrap at the new
 * end. Checked for an end set in one go and for one dragged there. */
static void test_shortened_loop(const Sample *s)
{
    enum { LS = 2000, OLD_END = 6000, NEW_END = 3000, AT = 4500 };
    static float ref_out[OLD_END + 8], out[OLD_END + 8], next[3 * (NEW_END - LS)];

    for (int dragged = 0; dragged <= 1; dragged++) {
        const char *how = dragged ? "dragged" : "set";
        Engine ref, e;
        engine_init(&ref, s->ch[0], NULL, 1, s->frames, s->rate);
        engine_set_loop(&ref, LS, OLD_END, false);
        e = ref;
        engine_play(&ref, 0);
        engine_play(&e, 0);

        /* Play into the first pass, then shorten the loop to end behind the playhead. */
        engine_render(&ref, ref_out, AT);
        engine_render(&e, out, AT);
        int n = AT;
        if (dragged) {
            for (int64_t end = OLD_END - 100; end > NEW_END; end -= 100) {
                engine_set_loop(&e, LS, end, true);
                engine_render(&ref, ref_out + n, 1);
                engine_render(&e, out + n, 1);
                n++;
            }
            engine_set_loop(&e, LS, NEW_END, true);
        }
        engine_set_loop(&e, LS, NEW_END, false);
        CHECK(e.loop_end == NEW_END && e.pos == ref.pos && e.pos > NEW_END,
              "end %s back past the playhead: the playhead is not moved", how);

        /* The rest of that pass, and the jump back to the loop start. */
        engine_render(&ref, ref_out + n, OLD_END + 8 - n);
        engine_render(&e, out + n, OLD_END + 8 - n);
        CHECK(!memcmp(out, ref_out, sizeof out) && out[OLD_END - 1] == s->ch[0][OLD_END - 1] &&
              out[OLD_END] == s->ch[0][LS],
              "end %s back: the pass already playing sounds exactly as if untouched, "
              "up to the old end", how);

        /* From here on every pass has the new length. */
        engine_render(&e, next, 3 * (NEW_END - LS));
        int bad = 0;
        for (int i = 0; i < 3 * (NEW_END - LS); i++)
            bad += next[i] != s->ch[0][LS + (8 + i) % (NEW_END - LS)];
        CHECK(bad == 0 && e.wrap_at == NEW_END,
              "end %s back: the following pass wraps at the new end, and so do the next "
              "(%d wrong)", how, bad);
    }
}

/* Moving the whole loop along the note while it plays, as a drag inside the
 * loop does: both ends change together and the length stays the same. The
 * playhead must not jump, and the loop must be picked up where it now is. */
static void test_shift_loop(const Sample *s)
{
    enum { LS = 2000, LEN = 1000, RIGHT = 300, LEFT = 600 };
    static float out[8 * LEN];
    const float *src = s->ch[0];
    Engine e;
    engine_init(&e, src, NULL, 1, s->frames, s->rate);
    engine_set_loop(&e, LS, LS + LEN, false);
    engine_play(&e, 0);
    engine_render(&e, out, LS + LEN / 2);

    /* Later: dragged there in small steps while the pass plays on. */
    int n = 0;
    for (int d = 20; d <= RIGHT; d += 20) {
        engine_set_loop(&e, LS + d, LS + LEN + d, true);
        engine_render(&e, out + n++, 1);
    }
    engine_set_loop(&e, LS + RIGHT, LS + LEN + RIGHT, false);
    engine_render(&e, out + n, 4 * LEN - n);
    int bad = 0;
    for (int i = 0; i < 4 * LEN; i++) {
        int64_t pos = LS + LEN / 2 + i;
        if (pos >= LS + LEN + RIGHT)
            pos = LS + RIGHT + (pos - (LS + RIGHT)) % LEN;
        bad += out[i] != src[pos];
    }
    CHECK(bad == 0 && e.loop_end - e.loop_start == LEN && e.wrap_at == LS + LEN + RIGHT,
          "a loop moved later while it plays: the pass plays straight on to the moved end, "
          "then the loop repeats where it now is, at the same length (%d wrong)", bad);

    /* Earlier, to end behind the playhead: the pass finishes where it was
     * heading, then the loop is picked up at its new place. */
    int64_t at = e.pos, old_end = LS + LEN + RIGHT, ls = LS + RIGHT - LEFT;
    while (e.pos < ls + LEN + 50) {
        engine_render(&e, out, 1);
        at = e.pos;
    }
    n = 0;
    for (int d = 20; d <= LEFT; d += 20) {
        engine_set_loop(&e, LS + RIGHT - d, old_end - d, true);
        engine_render(&e, out + n++, 1);
    }
    engine_set_loop(&e, ls, ls + LEN, false);
    engine_render(&e, out + n, 4 * LEN - n);
    bad = 0;
    for (int i = 0; i < 4 * LEN; i++) {
        int64_t pos = at + i;
        if (pos >= old_end)
            pos = ls + (pos - old_end) % LEN;
        bad += out[i] != src[pos];
    }
    CHECK(bad == 0 && e.playing && e.pos >= ls && e.pos < ls + LEN && e.wrap_at == ls + LEN,
          "a loop moved earlier, to behind the playhead: the pass finishes where it was "
          "heading, then the loop repeats where it now is (%d wrong)", bad);
}

/* How alike the n frames before `end` and the n frames before `into` are,
 * worked out here on its own: their correlation over the fade, or over 50 ms
 * if the fade is shorter, kept between 0 and 1. `r` is the second channel of
 * a stereo note, or NULL. */
static double alike(const float *l, const float *r, int rate, int64_t end, int64_t into, int64_t n)
{
    int64_t m = n > rate / 20 ? n : rate / 20;
    if (m > into) m = into;
    double ab = 0, aa = 0, bb = 0;
    for (int64_t k = 1; k <= m; k++) {
        ab += (double)l[end - k] * l[into - k] + (r ? (double)r[end - k] * r[into - k] : 0);
        aa += (double)l[end - k] * l[end - k] + (r ? (double)r[end - k] * r[end - k] : 0);
        bb += (double)l[into - k] * l[into - k] + (r ? (double)r[into - k] * r[into - k] : 0);
    }
    if (aa == 0 || bb == 0)
        return 1;
    return fmin(fmax(ab / sqrt(aa * bb), 0), 1);
}

/* What a pass plays at `pos` when it wraps at `wrap` with a fade of n frames:
 * the note as recorded, except over the last n frames, where the n frames
 * that lead up to `ls` fade in. With like = 1 the two are added as 1 - x and
 * x; the less alike they are, the more both are raised to hold the level. */
static float faded(const float *src, int64_t pos, int64_t wrap, int64_t n, int64_t ls, double like)
{
    int64_t j = pos - (wrap - n);
    if (j < 0)
        return src[pos];
    double x = (double)(j + 1) / (double)(n + 1);
    double lift = 1 / sqrt(1 - 2 * (1 - like) * x * (1 - x));
    return (float)((1 - x) * lift) * src[pos] + (float)(x * lift) * src[ls - n + j];
}

/* The lowest and highest level of v between `from` and `to`, in dB against
 * the level on either side, taking the level over one period at a time. */
static void level_range(const float *v, int from, int to, int period, double *lo, double *hi)
{
    double acc = 0, before = 0, after = 0;
    for (int i = 0; i < period; i++) {
        before += (double)v[from - 2 * period + i] * v[from - 2 * period + i];
        after += (double)v[to + period + i] * v[to + period + i];
        acc += (double)v[from - period + i] * v[from - period + i];
    }
    double ref = sqrt(before * after);
    *lo = *hi = 10 * log10(acc / ref);
    for (int i = from; i < to + period; i++) {
        acc += (double)v[i] * v[i] - (double)v[i - period] * v[i - period];
        double db = 10 * log10(acc / ref);
        if (db < *lo) *lo = db;
        if (db > *hi) *hi = db;
    }
}

static float max_step(const float *v, int from, int to)
{
    float worst = 0;
    for (int i = from + 1; i < to; i++)
        worst = fmaxf(worst, fabsf(v[i] - v[i - 1]));
    return worst;
}

static void play_loop(Engine *e, const Sample *s, int64_t ls, int64_t le, int64_t fade)
{
    engine_init(e, s->ch[0], NULL, 1, s->frames, s->rate);
    engine_set_loop(e, ls, le, false);
    engine_set_fade(e, fade);
    engine_play(e, 0);
}

static void test_loop_fade(const Sample *s)
{
    enum { N = 60000 };
    static float out[N], hard[N];
    const float *src = s->ch[0];
    Engine e;

    /* A loop that clicks badly: it ends on a crest and starts in a trough. */
    int64_t ls = 9000, le = 21000;
    for (int64_t i = 9000; i < 9200; i++)
        if (src[i] < src[ls]) ls = i;
    for (int64_t i = 21000; i < 21200; i++)
        if (src[i - 1] > src[le - 1]) le = i;
    int64_t len = le - ls, n = 441;
    double like = alike(src, NULL, s->rate, le, ls, n);
    float natural = max_step(src, 0, (int)s->frames), jump = fabsf(src[ls] - src[le - 1]);

    play_loop(&e, s, ls, le, 0);
    engine_render(&e, hard, N);
    CHECK(jump > 8 * natural && max_step(hard, 0, N) == jump,
          "without a fade this loop jumps by %.2f at its seam, %.0f times the steepest step "
          "in the note", jump, jump / natural);

    play_loop(&e, s, ls, le, n);
    for (int i = 0; i < N; i += 53)
        engine_render(&e, out + i, i + 53 > N ? N - i : 53);
    int early = 0, wrong = 0;
    double worst = 0;
    for (int i = 0; i < N; i++) {
        int64_t pos = i < le ? i : ls + (i - ls) % len;
        if (pos < le - n && i < le)
            early += out[i] != src[pos];
        else if (pos < le - n)
            wrong += out[i] != src[pos];
        else
            worst = fmax(worst, fabs(out[i] - faded(src, pos, le, n, ls, like)));
    }
    CHECK(early == 0, "with a fade the attack and the first pass up to the fade play exactly "
                      "as recorded (%d samples differ)", early);
    CHECK(wrong == 0 && worst < 1e-6,
          "each pass plays the loop as recorded, then fades in the stretch before the loop "
          "start over its last %d samples (%d wrong, off by %.1e)", (int)n, wrong, worst);
    CHECK(max_step(out, 0, N) <= natural + 2.0f / (float)(n + 1) && e.playing &&
          e.pos == ls + (N - ls) % len,
          "the faded loop comes round without a click: steepest step %.3f, in the note %.3f",
          max_step(out, 0, N), natural);
    CHECK(fabsf(out[le - 1] - src[ls - 1]) < 0.01f && out[le] == src[ls],
          "the fade ends on the sample before the loop start and runs into the loop start");

    /* The fade is no longer than the loop, nor than what precedes the loop. */
    CHECK(engine_fade_len(441, 5000, 9000) == 441 && engine_fade_len(441, 100, 9000) == 100 &&
          engine_fade_len(441, 5000, 5300) == 300 && engine_fade_len(441, 0, 9000) == 0 &&
          engine_fade_len(0, 5000, 9000) == 0 && engine_fade_len(-5, 5000, 9000) == 0,
          "the fade is limited to the loop length and to the note before the loop start");
    static const struct { int64_t ls, le, want; } limits[] = {
        {100, 9000, 100}, {5000, 5300, 300}, {0, 4000, 0}, {1, 3, 1},
    };
    for (size_t k = 0; k < sizeof limits / sizeof limits[0]; k++) {
        int64_t a = limits[k].ls, b = limits[k].le, m = limits[k].want;
        play_loop(&e, s, a, b, 441);
        engine_render(&e, out, (int)b + 3 * (int)(b - a));
        worst = 0;
        for (int i = 0; i < b + 3 * (b - a); i++) {
            int64_t pos = i < b ? i : a + (i - a) % (b - a);
            worst = fmax(worst, fabs(out[i] - faded(src, pos, b, m, a,
                                                    alike(src, NULL, s->rate, b, a, m))));
        }
        CHECK(worst < 1e-6, "a loop from %d to %d fades over %d samples (off by %.1e)",
              (int)a, (int)b, (int)m, worst);
    }

    /* Changing the fade while the loop plays. */
    double like1000 = alike(src, NULL, s->rate, le, ls, 1000);
    play_loop(&e, s, ls, le, n);
    engine_render(&e, out, (int)le - 2000);
    engine_set_fade(&e, 1000);
    engine_render(&e, out, 2000 + (int)len);
    worst = 0;
    for (int i = 0; i < 2000 + len; i++) {
        int64_t pos = i < 2000 ? le - 2000 + i : ls + (i - 2000);
        worst = fmax(worst, fabs(out[i] - faded(src, pos, le, 1000, ls, like1000)));
    }
    CHECK(worst < 1e-6 && e.playing && e.pos == ls,
          "a fade set while the loop plays is used from the pass being played, which plays on "
          "(off by %.1e)", worst);

    engine_render(&e, out, (int)len - 500); /* now half way through a 1000 sample fade */
    engine_set_fade(&e, 200);
    engine_render(&e, out, 500 + (int)len);
    worst = 0;
    for (int i = 0; i < 500 + len; i++) {
        int64_t pos = i < 500 ? le - 500 + i : ls + (i - 500);
        worst = fmax(worst, fabs(out[i] - faded(src, pos, le, i < 500 ? 1000 : 200, ls,
                                                i < 500 ? like1000
                                                        : alike(src, NULL, s->rate, le, ls, 200))));
    }
    CHECK(worst < 1e-6 && e.pos == ls,
          "a pass that is already blending finishes its fade; the next pass has the new one "
          "(off by %.1e)", worst);

    /* Lengthened to beyond where the playhead is: the fade starts from there,
     * from nothing, over what is left of the pass. */
    engine_render(&e, out, (int)len - 300);
    engine_set_fade(&e, 2000);
    engine_render(&e, out, 300);
    worst = 0;
    for (int i = 0; i < 300; i++)
        worst = fmax(worst, fabs(out[i] - faded(src, le - 300 + i, le, 300, ls,
                                                alike(src, NULL, s->rate, le, ls, 300))));
    CHECK(worst < 1e-6 && e.pos == ls,
          "a fade lengthened past the playhead starts where the playhead is (off by %.1e)", worst);

    /* Moving the markers while a pass is blending: it comes round where it
     * was heading, and the loop is where the markers are from then on. */
    engine_set_fade(&e, 1000);
    engine_render(&e, out, (int)len - 600);
    engine_set_loop(&e, ls + 700, le + 900, true);
    engine_set_loop(&e, ls + 700, le + 900, false);
    CHECK(e.wrap_at == le, "a pass that is blending keeps its end when the end marker moves");
    engine_render(&e, out, 600 + 700 + (int)(le + 900 - (ls + 700)));
    worst = 0;
    for (int i = 0; i < 600 + 700 + (le + 900 - (ls + 700)); i++) {
        float want = i < 600 ? faded(src, le - 600 + i, le, 1000, ls, like1000)
                             : faded(src, ls + i - 600, le + 900, 1000, ls + 700,
                                     alike(src, NULL, s->rate, le + 900, ls + 700, 1000));
        worst = fmax(worst, fabs(out[i] - want));
    }
    CHECK(worst < 1e-6 && e.pos == ls + 700 && e.wrap_at == le + 900,
          "it lands on the start it was fading in, then loops between the moved markers "
          "(off by %.1e)", worst);

    /* Both markers moved to before the start it was fading in: the loop must
     * not be left behind. */
    engine_set_loop(&e, ls, le, false);
    engine_seek(&e, le - 600);
    engine_render(&e, out, 100);
    engine_set_loop(&e, 2000, ls, false);
    engine_set_loop(&e, 2000, 4000, false);
    engine_render(&e, out, 500 + 4096);
    CHECK(e.playing && e.pos >= 2000 && e.pos < 4000 && e.wrap_at == 4000 &&
          max_step(out, 0, 500 + 4096) <= natural + 2.0f / (float)e.fade_len,
          "a loop moved clear of a blend under way is still picked up, without a click");

    /* Looping turned off during a fade: the note plays on through the end
     * marker, and what had faded in fades away again. */
    play_loop(&e, s, ls, le, 1000);
    engine_render(&e, out, (int)le - 500);
    engine_set_loop_on(&e, false);
    engine_render(&e, out, 2000);
    wrong = 0;
    for (int i = e.fade_len; i < 2000; i++)
        wrong += out[i] != src[le - 500 + i];
    CHECK(wrong == 0 && e.playing && e.pos == le + 1500 &&
          max_step(out, 0, 2000) <= natural + 2.0f / (float)e.fade_len,
          "looping turned off during a fade lets the note play out, without a click");

    /* Stopping or moving the playhead during a fade does not click either. */
    for (int how = 0; how < 2; how++) {
        play_loop(&e, s, ls, le, 1000);
        engine_render(&e, out, (int)le - 400);
        if (how)
            engine_seek(&e, 15000);
        else
            engine_stop(&e);
        engine_render(&e, out + le - 400, 600);
        float worst_step = max_step(out, (int)le - 600, (int)le + 200);
        CHECK(worst_step <= natural + 2.0f / (float)e.fade_len && !e.xf_len,
              "%s during a fade does not click (steepest step %.3f)",
              how ? "moving the playhead" : "stopping", worst_step);
    }

    /* Both channels are faded. */
    static float st[2 * 3000];
    double both = alike(src, src + 7, s->rate, 2500, 1500, 300);
    engine_init(&e, src, src + 7, 2, s->frames - 7, s->rate);
    engine_set_loop(&e, 1500, 2500, false);
    engine_set_fade(&e, 300);
    engine_play(&e, 0);
    engine_render(&e, st, 3000);
    worst = 0;
    for (int i = 0; i < 3000; i++) {
        int64_t pos = i < 2500 ? i : 1500 + (i - 1500) % 1000;
        worst = fmax(worst, fabs(st[2 * i] - faded(src, pos, 2500, 300, 1500, both)));
        worst = fmax(worst, fabs(st[2 * i + 1] - faded(src + 7, pos, 2500, 300, 1500, both)));
    }
    CHECK(worst < 1e-6, "both channels are faded alike, by how alike the two sides are over both "
                        "(off by %.1e)", worst);
}

/* The level of a held note must hold through the fade. Adding the two sides
 * as 1 - x and x does that only when they are in step; when they are not,
 * they partly cancel and the note sags in the middle. */
static void test_fade_level(const Sample *s)
{
    enum { RATE = 48000, PERIOD = 240, FRAMES = 3 * RATE, LS = 100 * PERIOD, TURNS = 150 };
    /* A tone and the same tone a quarter cycle on: played through the same
     * loop, the two give the level of the result at every sample. */
    static float tone[FRAMES], quad[FRAMES], out[FRAMES], out_quad[FRAMES], straight[FRAMES];
    for (int i = 0; i < FRAMES; i++) {
        tone[i] = 0.5f * (float)sin(2 * M_PI * i / PERIOD);
        quad[i] = 0.5f * (float)cos(2 * M_PI * i / PERIOD);
    }
    Engine e, q;
    engine_init(&e, tone, NULL, 1, FRAMES, RATE);
    engine_init(&q, quad, NULL, 1, FRAMES, RATE);

    float go, gi;
    double worst = 0, most = 0;
    for (int i = 0; i <= 100; i++) {
        engine_fade_gains(1, i / 100.0, &go, &gi);
        worst = fmax(worst, fabs(go + gi - 1));
        engine_fade_gains(0, i / 100.0, &go, &gi);
        worst = fmax(worst, fabs((double)go * go + (double)gi * gi - 1));
        most = fmax(most, go + gi);
    }
    engine_fade_gains(0.3, 0, &go, &gi);
    worst = fmax(worst, fabs(go - 1) + fabs(gi));
    engine_fade_gains(0.3, 1, &go, &gi);
    worst = fmax(worst, fabs(go) + fabs(gi - 1));
    CHECK(worst < 1e-6 && most < 1.4143,
          "sides that are alike are added as 1 - x and x; unrelated sides keep their power, "
          "raised by 3 dB in the middle at most (%.2f dB)", 20 * log10(most / 1.0));

    /* The same tone on both sides of the loop point, in step and out of step. */
    static const struct { int shift; double like; const char *name; } phases[] = {
        {0, 1, "in step"}, {PERIOD / 6, 0.5, "a sixth of a cycle out of step"},
        {PERIOD / 4, 0, "a quarter cycle out of step"},
    };
    for (size_t k = 0; k < sizeof phases / sizeof phases[0]; k++) {
        int le = LS + TURNS * PERIOD + phases[k].shift;
        double short_like = engine_fade_like(&e, le, LS, 168);
        CHECK(fabs(short_like - phases[k].like) < 0.01 &&
              fabs(engine_fade_like(&e, le, LS, 4800) - phases[k].like) < 0.01,
              "a loop whose sides are %s is measured as %.2f alike, also for a fade shorter "
              "than one cycle", phases[k].name, short_like);

        for (int n = 168; n <= 4800; n += 4800 - 168) { /* 3.5 ms and 100 ms */
            engine_set_loop(&e, LS, le, false);
            engine_set_loop(&q, LS, le, false);
            engine_set_fade(&e, n);
            engine_set_fade(&q, n);
            engine_play(&e, 0);
            engine_play(&q, 0);
            engine_render(&e, out, le);
            engine_render(&q, out_quad, le);
            double lo = 0, hi = 0, dip = 0;
            for (int i = le - n; i < le; i++) {
                double db = 20 * log10(hypot(out[i], out_quad[i]) / 0.5);
                lo = fmin(lo, db);
                hi = fmax(hi, db);
                dip = fmin(dip, 20 * log10(hypot(faded(tone, i, le, n, LS, 1),
                                                 faded(quad, i, le, n, LS, 1)) / 0.5));
            }
            CHECK(lo > -0.05 && hi < 0.05 && fabs(dip - 20 * log10(sqrt((1 + phases[k].like) / 2))) < 0.05,
                  "%s, %s fade: the level holds through the fade (%+.2f to %+.2f dB; added "
                  "straight it would dip by %.2f dB)", phases[k].name,
                  n == 168 ? "3.5 ms" : "100 ms", lo, hi, -dip);
        }
    }

    /* Two full-scale sides that are unrelated on the whole but both high at
     * once for part of the fade: lifted in full they would go past full
     * scale there, so the lift is held to what there is room for. */
    static float square[FRAMES];
    for (int i = 0; i < FRAMES; i++)
        square[i] = i % PERIOD < PERIOD / 2 ? 0.95f : -0.95f;
    engine_init(&e, square, NULL, 1, FRAMES, RATE);
    int le = LS + TURNS * PERIOD + PERIOD / 4;
    double raw = alike(square, NULL, RATE, le, LS, 4800), held = engine_fade_like(&e, le, LS, 4800);
    engine_set_loop(&e, LS, le, false);
    engine_set_fade(&e, 4800);
    engine_play(&e, 0);
    engine_render(&e, out, le);
    float top = 0, plain = 0, full = 0;
    for (int i = le - 4800; i < le; i++) {
        top = fmaxf(top, fabsf(out[i]));
        plain = fmaxf(plain, fabsf(faded(square, i, le, 4800, LS, 1)));
        full = fmaxf(full, fabsf(faded(square, i, le, 4800, LS, raw)));
    }
    CHECK(raw < 0.01 && full > 1.3 && held > 0.5 && held < 1 && top > plain && top <= 1.0f,
          "full-scale sides that pile up in the fade are lifted only as far as full scale "
          "(peak %.3f; %.3f unlifted, %.3f if lifted in full)", top, plain, full);

    /* On the reed: a loop on zero crossings is in step and gets no lift; one
     * a quarter cycle off sags if added straight and holds its level here. */
    const float *src = s->ch[0];
    engine_init(&e, src, NULL, 1, s->frames, s->rate);
    int64_t ls = sample_zero_near(s, 10900, 200, 0, s->frames);
    int64_t re = sample_zero_near(s, 30500, 200, 0, s->frames);
    double snapped = engine_fade_like(&e, re, ls, 77);
    engine_fade_gains(snapped, 0.5, &go, &gi);
    CHECK(snapped > 0.99 && 20 * log10(go + gi) < 0.05,
          "a loop on zero crossings of the reed is %.3f alike: its fade is not lifted "
          "(%+.2f dB in the middle)", snapped, 20 * log10(go + gi));

    re += 28;
    for (int n = 77; n <= 441; n += 441 - 77) { /* 3.5 ms and 20 ms */
        engine_set_loop(&e, ls, re, false);
        engine_set_fade(&e, n);
        engine_play(&e, 0);
        engine_render(&e, out, (int)re + 600);
        for (int i = 0; i < re + 600; i++)
            straight[i] = i < re ? faded(src, i, re, n, ls, 1) : src[ls + i - re];
        double lo, hi, slo, shi;
        level_range(out, (int)re - n, (int)re, 113, &lo, &hi);
        level_range(straight, (int)re - n, (int)re, 113, &slo, &shi);
        CHECK(lo > slo + 0.5 && lo > -1.25 && hi < 1.0,
              "the reed looped a quarter cycle out of step, %s fade: the level holds "
              "(%+.2f to %+.2f dB; added straight it would dip to %+.2f dB)",
              n == 77 ? "3.5 ms" : "20 ms", lo, hi, slo);
    }
}

/* The level of v over the `period` frames from `at` on, in dB. */
static double level_db(const float *v, int64_t at, int period)
{
    double acc = 0;
    for (int i = 0; i < period; i++)
        acc += (double)v[at + i] * v[at + i];
    return 10 * log10(acc / period);
}

/* The whole point in one: the reed held through its loop point, with a short
 * fade, as the editor plays it. */
static void test_held_note(const Sample *s)
{
    enum { PASSES = 5, PERIOD = 113, MAX = 200000 };
    static float out[MAX];
    const float *src = s->ch[0];
    int64_t ls, le;
    sample_default_loop(s, &ls, &le);
    int64_t len = le - ls, n = (int64_t)lround(0.0035 * s->rate), total = le + PASSES * len;
    if (total > MAX || n >= ls || n + 2 * PERIOD >= len) {
        CHECK(0, "the reed's starting loop is not one a held note can be checked on");
        return;
    }
    Engine e;
    play_loop(&e, s, ls, le, n);
    engine_render(&e, out, (int)total);

    /* As recorded: the attack and the first pass up to its fade, then every
     * later pass from the loop start up to its fade. The fade itself is the
     * end of the loop giving way to what leads up to the loop start. */
    int64_t changed = 0, off = 0;
    for (int64_t i = 0; i < le - n; i++)
        changed += out[i] != src[i];
    for (int p = 0; p < PASSES; p++)
        for (int64_t j = 0; j < len - n; j++)
            changed += out[le + p * len + j] != src[ls + j];
    double like = alike(src, NULL, s->rate, le, ls, n);
    for (int p = 0; p <= PASSES; p++)
        for (int64_t pos = le - n; pos < le; pos++)
            off += fabsf(out[pos + p * len] - faded(src, pos, le, n, ls, like)) > 1e-5f;

    /* At each seam the level, taken over one cycle at a time from the last
     * cycle before the fade to the first cycle after the jump back, stays
     * between the level the loop ends at and the level it starts at; and no
     * sample steps further from the one before than the recording does. */
    double low = level_db(src, le - n - PERIOD, PERIOD), high = level_db(src, ls, PERIOD);
    if (low > high) {
        double t = low;
        low = high;
        high = t;
    }
    double dip = 0, bump = 0;
    float step = 0, natural = max_step(src, (int)ls - 1, (int)le);
    for (int p = 0; p < PASSES; p++) {
        int64_t seam = le + p * len;
        for (int64_t at = seam - n - PERIOD; at <= seam; at++) {
            double db = level_db(out, at, PERIOD);
            dip = fmax(dip, low - db);
            bump = fmax(bump, db - high);
        }
        step = fmaxf(step, max_step(out, (int)(seam - n - 1), (int)(seam + 2)));
    }
    CHECK(e.playing && changed == 0 && off == 0 && dip < 0.1 && bump < 0.1 && step <= natural,
          "the reed held through %d passes of its loop with a %.1f ms fade: the attack and "
          "the held part are as recorded right up to each fade (%lld of %lld samples differ), "
          "each fade is the loop end giving way to the loop start (%lld samples off), and at "
          "the seam the level dips by %.2f dB at most and nothing clicks (largest step %.3f, "
          "in the recording %.3f)",
          PASSES, n * 1000.0 / s->rate, (long long)changed,
          (long long)(le - n + PASSES * (len - n)), (long long)off, dip, step, natural);
}

/* The match figure worked out the long way, from the frames it says it uses. */
static double match_ref(const Sample *s, int64_t ls, int64_t le, int64_t span)
{
    double both = 0, apart = 0;
    int64_t n = 0;
    for (int64_t k = -span; k < span; k++) {
        /* The frames before the two points, as far back as the note goes,
         * then on past them for the frames that are still missing. */
        int64_t before = span < ls ? span : ls;
        if (k < -before || k >= span - before || le + k >= s->frames)
            continue;
        n++;
        for (int c = 0; c < s->channels; c++) {
            double a = s->ch[c][le + k], b = s->ch[c][ls + k];
            both += a * a + b * b;
            apart += (a - b) * (a - b);
        }
    }
    if (n < span)
        return -1;
    if (both <= 0)
        return 1;
    double m = 1 - sqrt(apart / both);
    return m > 0 ? m : 0;
}

static void test_match(const Sample *s)
{
    /* A steady tone of 100 frames a cycle, at half the level from frame 6000 on. */
    enum { N = 9000, CYCLE = 100, QUIET = 6000 };
    static float l[N], r[N];
    for (int i = 0; i < N; i++) {
        l[i] = (float)((i < QUIET ? 0.8 : 0.4) * sin(2 * M_PI * i / CYCLE));
        r[i] = l[i];
    }
    Sample t = {.rate = 10000, .channels = 1, .frames = N, .ch = {l, r}, .mix = l};

    double whole = sample_match(&t, 1000, 1000 + 30 * CYCLE, 3 * CYCLE);
    CHECK(whole > 0.9999 && whole <= 1,
          "a loop of a whole number of cycles of a steady tone matches (%.5f)", whole);
    int bad = 0;
    double seen[4];
    static const int off[4] = {5, 12, 25, 50};
    for (int i = 0; i < 4; i++) {
        /* An end that is `off` frames out of step: the difference of two
         * equal sines that far apart, next to the two together. */
        double want = 1 - sqrt(2) * sin(M_PI * off[i] / CYCLE);
        seen[i] = sample_match(&t, 1000, 1000 + 30 * CYCLE + off[i], 3 * CYCLE);
        bad += fabs(seen[i] - (want > 0 ? want : 0)) > 1e-4;
    }
    CHECK(bad == 0 && seen[0] < whole && seen[1] < seen[0] && seen[2] < 1e-3 && seen[3] == 0,
          "an end out of step by 5, 12, 25 and 50 frames of 100 matches less and less: "
          "%.3f, %.3f, %.3f, %.3f", seen[0], seen[1], seen[2], seen[3]);
    double a = sample_match(&t, 1000, 4000, 250), b = sample_match(&t, 1700, 4700, 250);
    CHECK(fabs(a - b) < 1e-4 && a > 0.9999,
          "moving the loop along a steady tone leaves the match as it is");
    double step = sample_match(&t, 1000, QUIET + 30 * CYCLE, 3 * CYCLE);
    CHECK(fabs(step - (1 - sqrt(0.2))) < 1e-4,
          "an end in step but at half the level matches %.3f, not fully", step);

    /* It is the stretch before each point that counts, as long as asked for. */
    static float v[N];
    for (int i = 0; i < N; i++)
        v[i] = (float)(rand() % 2001 - 1000) / 1000.0f;
    memcpy(v + 5000 - 300, v + 2000 - 300, 300 * sizeof *v);
    Sample u = {.rate = 10000, .channels = 1, .frames = N, .ch = {v, NULL}, .mix = v};
    double in = sample_match(&u, 2000, 5000, 300), over = sample_match(&u, 2000, 5000, 301);
    double noise = sample_match(&u, 2100, 5000, 300);
    CHECK(in == 1 && over < 1 && over > 0.8 && noise < 0.15,
          "the stretches before the two points are compared, for the span given: alike for "
          "300 frames matches 1 over 300, %.4f over 301; unrelated noise matches %.3f",
          over, noise);
    v[5000] = v[2000] + 0.5f;
    CHECK(sample_match(&u, 2000, 5000, 300) == 1,
          "what comes after the two points does not count while there is enough before");

    /* Near the beginning of the note the frames missing before the loop
     * start are made up from after the two points. */
    bad = 0;
    for (int i = 0; i < 400; i++) {
        int64_t ls = rand() % 3 ? rand() % 400 : rand() % (s->frames - 2);
        int64_t le = ls + 2 + rand() % (s->frames - ls - 1), span = 1 + rand() % 600;
        if (rand() % 4 == 0)
            le = s->frames - rand() % 300;
        if (le <= ls)
            continue;
        double got = sample_match(s, ls, le, span), want = match_ref(s, ls, le, span);
        bad += fabs(got - want) > 1e-9 || got > 1 || (got < 0 && got != -1);
    }
    CHECK(bad == 0, "on the reed, near the ends of the note too, the match is that of the "
          "frames around the two points (%d wrong)", bad);
    CHECK(sample_match(s, 0, s->frames, 200) == -1 && sample_match(s, 150, s->frames, 200) == -1 &&
          sample_match(s, 0, s->frames - 199, 200) == -1 &&
          sample_match(s, 0, s->frames - 200, 200) >= 0 && sample_match(s, 200, s->frames, 200) >= 0,
          "a loop that leaves the note too little outside it to compare has no match figure");

    static float hush[2000];
    Sample q = {.rate = 10000, .channels = 1, .frames = 2000, .ch = {hush, NULL}, .mix = hush};
    CHECK(sample_match(&q, 500, 1500, 100) == 1, "silence matches silence");

    /* Both channels count. */
    for (int i = QUIET - 500; i < N; i++)
        r[i] = -r[i];
    double left = sample_match(&t, 1000, QUIET, 3 * CYCLE);
    t.channels = 2;
    double st = sample_match(&t, 1000, 1000 + 30 * CYCLE, 3 * CYCLE);
    double flipped = sample_match(&t, 1000, QUIET, 3 * CYCLE);
    CHECK(left > 0.9999 && st > 0.9999 && flipped < 1e-3,
          "in stereo both channels count: a loop whose right channel comes back upside down "
          "matches %.3f, though its left channel alone matches %.3f", flipped, left);

    int64_t ls, le;
    sample_default_loop(s, &ls, &le);
    double dflt = sample_match(s, ls, le, s->rate / 50), half = sample_match(s, ls, le + 56, s->rate / 50);
    CHECK(dflt > 0.9 && half < 0.05,
          "the reed's starting loop matches %.1f%%; with its end half a cycle on, %.1f%%",
          100 * dflt, 100 * half);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s reed.wav\n", argv[0]);
        return 2;
    }
    strcpy(tmpdir, "/tmp/loopbench-core-XXXXXX");
    if (!mkdtemp(tmpdir)) {
        perror("mkdtemp");
        return 2;
    }
    srand(7);

    char *err = NULL;
    Sample *s = sample_load(argv[1], &err);
    CHECK(s && s->rate == 22050 && s->channels == 1 && s->frames == 44100 && !s->has_loop,
          "loads the reed fixture%s%s", err ? ": " : "", err ? err : "");
    if (s) {
        test_analysis(s);
        test_match(s);
        test_engine(s);
        test_shortened_loop(s);
        test_shift_loop(s);
        test_loop_fade(s);
        test_fade_level(s);
        test_held_note(s);
        test_save(s, argv[1]);
    }
    test_formats();
    test_bad_files();
    sample_free(s);

    char cmd[128];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", tmpdir);
    if (system(cmd) != 0)
        perror("cleanup");

    printf(failures ? "%d core test(s) failed\n" : "core tests passed\n", failures);
    return failures ? 1 : 0;
}
