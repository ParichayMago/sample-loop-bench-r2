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
        test_engine(s);
        test_shortened_loop(s);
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
