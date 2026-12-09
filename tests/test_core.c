/* Tests for WAV loading and saving, loop-point helpers, the playback engine and
 * the keyboard.
 * Usage: test_core path/to/reed.wav */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "engine.h"
#include "keys.h"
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

/* The body of the first chunk of that name in a loaded file, or NULL. */
static const uint8_t *find_chunk(const Sample *s, const char *id)
{
    for (size_t off = 12; off + 8 <= s->raw_len;) {
        uint32_t size;
        memcpy(&size, s->raw + off + 4, 4);
        if (!memcmp(s->raw + off, id, 4))
            return s->raw + off + 8;
        off += 8 + (size_t)size + (size & 1);
    }
    return NULL;
}

static void test_save(const Sample *s, const char *fixture)
{
    char *out = tmp_path("saved.wav"), *err = NULL;
    int64_t ls = 12345, le = 23456;
    CHECK(!s->has_root, "a file without a smpl chunk names no root note");
    CHECK(!s->has_keys && s->key_low == 0 && s->key_high == 127,
          "a file without an inst chunk is played on every key");
    CHECK(sample_save(s, out, ls, le, 55, 0, 127, &err), "saves a copy with loop points");
    free(err);

    Sample *t = sample_load(out, &err);
    CHECK(t && t->has_loop && t->loop_start == ls && t->loop_end == le,
          "saved loop points are read back (%lld..%lld)",
          t ? (long long)t->loop_start : -1, t ? (long long)t->loop_end : -1);
    CHECK(t && t->has_root && t->root_note == 55, "the saved root note is read back (%d)",
          t ? t->root_note : -1);
    CHECK(t && t->frames == s->frames &&
          !memcmp(t->ch[0], s->ch[0], sizeof(float) * (size_t)s->frames),
          "saved audio is identical to the source");

    long off_a = 0, len_a = 0, off_b = 0, len_b = 0;
    count_chunks(fixture, "data", &off_a, &len_a);
    int smpl = count_chunks(out, "smpl", &off_b, &len_b);
    CHECK(smpl == 1 && len_a == len_b, "saved file is a well-formed WAV with one smpl chunk");
    CHECK(t && !t->has_keys && count_chunks(out, "inst", NULL, NULL) == 0,
          "a note played on every key is saved without a key range");

    /* Saving a file that already has a loop replaces the loop and the root
     * note, and keeps the fine tuning the file had. */
    if (t) {
        t->raw[12 + 8 + 16 + 8 + len_b + (len_b & 1) + 8 + 19] = 0x40; /* MIDI pitch fraction */
        char *out2 = tmp_path("saved2.wav");
        CHECK(sample_save(t, out2, 100, 200, 67, 0, 127, &err), "saves over an existing loop");
        Sample *u = sample_load(out2, &err);
        CHECK(u && u->has_loop && u->loop_start == 100 && u->loop_end == 200 &&
              count_chunks(out2, "smpl", NULL, NULL) == 1,
              "the old loop is replaced, not duplicated");
        long o = 0, l = 0;
        count_chunks(out2, "data", &o, &l);
        CHECK(u && u->has_root && u->root_note == 67 && u->raw[o + l + (l & 1) + 8 + 12] == 67,
              "the root note is saved where samplers read it");
        CHECK(u && u->raw[o + l + (l & 1) + 8 + 19] == 0x40, "the file's fine tuning is kept");
        sample_free(u);

        /* The low and high keys go in an inst chunk, with the root note. */
        char *out3 = tmp_path("saved3.wav");
        CHECK(sample_save(t, out3, 100, 200, 67, 50, 74, &err), "saves a key range");
        u = sample_load(out3, &err);
        long io = 0, il = 0;
        CHECK(u && u->has_keys && u->key_low == 50 && u->key_high == 74,
              "the saved low and high keys are read back (%d to %d)", u ? u->key_low : -1,
              u ? u->key_high : -1);
        CHECK(u && count_chunks(out3, "inst", NULL, NULL) == 1 &&
              count_chunks(out3, "smpl", NULL, NULL) == 1 &&
              count_chunks(out3, "data", &io, &il) == 1 && il == len_a &&
              u->has_loop && u->loop_start == 100 && u->root_note == 67 &&
              u->frames == s->frames &&
              !memcmp(u->ch[0], s->ch[0], sizeof(float) * (size_t)s->frames),
              "with one inst chunk beside the loop, and the audio as it was");
        const uint8_t *inst = u ? find_chunk(u, "inst") : NULL;
        CHECK(inst && inst[0] == 67 && inst[1] == 0 && inst[2] == 0 && inst[3] == 50 &&
              inst[4] == 74 && inst[5] == 1 && inst[6] == 127,
              "the inst chunk holds the root, the low and high keys and every velocity");

        /* Saving again keeps the file's inst chunk, with what else it
         * holds, and sets the keys in it; all the keys as well. */
        if (u && inst) {
            size_t at = (size_t)(inst - u->raw);
            u->raw[at + 1] = 0x11; /* fine tuning */
            u->raw[at + 2] = 0x05; /* gain */
            u->raw[at + 5] = 20;   /* low velocity */
            u->raw[at + 6] = 100;  /* high velocity */
            char *out4 = tmp_path("saved4.wav");
            CHECK(sample_save(u, out4, 100, 200, 60, 0, 127, &err), "saves over a key range");
            Sample *v = sample_load(out4, &err);
            const uint8_t *again = v ? find_chunk(v, "inst") : NULL;
            CHECK(v && v->has_keys && v->key_low == 0 && v->key_high == 127 &&
                  count_chunks(out4, "inst", NULL, NULL) == 1 && v->raw_len == u->raw_len,
                  "the old key range is replaced, not duplicated");
            CHECK(again && again[0] == 60 && again[1] == 0x11 && again[2] == 0x05 &&
                  again[5] == 20 && again[6] == 100,
                  "the file's inst chunk keeps its tuning, gain and velocities");
            CHECK(v && v->has_loop && v->loop_start == 100 && v->loop_end == 200 &&
                  v->root_note == 60, "and the loop and root are saved with it");
            sample_free(v);
        }
        sample_free(u);

        /* Saving onto the file being edited must work too. */
        CHECK(sample_save(t, out, 300, 400, 60, 0, 127, &err), "saves over its own source file");
        u = sample_load(out, &err);
        CHECK(u && u->loop_start == 300 && u->loop_end == 400 && u->frames == s->frames,
              "the overwritten file is intact");
        sample_free(u);
    }
    sample_free(t);

    err = NULL;
    CHECK(!sample_save(s, "/nonexistent-dir/x.wav", ls, le, 60, 0, 127, &err) && err,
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
    engine_set_loop(&e, ls, le);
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
    engine_set_loop(&e, ls, 2500);
    engine_render(&e, out, 2000);
    bad = 0;
    for (int i = 0; i < 2000; i++) {
        int64_t f = ls + (at - ls + i) % (2500 - ls);
        bad += out[i] != s->ch[0][f];
    }
    CHECK(bad == 0, "a later loop end takes effect without a jump");

    /* Drag the end back past the playhead: the marker sweeps down to and
     * past the playhead. The pass being played does not run on to the end it
     * was heading for: each time the end is taken back from under the
     * playhead, the playhead comes round to the place a whole loop back,
     * and nothing but the loop as it then is gets played. */
    while (e.pos != 2200)
        engine_render(&e, out, 1);
    int outside = 0, jumps = 0, odd = 0;
    int64_t end = 2500;
    bad = 0;
    for (int i = 0; i < 3000; i++) {
        if (i < 50) {
            end = 2480 - 20 * i;
            int64_t was = e.pos;
            engine_set_loop(&e, ls, end);
            jumps += e.pos != was;
            odd += (was - e.pos) % (end - ls) != 0 || e.pos > was;
        }
        outside += e.pos < ls || e.pos >= end;
        bad += e.wrap_at != end || e.wrap_to != ls;
        int64_t at = e.pos;
        engine_render(&e, out + i, 1);
        bad += out[i] != s->ch[0][at] || e.pos != (at + 1 < end ? at + 1 : ls);
    }
    CHECK(end == 1500 && outside == 0 && jumps == 1 && odd == 0 && bad == 0,
          "an end dragged back past the playhead: the playhead comes round by the length the "
          "loop then has (%d times, %d not so) and is never left outside the loop (%d frames); "
          "what plays is the loop as the marker has it, sample for sample (%d wrong)",
          jumps, odd, outside, bad);

    /* Still ahead of the playhead, the end is where the pass being played
     * ends, whether or not the marker goes on moving. */
    while (e.pos != 1200)
        engine_render(&e, out, 1);
    engine_set_loop(&e, ls, 1400);
    engine_set_loop(&e, ls, 1300);
    CHECK(e.pos == 1200 && e.wrap_at == 1300, "an end taken back to ahead of the playhead does "
          "not move the playhead");
    engine_render(&e, out, 100);
    CHECK(out[99] == s->ch[0][1299] && e.pos == ls,
          "and the pass being played ends there");

    /* An end taken back and then on again before the playhead gets there. */
    engine_set_loop(&e, ls, 1500);
    while (e.pos != 1400)
        engine_render(&e, out, 1);
    engine_set_loop(&e, ls, 1450);
    engine_set_loop(&e, ls, 1600);
    engine_render(&e, out, 200);
    CHECK(out[199] == s->ch[0][1599] && e.pos == ls, "a later end takes effect at once");

    /* A click elsewhere moves the playhead as it always does. */
    engine_set_loop(&e, ls, 1500);
    while (e.pos != 1450)
        engine_render(&e, out, 1);
    engine_set_loop(&e, ls, 1200);
    CHECK(e.pos == 1050 && e.wrap_at == 1200,
          "an end set back behind the playhead brings the playhead round into the loop");
    engine_seek(&e, 1100);
    engine_render(&e, out, 100);
    CHECK(e.pos == ls && e.wrap_at == 1200, "and the playhead can still be moved by hand");
    engine_set_loop(&e, ls, 1500);

    /* Move the start past the playhead: it plays on and falls into the new loop. */
    engine_play(&e, 1100);
    engine_set_loop(&e, 1300, 1500);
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
    engine_set_loop(&e, s->frames - 500, s->frames);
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

/* Shortening a loop while it plays, with no fade: from then on what comes
 * out is the note and its loop as it now is, sample for sample. A playhead
 * that the new end is still ahead of plays on to it. One that is past it
 * does not run on to the end the loop had: it is brought round at once, a
 * whole number of the loop's new lengths back, which is where a note played
 * with that loop from the start would be by then. */
static void test_shortened_loop(const Sample *s)
{
    enum { LS = 2000, OLD_END = 6000, NEW_END = 3000, LEN = NEW_END - LS, N = 3 * LEN };
    static float out[N], ref_out[N], skip[OLD_END];
    static const int ats[] = {2500, 2999, 3000, 3001, 4500, 5999};
    int moved = 0, wrong = 0, apart = 0, outside = 0;
    for (size_t k = 0; k < sizeof ats / sizeof ats[0]; k++) {
        Engine e, ref;
        engine_init(&e, s->ch[0], NULL, 1, s->frames, s->rate);
        ref = e;
        engine_set_loop(&e, LS, OLD_END);
        engine_set_loop(&ref, LS, NEW_END);
        engine_play(&e, 0);
        engine_play(&ref, 0);
        engine_render(&e, skip, ats[k]);
        engine_render(&ref, skip, ats[k]);

        engine_set_loop(&e, LS, NEW_END);
        int64_t p = ats[k] < NEW_END ? ats[k] : LS + (ats[k] - LS) % LEN;
        moved += e.pos != p || e.wrap_at != NEW_END || e.wrap_to != LS;
        for (int i = 0; i < N; i++) {
            outside += e.pos < LS || e.pos >= NEW_END;
            engine_render(&e, out + i, 1);
            wrong += out[i] != s->ch[0][p];
            if (++p == NEW_END)
                p = LS;
        }
        engine_render(&ref, ref_out, N);
        apart += memcmp(out, ref_out, sizeof out) != 0;
    }
    CHECK(moved == 0 && wrong == 0 && outside == 0,
          "a loop shortened under the playhead, with no fade: a playhead short of the new "
          "end plays on to it, and one at or past it comes round at once by the new length "
          "of the loop (%d not so); nothing from past the new end is played (%d frames), and "
          "what is played is the loop, sample for sample (%d wrong)", moved, outside, wrong);
    CHECK(apart == 0,
          "from the moment it is shortened, what comes out is what a note played with the "
          "short loop from the start gives at that time, sample for sample (%d of %d differ)",
          apart, (int)(sizeof ats / sizeof ats[0]));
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
    engine_set_loop(&e, LS, LS + LEN);
    engine_play(&e, 0);
    engine_render(&e, out, LS + LEN / 2);

    /* Later: dragged there in small steps while the pass plays on. */
    int n = 0;
    for (int d = 20; d <= RIGHT; d += 20) {
        engine_set_loop(&e, LS + d, LS + LEN + d);
        engine_render(&e, out + n++, 1);
    }
    engine_set_loop(&e, LS + RIGHT, LS + LEN + RIGHT);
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

    /* Earlier, to end behind the playhead: the playhead comes round by the
     * length of the loop each time the loop is taken back from under it, and
     * so stays inside the loop wherever the loop is moved to. */
    int64_t ls = LS + RIGHT;
    while (e.pos < ls + LEN - 50)
        engine_render(&e, out, 1);
    int outside = 0, jumps = 0, odd = 0;
    bad = 0;
    for (int i = 0; i < 4 * LEN; i++) {
        if (i < LEFT / 20) {
            int64_t was = e.pos;
            ls -= 20;
            engine_set_loop(&e, ls, ls + LEN);
            jumps += e.pos != was;
            odd += e.pos != was && e.pos != was - LEN;
        }
        outside += e.pos < ls || e.pos >= ls + LEN;
        int64_t at = e.pos;
        engine_render(&e, out + i, 1);
        bad += out[i] != src[at] || e.pos != (at + 1 < ls + LEN ? at + 1 : ls);
    }
    CHECK(bad == 0 && outside == 0 && jumps == 1 && odd == 0 && ls == LS + RIGHT - LEFT &&
          e.playing && e.wrap_at == ls + LEN,
          "a loop moved earlier, to end behind the playhead: the playhead comes round by the "
          "length of the loop (%d times, %d not so), is never left outside it (%d frames), and "
          "the loop repeats where it now is (%d wrong)", jumps, odd, outside, bad);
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

/* The note between two of its frames, as a glide reads it, worked out here
 * on its own: on the curve through the four frames around that place (the
 * one that passes through each of them, with the slope there of the line
 * between its two neighbours), kept within the range of those four. */
static float between(const float *src, double pos)
{
    int64_t i = (int64_t)floor(pos);
    double t = pos - (double)i;
    if (t == 0)
        return src[i];
    double p0 = src[i - 1], p1 = src[i], p2 = src[i + 1], p3 = src[i + 2];
    double m1 = (p2 - p0) / 2, m2 = (p3 - p1) / 2, t2 = t * t, t3 = t2 * t;
    double v = (2 * t3 - 3 * t2 + 1) * p1 + (t3 - 2 * t2 + t) * m1 + (3 * t2 - 2 * t3) * p2 +
               (t3 - t2) * m2;
    return (float)fmin(fmax(v, fmin(fmin(p0, p1), fmin(p2, p3))), fmax(fmax(p0, p1), fmax(p2, p3)));
}

/* What a pass plays at `pos` when it wraps at `wrap` with a fade of n frames
 * that glides by `lag`: the note as recorded, except over the last n frames,
 * where the n frames that lead up to `ls` fade in. With like = 1 the two are
 * added as 1 - x and x; the less alike they are, the more both are raised to
 * hold the level. With a lag, the side fading out is read lag * g frames
 * earlier than where it is and the side fading in lag * (1 - g) frames
 * later, g going from 0 to 1 over the fade, gently at both ends. */
static float glided(const float *src, int64_t pos, int64_t wrap, int64_t n, int64_t ls,
                    int64_t lag, double like)
{
    int64_t j = pos - (wrap - n);
    if (j < 0)
        return src[pos];
    double x = (double)(j + 1) / (double)(n + 1);
    double lift = 1 / sqrt(1 - 2 * (1 - like) * x * (1 - x));
    double g = x * x * (3 - 2 * x);
    float a = lag ? between(src, (double)pos - (double)lag * g) : src[pos];
    float b = lag ? between(src, (double)(ls - n + j) + (double)lag * (1 - g)) : src[ls - n + j];
    return (float)((1 - x) * lift) * a + (float)(x * lift) * b;
}

/* The same for a fade whose sides are in step, which does not glide. */
static float faded(const float *src, int64_t pos, int64_t wrap, int64_t n, int64_t ls, double like)
{
    return glided(src, pos, wrap, n, ls, 0, like);
}

/* A fade as the engine is to play it: how far its two sides are out of
 * step, which is the engine's own finding (test_glide checks it against
 * loops that are out of step by a known amount), and how alike they are
 * once in step, worked out here. */
typedef struct {
    int64_t wrap, n, ls, lag;
    double like;
} Fade;

static Fade fade_at(const Engine *e, int64_t wrap, int64_t n, int64_t ls)
{
    Fade f = {wrap, n, ls, engine_fade_lag(e, wrap, ls, n), 1};
    f.like = alike(e->ch[0], e->channels == 2 ? e->ch[1] : NULL, e->rate, wrap, ls + f.lag, n);
    return f;
}

static float fade_play(const float *src, int64_t pos, Fade f)
{
    return glided(src, pos, f.wrap, f.n, f.ls, f.lag, f.like);
}

/* The steepest step a fade may take: that of the recording, at the fastest
 * a glide plays it, and what the fade itself adds from one frame to the next. */
static float fade_step(float natural, Fade f)
{
    return natural * (float)(1 + 1.5 * (double)llabs(f.lag) / (double)(f.n + 1)) +
           2.0f / (float)(f.n + 1);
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
    engine_set_loop(e, ls, le);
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
    engine_init(&e, src, NULL, 1, s->frames, s->rate);
    Fade f = fade_at(&e, le, n, ls);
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
            worst = fmax(worst, fabs(out[i] - fade_play(src, pos, f)));
    }
    CHECK(early == 0, "with a fade the attack and the first pass up to the fade play exactly "
                      "as recorded (%d samples differ)", early);
    CHECK(wrong == 0 && worst < 1e-6 && f.lag != 0,
          "each pass plays the loop as recorded, then fades in the stretch before the loop "
          "start over its last %d samples, gliding %d samples into step (%d wrong, off by "
          "%.1e)", (int)n, (int)f.lag, wrong, worst);
    CHECK(max_step(out, 0, N) <= fade_step(natural, f) && e.playing &&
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
        Fade limited = fade_at(&e, b, m, a);
        worst = 0;
        for (int i = 0; i < b + 3 * (b - a); i++) {
            int64_t pos = i < b ? i : a + (i - a) % (b - a);
            worst = fmax(worst, fabs(out[i] - fade_play(src, pos, limited)));
        }
        CHECK(worst < 1e-6, "a loop from %d to %d fades over %d samples (off by %.1e)",
              (int)a, (int)b, (int)m, worst);
    }

    /* Changing the fade while the loop plays. */
    Fade f1000 = fade_at(&e, le, 1000, ls), f200 = fade_at(&e, le, 200, ls);
    play_loop(&e, s, ls, le, n);
    engine_render(&e, out, (int)le - 2000);
    engine_set_fade(&e, 1000);
    engine_render(&e, out, 2000 + (int)len);
    worst = 0;
    for (int i = 0; i < 2000 + len; i++) {
        int64_t pos = i < 2000 ? le - 2000 + i : ls + (i - 2000);
        worst = fmax(worst, fabs(out[i] - fade_play(src, pos, f1000)));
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
        worst = fmax(worst, fabs(out[i] - fade_play(src, pos, i < 500 ? f1000 : f200)));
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
    Fade f300 = fade_at(&e, le, 300, ls);
    for (int i = 0; i < 300; i++)
        worst = fmax(worst, fabs(out[i] - fade_play(src, le - 300 + i, f300)));
    CHECK(worst < 1e-6 && e.pos == ls,
          "a fade lengthened past the playhead starts where the playhead is (off by %.1e)", worst);

    /* Moving the markers while a pass is blending: it comes round where it
     * was heading, and the loop is where the markers are from then on. */
    engine_set_fade(&e, 1000);
    engine_render(&e, out, (int)len - 600);
    engine_set_loop(&e, ls + 700, le + 900);
    engine_set_loop(&e, ls + 700, le + 900);
    CHECK(e.wrap_at == le, "a pass that is blending keeps its end when the end marker moves");
    engine_render(&e, out, 600 + 700 + (int)(le + 900 - (ls + 700)));
    Fade moved = fade_at(&e, le + 900, 1000, ls + 700);
    worst = 0;
    for (int i = 0; i < 600 + 700 + (le + 900 - (ls + 700)); i++) {
        float want = i < 600 ? fade_play(src, le - 600 + i, f1000)
                             : fade_play(src, ls + i - 600, moved);
        worst = fmax(worst, fabs(out[i] - want));
    }
    CHECK(worst < 1e-6 && e.pos == ls + 700 && e.wrap_at == le + 900,
          "it lands on the start it was fading in, then loops between the moved markers "
          "(off by %.1e)", worst);

    /* Both markers moved to before the start it was fading in: the loop must
     * not be left behind. */
    engine_set_loop(&e, ls, le);
    engine_seek(&e, le - 600);
    engine_render(&e, out, 100);
    engine_set_loop(&e, 2000, ls);
    engine_set_loop(&e, 2000, 4000);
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
    engine_init(&e, src, src + 7, 2, s->frames - 7, s->rate);
    Fade both = fade_at(&e, 2500, 300, 1500);
    engine_set_loop(&e, 1500, 2500);
    engine_set_fade(&e, 300);
    engine_play(&e, 0);
    engine_render(&e, st, 3000);
    worst = 0;
    for (int i = 0; i < 3000; i++) {
        int64_t pos = i < 2500 ? i : 1500 + (i - 1500) % 1000;
        worst = fmax(worst, fabs(st[2 * i] - fade_play(src, pos, both)));
        worst = fmax(worst, fabs(st[2 * i + 1] - fade_play(src + 7, pos, both)));
    }
    CHECK(worst < 1e-6, "both channels are faded alike, by how far out of step and how alike "
                        "the two sides are over both (off by %.1e)", worst);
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
            engine_set_loop(&e, LS, le);
            engine_set_loop(&q, LS, le);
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
    for (int i = 0; i < FRAMES; i++) {
        int period = i < LS + 16000 ? PERIOD : 331; /* another note by the loop end */
        square[i] = i % period < period / 2 ? 0.95f : -0.95f;
    }
    engine_init(&e, square, NULL, 1, FRAMES, RATE);
    int le = LS + TURNS * PERIOD + PERIOD / 4;
    double raw = alike(square, NULL, RATE, le, LS, 4800), held = engine_fade_like(&e, le, LS, 4800);
    engine_set_loop(&e, LS, le);
    engine_set_fade(&e, 4800);
    engine_play(&e, 0);
    engine_render(&e, out, le);
    float top = 0, plain = 0, full = 0;
    for (int i = le - 4800; i < le; i++) {
        top = fmaxf(top, fabsf(out[i]));
        plain = fmaxf(plain, fabsf(faded(square, i, le, 4800, LS, 1)));
        full = fmaxf(full, fabsf(faded(square, i, le, 4800, LS, raw)));
    }
    CHECK(raw < 0.01 && full > 1.3 && held > 0.5 && held < 1 && top > plain && top <= 1.0f &&
          engine_fade_lag(&e, le, LS, 4800) == 0,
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
        engine_set_loop(&e, ls, re);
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

/* A loop whose end is out of step with its start. Faded as the two lie they
 * cancel, at worst to silence, and that is a gap each time the loop comes
 * round; cut from one to the other they click. The fade glides instead. */
static void test_glide(const Sample *s)
{
    enum { RATE = 48000, PERIOD = 240, FRAMES = 3 * RATE, LS = 100 * PERIOD, TURNS = 150, N = 960 };
    static float tone[FRAMES], quad[FRAMES], out[FRAMES], out_quad[FRAMES];
    for (int i = 0; i < FRAMES; i++) {
        tone[i] = 0.5f * (float)sin(2 * M_PI * i / PERIOD);
        quad[i] = 0.5f * (float)cos(2 * M_PI * i / PERIOD);
    }
    Engine e, q;
    engine_init(&e, tone, NULL, 1, FRAMES, RATE);
    engine_init(&q, quad, NULL, 1, FRAMES, RATE);

    /* Reading the note between its frames. */
    static float steps[64];
    for (int i = 0; i < 64; i++)
        steps[i] = i < 30 ? -0.95f : i == 30 ? 0.2f : 0.95f;
    double worst = 0;
    int exact = 1, kept = 1;
    for (int i = 0; i < 4000; i++) {
        double pos = 1000 + i * 0.3137;
        worst = fmax(worst, fabs(engine_read(tone, FRAMES, pos) - 0.5 * sin(2 * M_PI * pos / PERIOD)));
        worst = fmax(worst, fabs(engine_read(tone, FRAMES, pos) - between(tone, pos)));
        exact &= engine_read(tone, FRAMES, (double)(1000 + i)) == tone[1000 + i];
        float v = engine_read(steps, 64, i * 63.0 / 4000);
        kept &= v >= -0.95f && v <= 0.95f;
    }
    CHECK(worst < 2e-5 && exact && kept && engine_read(steps, 64, -3.5) == steps[0] &&
          engine_read(steps, 64, 70.25) == steps[63],
          "the note is read between its frames on a curve through them (%.1e off a pure "
          "tone), exactly on a frame, never past the levels around, and held at its two ends",
          worst);

    worst = 0;
    for (int i = 0; i < 1000; i++) {
        double x = i / 1000.0, rise = engine_fade_glide(x + 0.001) - engine_fade_glide(x);
        worst = fmax(worst, fmax(-rise, rise - 0.0015 - 1e-12));
    }
    CHECK(worst <= 0 && engine_fade_glide(0) == 0 && engine_fade_glide(1) == 1 &&
          engine_fade_glide(0.5) == 0.5 && engine_fade_glide(0.001) < 1e-5,
          "a glide makes up its lag from none to all of it over the fade, setting off and "
          "arriving gently, and never faster than one and a half times its mean pace");

    /* The same tone on both sides of the loop point, out of step by a known
     * number of frames. A tone and the same tone a quarter cycle on, played
     * through the same loop, give the level at every sample. */
    static const int shifts[] = {0, 1, -1, 7, -33, 60, -60, 119, -119, 120};
    for (size_t k = 0; k < sizeof shifts / sizeof shifts[0]; k++) {
        int shift = shifts[k], le = LS + TURNS * PERIOD + shift;
        int64_t lag = engine_fade_lag(&e, le, LS, N);
        engine_init(&e, tone, NULL, 1, FRAMES, RATE);
        engine_init(&q, quad, NULL, 1, FRAMES, RATE);
        engine_set_loop(&e, LS, le);
        engine_set_loop(&q, LS, le);
        engine_set_fade(&e, N);
        engine_set_fade(&q, N);
        engine_play(&e, 0);
        engine_play(&q, 0);
        engine_render(&e, out, le + 2 * PERIOD);
        engine_render(&q, out_quad, le + 2 * PERIOD);
        double lo = 0, hi = 0, dip = 0, off = 0;
        int changed = 0;
        for (int i = 0; i < le + 2 * PERIOD; i++) {
            int pos = i < le ? i : LS + i - le;
            if (pos < le - N) {
                changed += out[i] != tone[pos];
                continue;
            }
            double db = 20 * log10(hypot(out[i], out_quad[i]) / 0.5);
            lo = fmin(lo, db);
            hi = fmax(hi, db);
            dip = fmin(dip, 20 * log10(fmax(hypot(faded(tone, i, le, N, LS, 1),
                                                  faded(quad, i, le, N, LS, 1)), 1e-9) / 0.5));
            off = fmax(off, fabs(out[i] - glided(tone, i, le, N, LS, lag, 1)));
        }
        Fade f = {le, N, LS, lag, 1};
        float step = max_step(out, 0, le + 2 * PERIOD), natural = max_step(tone, 0, FRAMES);
        CHECK((lag == shift || (shift == PERIOD / 2 && lag == -shift)) && lo > -0.05 && hi < 0.05 &&
              off < 1e-6 && changed == 0 && step <= fade_step(natural, f) &&
              (abs(shift) < PERIOD / 4 || dip < -3) && (shift != PERIOD / 2 || dip < -40),
              "a tone looped %d samples out of step: the fade glides %d samples, the level "
              "holds through it (%+.2f to %+.2f dB; faded as the two lie it would dip by "
              "%.1f dB), nothing clicks (steepest step %.4f, in the tone %.4f) and the note "
              "is as recorded up to the fade and from the loop start on",
              shift, (int)lag, lo, hi, -dip, step, natural);
    }

    /* How far a glide can go is set by the fade: either side is played no
     * slower than a quarter and no faster than seven quarters of its speed. */
    int le = LS + TURNS * PERIOD + 40;
    int64_t near = engine_fade_lag(&e, le, LS, 100), far = engine_fade_lag(&e, le + 80, LS, 100);
    engine_init(&e, tone, NULL, 1, FRAMES, RATE);
    engine_set_loop(&e, LS, le + 80);
    engine_set_fade(&e, 100);
    engine_play(&e, 0);
    engine_render(&e, out, le + 80 + PERIOD);
    float slow = max_step(out, le + 80 - 100, le + 80), natural = max_step(tone, 0, FRAMES);
    CHECK(near == 40 && llabs(far) == 50 && slow <= natural * 1.75f + 2.0f / 101,
          "a fade of 100 samples glides 40 samples in full, and of a half cycle of 120 the 50 "
          "that it can (%d)", (int)far);

    /* Neither side is read from outside the note: a loop that ends where
     * the note does cannot run on past its end, and one whose fade begins
     * where the note does cannot start earlier, so both glide the long way
     * round, 190 samples one way for 50 the other. */
    int at_end = (int)engine_fade_lag(&e, FRAMES, FRAMES - 16 * PERIOD - 190, N);
    int at_start = (int)engine_fade_lag(&e, N + 20 * PERIOD - 50, N, N);
    engine_init(&e, tone, NULL, 1, FRAMES, RATE);
    engine_set_loop(&e, FRAMES - 16 * PERIOD - 190, FRAMES);
    engine_set_fade(&e, N);
    engine_play(&e, FRAMES - 3000);
    engine_render(&e, out, 3000 + 4030);
    CHECK(engine_fade_lag(&e, le, LS, 0) == 0 && engine_fade_lag(&e, 400, 5, 5) == 0 &&
          at_end == 190 && at_start == 190 && e.playing &&
          max_step(out, 200, 7030) <= natural * 1.75f + 2.0f / (N + 1),
          "no fade has no glide, nor one with nothing of the note to compare; a loop at "
          "either end of the note glides within the note (%d and %d samples)", at_end, at_start);

    /* Sides that are not the same wave at all are left as they lie: there
     * is nowhere to glide to. */
    static float mixed[FRAMES];
    unsigned seed = 12345;
    for (int i = 0; i < FRAMES; i++) {
        seed = seed * 1664525u + 1013904223u;
        mixed[i] = i < LS + 16000 ? tone[i]
                   : i < LS + 60000 ? 0.5f * (float)sin(2 * M_PI * i / 331.0)
                                    : 0.4f * ((float)(seed >> 8) / 8388608.0f - 1);
    }
    Engine m;
    engine_init(&m, mixed, NULL, 1, FRAMES, RATE);
    CHECK(engine_fade_lag(&m, LS + 40000, LS, N) == 0 && engine_fade_lag(&m, LS + 40000, LS, 4800) == 0 &&
          engine_fade_lag(&m, LS + 90000, LS, N) == 0 && engine_fade_lag(&m, LS + 100000, LS + 80000, N) == 0,
          "a tone against another note, a tone against noise and noise against noise are "
          "not out of step with each other: no glide");

    /* A full-scale square wave a quarter cycle out of step: gliding does not
     * take it past the level it has. */
    static float square[FRAMES];
    for (int i = 0; i < FRAMES; i++)
        square[i] = i % PERIOD < PERIOD / 2 ? 0.95f : -0.95f;
    engine_init(&m, square, NULL, 1, FRAMES, RATE);
    le = LS + TURNS * PERIOD + PERIOD / 4;
    engine_set_loop(&m, LS, le);
    engine_set_fade(&m, 4800);
    engine_play(&m, 0);
    engine_render(&m, out, le);
    float top = 0;
    for (int i = le - 4800; i < le; i++)
        top = fmaxf(top, fabsf(out[i]));
    CHECK(engine_fade_lag(&m, le, LS, 4800) == PERIOD / 4 && top <= 0.95f + 1e-6f,
          "a full-scale square wave a quarter cycle out of step glides into step without "
          "passing its own level (peak %.3f)", top);

    /* On the reed, whose cycle is 112.5 samples: the end of a loop that is
     * in step moved by up to half a cycle either way. */
    const float *src = s->ch[0];
    engine_init(&e, src, NULL, 1, s->frames, s->rate);
    int64_t ls = sample_zero_near(s, 10900, 200, 0, s->frames);
    int64_t re = sample_zero_near(s, 30500, 200, 0, s->frames);
    static float straight[FRAMES];
    static const int moves[] = {-56, -41, -17, -1, 0, 1, 9, 28, 56};
    natural = max_step(src, 0, (int)s->frames);
    for (int n = 77; n <= 441; n += 441 - 77) { /* 3.5 ms and 20 ms */
        int found = 0, held = 0, smooth = 0, total = sizeof moves / sizeof moves[0];
        double lowest = 0, highest = 0, sag = 0;
        for (int k = 0; k < total; k++) {
            int64_t end = re + moves[k];
            Fade f = fade_at(&e, end, n, ls);
            engine_set_loop(&e, ls, end);
            engine_set_fade(&e, n);
            engine_play(&e, 0);
            engine_render(&e, out, (int)end + 600);
            for (int i = 0; i < end + 600; i++)
                straight[i] = i < end ? faded(src, i, end, n, ls, 1) : src[ls + i - end];
            double lo, hi, slo, shi;
            level_range(out, (int)end - n, (int)end, 113, &lo, &hi);
            level_range(straight, (int)end - n, (int)end, 113, &slo, &shi);
            /* A fade of 77 samples reaches 39. */
            int64_t want = llabs(moves[k]) <= (n + 1) / 2 ? moves[k]
                           : moves[k] < 0 ? -(n + 1) / 2 : (n + 1) / 2;
            found += f.lag == want || (llabs(moves[k]) == 56 && f.lag == -want);
            held += lo > -1.25 && hi < 1.0;
            smooth += max_step(out, (int)end - n - 1, (int)end + 2) <= fade_step(natural, f);
            lowest = fmin(lowest, lo);
            highest = fmax(highest, hi);
            sag = fmin(sag, slo);
        }
        CHECK(found == total && held == total && smooth == total && sag < (n == 77 ? -3 : -6),
              "the reed with its loop end moved up to half a cycle out of step, %s fade: the "
              "glide is as far as the end was moved in %d of %d, the level holds in %d (%+.2f "
              "to %+.2f dB; faded as the two lie it would dip to %+.2f dB) and nothing clicks "
              "in %d", n == 77 ? "3.5 ms" : "20 ms", found, total, held, lowest, highest, sag,
              smooth);
    }

    /* Looping turned off, the note stopped or the playhead moved in the
     * middle of a glide: what was sounding carries on from where the glide
     * had it. */
    int64_t end = re + 50;
    Fade f = fade_at(&e, end, 441, ls);
    for (int how = 0; how < 3; how++) {
        play_loop(&e, s, ls, end, 441);
        engine_render(&e, out, (int)end - 150);
        if (how == 0)
            engine_set_loop_on(&e, false);
        else if (how == 1)
            engine_stop(&e);
        else
            engine_seek(&e, 15000);
        engine_render(&e, out + end - 150, 1200);
        float step = max_step(out, (int)end - 300, (int)end + 1050);
        int back = 1;
        for (int i = 400; how == 0 && i < 1200; i++)
            back &= out[end - 150 + i] == src[end - 150 + i];
        CHECK(f.lag == 50 && step <= natural * 1.75f + 2.0f / (float)e.fade_len && !e.xf_len &&
              back && e.playing == (how != 1),
              "%s during a glide does not click (steepest step %.3f, in the note %.3f)%s",
              how == 0 ? "turning looping off" : how == 1 ? "stopping" : "moving the playhead",
              step, natural, how == 0 ? ", and the note plays on as recorded" : "");
    }
}

/* What the editor is for: a note held while its loop is nudged a sample at a
 * time, or ten, until it is in tune. The note must sound on through all of
 * it: no start over from the attack, no gap and no click, whichever way the
 * loop is out of step on the way. */
static void test_nudged_note(const Sample *s)
{
    enum { PERIOD = 113, BLOCK = 733, MAX = 900000 };
    static float out[MAX];
    const float *src = s->ch[0];
    float natural = max_step(src, 0, (int)s->frames);
    /* `reach` is how far each marker is taken either way: more than a cycle
     * for the longer loops, and as far as a loop of one cycle or three can
     * go and still be that. A fade of 3.5 ms cannot glide the half cycle
     * the loop is out of step by on the way, and holds the level less well. */
    static const struct { int cycles; double fade_ms; int reach; double dip; const char *name; } loops[] = {
        {20, 20, 120, 1.0, "a loop of 20 cycles with a 20 ms fade"},
        {20, 3.5, 120, 2.0, "a loop of 20 cycles with a 3.5 ms fade"},
        {147, 20, 120, 1.0, "a loop of 147 cycles with a 20 ms fade"},
        {3, 20, 60, 1.0, "a loop of 3 cycles, all of it fade"},
        {1, 20, 20, 1.0, "a loop of one cycle, all of it fade"},
    };
    /* Keys held down, as fast as they repeat: the end a sample at a time
     * and back, then the start, then both ten at a time. Each move lands
     * wherever the pass happens to be, in a fade as often as not. */
    static const struct { int end, by; } legs[] = {
        {1, 1}, {1, -1}, {1, -1}, {1, 1}, {0, -1}, {0, 1}, {0, 1}, {0, -1},
        {1, 10}, {1, -10}, {0, -10}, {0, 10},
    };
    enum { LEGS = sizeof legs / sizeof legs[0] };
    for (size_t k = 0; k < sizeof loops / sizeof loops[0]; k++) {
        int64_t ls = sample_zero_near(s, 11000, 200, 0, s->frames), le = ls;
        for (int i = 0; i < loops[k].cycles; i++)
            le = sample_zero_step(s, le, 1, 0, s->frames);
        int64_t fade = (int64_t)lround(loops[k].fade_ms * s->rate / 1000), ls0 = ls, le0 = le;
        Engine e;
        play_loop(&e, s, ls, le, fade);

        /* The level the note has where the loop is, a cycle at a time. */
        double quiet = 1e9, loud = -1e9;
        for (int64_t at = ls - fade - 200; at < le + 200; at += 7) {
            double db = level_db(src, at, PERIOD);
            quiet = fmin(quiet, db);
            loud = fmax(loud, db);
        }

        int n = 0, moves = 0, leg = 0, gone = 0, late = 0, stopped = 0, restarts = 0, wraps = 0;
        int64_t lowest = ls;
        bool in_loop = false;
        while (n + BLOCK <= MAX && leg < LEGS) {
            int64_t before = e.pos;
            engine_render(&e, out + n, BLOCK);
            n += BLOCK;
            stopped += !e.playing;
            if (e.pos < before) {
                wraps++;
                in_loop = true;
                late += e.wrap_at != e.loop_end; /* the pass begun takes the loop as it is */
            }
            restarts += in_loop && e.pos < lowest - fade;
            if (n < le0 + 2 * BLOCK)
                continue;
            if (legs[leg].end)
                le += legs[leg].by;
            else
                ls += legs[leg].by;
            engine_set_loop(&e, ls, le);
            if (ls < lowest) lowest = ls;
            moves++;
            gone += abs(legs[leg].by);
            if (gone >= loops[k].reach) {
                gone = 0;
                leg++;
            }
        }
        /* Left alone, the loop that was reached goes round as set. */
        int64_t settle = 3 * (le - ls) + 2 * BLOCK;
        engine_render(&e, out + n, (int)settle);
        n += (int)settle;

        double dip = 0, bump = 0;
        for (int64_t at = le0 + BLOCK; at + PERIOD < n; at += 5) {
            double db = level_db(out, at, PERIOD);
            dip = fmax(dip, quiet - db);
            bump = fmax(bump, db - loud);
        }
        float step = max_step(out, 0, n);
        CHECK(leg == LEGS && stopped == 0 && restarts == 0 && late == 0 && wraps > 5 &&
              e.playing && e.pos >= ls && e.pos < le && e.loop_start == ls && e.loop_end == le &&
              e.wrap_at == le && ls == ls0 && le == le0 && dip < loops[k].dip && bump < 1.0 &&
              step <= natural * 1.75f + 2.0f / (float)(fade + 1),
              "%s, nudged %d times while it is held: the note sounds on (%d stops), never "
              "starts over (%d times), every pass takes the loop as it then is (%d of %d did "
              "not), its level stays within %.2f dB below and %.2f dB above what the note "
              "has there, and nothing clicks (steepest step %.3f, in the note %.3f)",
              loops[k].name, moves, stopped, restarts, late, wraps, dip, bump, step, natural);
    }

    /* A nudge that brings the end back to just ahead of the playhead: the
     * pass is not brought round on what is left of its fade, nor does it run
     * on to the end the loop had. It comes round a whole fade on from the
     * playhead, to as far past the loop start as that is past the new end. */
    int64_t ls = sample_zero_near(s, 11000, 200, 0, s->frames);
    int64_t le = sample_zero_near(s, 20000, 200, 0, s->frames);
    Engine e;
    play_loop(&e, s, ls, le, 441);
    engine_render(&e, out, (int)le - 700);
    engine_set_loop(&e, ls, le - 300);
    int64_t at = e.wrap_at, to = e.wrap_to;
    engine_render(&e, out, 700);
    int whole = e.pos == ls + 300 && e.wrap_at == le - 300 && e.wrap_to == ls &&
                max_step(out, 0, 700) <= natural + 2.0f / 442;
    play_loop(&e, s, ls, le, 441);
    engine_render(&e, out, (int)le - 2000);
    engine_set_loop(&e, ls, le - 300);
    CHECK(at == le - 700 + 441 && to == ls + 41 && whole && e.wrap_at == le - 300 &&
          e.wrap_to == ls,
          "an end nudged back to less than a fade ahead of the playhead: the pass comes "
          "round a whole fade on from the playhead, to the place a loop length back; with "
          "room for the fade it ends at the new end");
}

/* The pitch of v in Hz, from where it crosses zero going up, placed between
 * the two samples either side, over the frames from `from` to `to`. */
static double pitch_hz(const float *v, int64_t from, int64_t to, int rate)
{
    double first = -1, last = 0;
    int cycles = 0;
    for (int64_t i = from + 1; i < to; i++) {
        if (!(v[i - 1] < 0 && v[i] >= 0))
            continue;
        last = (double)(i - 1) + v[i - 1] / (v[i - 1] - v[i]);
        if (first < 0)
            first = last;
        else
            cycles++;
    }
    return cycles ? cycles * (double)rate / (last - first) : 0;
}

/* How far the held loop is from the pitch of the recorded note, which the
 * editor shows while the loop is nudged: it has to be what is heard. */
static void test_pitch(const Sample *s)
{
    enum { RATE = 48000, FRAMES = 3 * RATE, LS = 24000, N = 200000 };
    static float tone[FRAMES], low[FRAMES], mixed[FRAMES], out[N];
    const double period = 100.25; /* not a whole number of samples */
    unsigned seed = 4321;
    for (int i = 0; i < FRAMES; i++) {
        seed = seed * 1664525u + 1013904223u;
        tone[i] = 0.5f * (float)sin(2 * M_PI * i / period);
        low[i] = 0.5f * (float)sin(2 * M_PI * i / 2400.0);
        mixed[i] = i < LS + 16000 ? tone[i]
                   : i < LS + 60000 ? 0.5f * (float)sin(2 * M_PI * i / 331.0)
                                    : 0.4f * ((float)(seed >> 8) / 8388608.0f - 1);
    }
    Engine e;
    engine_init(&e, tone, NULL, 1, FRAMES, RATE);

    /* A tone whose cycle is 100.25 samples, in loops of 1 to 300 cycles
     * that are up to half a cycle too long or too short. */
    static const int cycles[] = {1, 2, 7, 40, 300};
    double lag_off = 0, cents_off = 0;
    int told = 0, signs = 0, total = 0;
    for (size_t k = 0; k < sizeof cycles / sizeof cycles[0]; k++) {
        for (int d = -49; d <= 49; d += 7) {
            int len = (int)floor(cycles[k] * period) + d;
            double lag = 0, cents = 0, want = len - cycles[k] * period;
            bool ok = engine_loop_lag(&e, LS, LS + len, &lag) &&
                      engine_loop_cents(&e, LS, LS + len, &cents);
            total++;
            told += ok;
            lag_off = fmax(lag_off, fabs(lag - want));
            cents_off = fmax(cents_off, fabs(cents - 1200 * log2(cycles[k] * period / len)));
            signs += ok && (fabs(want) < 0.01 ? fabs(cents) < 0.01 : (cents > 0) == (want < 0));
        }
    }
    CHECK(told == total && signs == total && lag_off < 0.01 && cents_off < 0.05,
          "a loop of a tone is told to be as far out of step as it is longer or shorter than "
          "a whole number of cycles, to a fraction of a sample (%.4f samples off at most), "
          "and sharp when it is shorter, flat when it is longer, by the cents that makes "
          "(%.3f cents off at most, %d loops)", lag_off, cents_off, total);

    double at_start = 9, plain = 9, far = 9;
    bool start_ok = engine_loop_lag(&e, 0, 4 * 100 + 13, &at_start);
    bool end_ok = engine_loop_lag(&e, FRAMES - 813, FRAMES, &plain);
    Engine l, m;
    engine_init(&l, low, NULL, 1, FRAMES, RATE);
    engine_init(&m, mixed, NULL, 1, FRAMES, RATE);
    CHECK(start_ok && fabs(at_start - (413 - 4 * period)) < 0.01 && end_ok &&
          fabs(plain - (813 - 8 * period)) < 0.01,
          "a loop that begins with the note is measured on what follows its two ends, and "
          "one that ends with the note on what leads up to them (%.3f and %.3f samples)",
          at_start, plain);
    CHECK(!engine_loop_lag(&m, LS, LS + 40000, &far) && !engine_loop_lag(&m, LS, LS + 90000, &far) &&
          !engine_loop_lag(&m, LS + 80000, LS + 100000, &far) &&
          !engine_loop_lag(&l, LS, LS + 5 * 2400 + 900, &far) && !engine_loop_lag(&e, LS, LS + 1, &far) &&
          !engine_loop_cents(&m, LS, LS + 40000, &far) && far == 9,
          "the pitch is not told for a loop whose ends are different notes or noise, nor "
          "for one further out of step than is looked");

    /* On the reed: what the figure says against the pitch of what is
     * played, held for several seconds with the fade the editor opens with
     * and with none. The recorded pitch is that of the note around the loop. */
    const float *src = s->ch[0];
    int64_t ls = sample_zero_near(s, 11000, 200, 0, s->frames);
    static const struct { int cycles, by; } loops[] = {
        {1, -6}, {1, 0}, {1, 1}, {1, 9}, {3, -11}, {3, 0}, {3, 4}, {10, -30}, {10, -1},
        {10, 0}, {10, 2}, {10, 25}, {40, -17}, {40, 0}, {40, 33},
    };
    double worst = 0, worst_hard = 0, most = 0, least = 1e9;
    int known = 0, count = sizeof loops / sizeof loops[0];
    engine_init(&e, src, NULL, 1, s->frames, s->rate);
    for (int k = 0; k < count; k++) {
        int64_t le = ls;
        for (int i = 0; i < loops[k].cycles; i++)
            le = sample_zero_step(s, le, 1, 0, s->frames);
        le += loops[k].by;
        double cents = 0, recorded = pitch_hz(src, ls - 1000, le + 1000, s->rate);
        known += engine_loop_cents(&e, ls, le, &cents);
        most = fmax(most, fabs(cents));
        least = fmin(least, fabs(cents));
        for (int fade = 441; fade >= 0; fade -= 441) {
            Engine p;
            play_loop(&p, s, ls, le, fade);
            engine_render(&p, out, N);
            /* A whole number of passes, once the loop has gone round a few times. */
            int64_t len = le - ls, from = le + 5 * len, passes = (N - 2 - from) / len;
            double heard = 1200 * log2(pitch_hz(out, from, from + passes * len + 2, s->rate) / recorded);
            /* With no fade a loop far out of step is a wave with a break in
             * it, whose crossings do not count its cycles. */
            if (fade)
                worst = fmax(worst, fabs(heard - cents));
            else if (abs(loops[k].by) <= 12)
                worst_hard = fmax(worst_hard, fabs(heard - cents));
        }
    }
    CHECK(known == count && worst < 0.1 && worst_hard < 0.1 && most > 100 && least < 0.01,
          "on the reed, held with a 20 ms fade, the pitch that is played is the pitch the "
          "loop is told to have, from in tune to %.0f cents out (%.3f cents apart at most, "
          "%d loops), and so it is with no fade (%.3f cents)", most, worst, count, worst_hard);
}

/* The whole loop nudged along the note while it is held, a sample at a time
 * or ten: its length does not change, so neither may the pitch that is held,
 * and a loop that is in step must stay in step on every pass, the one being
 * played when a key lands included. */
static void test_slid_note(const Sample *s)
{
    enum { CYCLE = 100, FRAMES = 60000, LS = 20000, PRESSES = 1500, PERIOD = 113, BLOCK = 733,
           MAX = 900000 };
    static float wave[FRAMES], out[MAX];
    for (int i = 0; i < FRAMES; i++) {
        double x = 2 * M_PI * (i % CYCLE) / CYCLE;
        wave[i] = (float)(0.5 * sin(x) + 0.2 * sin(2 * x + 1) + 0.1 * sin(5 * x));
    }

    /* A note that is the same cycle over and over. Wherever its loop is
     * put, a loop of whole cycles plays as the note itself going on: so
     * nothing at all may be heard of the loop being moved, whenever the keys
     * land, in a fade or just short of the loop end. */
    static const struct { int cycles, fade; } held[] = {
        {20, 441}, {20, 0}, {20, 5}, {3, 441}, {3, 0}, {1, 441}, {1, 0},
    };
    static const int keys[] = {-1, 1, -10, 10};
    unsigned seed = 99;
    int wrong = 0, bent = 0, halted = 0, resized = 0, passes = 0;
    float off = 0;
    for (size_t k = 0; k < sizeof held / sizeof held[0]; k++) {
        int64_t len = held[k].cycles * CYCLE, ls = LS, t = 0;
        Engine e;
        engine_init(&e, wave, NULL, 1, FRAMES, 22050);
        engine_set_loop(&e, ls, ls + len);
        engine_set_fade(&e, held[k].fade);
        engine_play(&e, 0);
        engine_render(&e, out, (int)(LS + 2 * len));
        t = LS + 2 * len;
        int by = 1, run = 0;
        for (int press = 0; press < PRESSES; press++) {
            /* A key held for a while, then another. */
            seed = seed * 1664525u + 1013904223u;
            if (run-- == 0) {
                by = keys[(seed >> 24) % 4];
                run = (int)((seed >> 16) % 30);
            }
            if (ls + by < LS / 2 || ls + by > 2 * LS)
                by = -by;
            ls += by;
            engine_set_loop(&e, ls, ls + len);
            int n = 20 + (int)((seed >> 4) % 780);
            int64_t before = e.pos;
            engine_render(&e, out, n);
            for (int i = 0; i < n; i++) {
                float d = fabsf(out[i] - wave[(t + i) % CYCLE]);
                off = fmaxf(off, d);
                wrong += d > 1e-5f;
            }
            t += n;
            passes += e.pos < before;
            bent += e.xf_len && e.xf_lag;
            halted += !e.playing || e.pos < ls - len - held[k].fade - 10;
            resized += e.loop_end - e.loop_start != len;
        }
    }
    CHECK(wrong == 0 && bent == 0 && halted == 0 && resized == 0 && passes > 2000,
          "a note of one cycle repeated, held in loops of 1, 3 and 20 cycles while the whole "
          "loop is nudged along it %d times, a sample or ten at a time, with and without a "
          "fade: the loop keeps its length, the note sounds on, and what is heard is the note "
          "going on as if nothing had moved (%d frames differ, by %.6f at most; %d fades "
          "glide; %d passes)",
          (int)(PRESSES * sizeof held / sizeof held[0]), wrong, off, bent, passes);

    /* The reed, in a loop that is in tune and in one 17 samples too long,
     * with the fade the editor opens with and with none. The keys go as
     * fast as they repeat: on a sample at a time and back, then ten at a
     * time. The loop that is too long stays as far out of step all the way,
     * no more and no less. */
    const float *src = s->ch[0];
    float natural = max_step(src, 0, (int)s->frames);
    static const struct { int over, fade; const char *name; } reeds[] = {
        {0, 441, "in tune, with a 20 ms fade"},
        {0, 0, "in tune, with no fade"},
        {17, 441, "17 samples too long, with a 20 ms fade"},
    };
    static const struct { int by, times; } legs[] = {{1, 150}, {-1, 300}, {10, 30}, {-10, 15}};
    for (size_t k = 0; k < sizeof reeds / sizeof reeds[0]; k++) {
        int64_t ls = sample_zero_near(s, 13275, 200, 0, s->frames), le = ls, ls0 = ls;
        for (int i = 0; i < 24; i++)
            le = sample_zero_step(s, le, 1, 0, s->frames);
        le += reeds[k].over;
        int64_t len = le - ls, fade = reeds[k].fade;
        double recorded = pitch_hz(src, ls - 2000, le + 2000, s->rate);
        Engine e;
        play_loop(&e, s, ls, le, fade);
        int n = (int)(le + 45 * len);
        engine_render(&e, out, n);
        double cents = 0, first = 0, told_lo = 1e9, told_hi = -1e9;
        bool told = engine_loop_cents(&e, ls, le, &first);
        double before = 1200 * log2(pitch_hz(out, le + 4 * len, le + 44 * len + 2, s->rate) / recorded);

        double quiet = 1e9, loud = -1e9;
        for (int64_t at = ls - 200 - fade - 200; at < le + 200 + 200; at += 7) {
            double db = level_db(src, at, PERIOD);
            quiet = fmin(quiet, db);
            loud = fmax(loud, db);
        }
        int stopped = 0, restarts = 0, moves = 0, slid_from = n;
        int64_t lag_lo = 1 << 20, lag_hi = -(1 << 20), lowest = ls;
        for (size_t leg = 0; leg < sizeof legs / sizeof legs[0]; leg++) {
            for (int i = 0; i < legs[leg].times; i++) {
                ls += legs[leg].by;
                le += legs[leg].by;
                engine_set_loop(&e, ls, le);
                moves++;
                if (ls < lowest) lowest = ls;
                told = told && engine_loop_cents(&e, ls, le, &cents);
                told_lo = fmin(told_lo, cents);
                told_hi = fmax(told_hi, cents);
                for (int f = 0; f < BLOCK; f += 7) {
                    engine_render(&e, out + n, 7);
                    n += 7;
                    if (e.xf_len) {
                        if (e.xf_lag < lag_lo) lag_lo = e.xf_lag;
                        if (e.xf_lag > lag_hi) lag_hi = e.xf_lag;
                    }
                    stopped += !e.playing;
                    restarts += e.pos < lowest - fade;
                }
            }
        }
        int slid_to = n;
        engine_render(&e, out + n, (int)(45 * len));
        n += (int)(45 * len);
        double during = 1200 * log2(pitch_hz(out, slid_from, slid_to, s->rate) / recorded);
        double after = 1200 * log2(pitch_hz(out, n - 40 * len - 2, n, s->rate) / recorded);

        double dip = 0, bump = 0;
        for (int64_t at = slid_from; at + PERIOD < n; at += 5) {
            double db = level_db(out, at, PERIOD);
            dip = fmax(dip, quiet - db);
            bump = fmax(bump, db - loud);
        }
        float step = max_step(out, slid_from, n);
        if (!fade)
            lag_lo = lag_hi = 0; /* nothing to glide */
        CHECK(stopped == 0 && restarts == 0 && e.playing && ls == ls0 && le - ls == len &&
              e.loop_start == ls && e.loop_end == le && e.pos >= ls && e.pos < le && told &&
              lag_lo == reeds[k].over && lag_hi == reeds[k].over && told_hi - told_lo < 0.02 &&
              fabs(told_lo - first) < 0.02 && fabs(before - first) < 0.1 &&
              fabs(after - first) < 0.1 && fabs(during - first) < 0.3 && dip < 1.0 && bump < 1.0 &&
              step <= natural * 1.75f + 2.0f / (float)(fade + 1) * (fade > 0),
              "the reed, held in a loop %s, while the whole loop is nudged %d times: it sounds "
              "on (%d stops, %d starts over) at the length it had, every fade glides %d to %d "
              "samples, the pitch told stays put (%+.3f to %+.3f cents) and so does the pitch "
              "heard (%+.3f before, %+.3f meanwhile, %+.3f after), the level stays within "
              "%.2f dB below and %.2f dB above, and nothing clicks (steepest step %.3f, in the "
              "note %.3f)",
              reeds[k].name, moves, stopped, restarts, (int)lag_lo, (int)lag_hi, told_lo, told_hi,
              before, during, after, dip, bump, step, natural);
    }

    /* The pass a key lands in, looked at closely: the loop is taken ten
     * samples back while the playhead is past where the end now is, or has
     * less than a fade to go to it. The playhead comes round by the length
     * of the loop: at once when there is no fade, and with one a whole fade
     * on from where it is. */
    Engine e;
    engine_init(&e, wave, NULL, 1, FRAMES, 22050);
    engine_set_loop(&e, LS, LS + 2000);
    engine_play(&e, LS + 1995);
    engine_render(&e, out, 1);
    engine_set_loop(&e, LS - 10, LS + 1990);
    bool hard = e.pos == LS - 4 && e.wrap_at == LS + 1990 && e.wrap_to == LS - 10;
    engine_set_loop(&e, LS, LS + 2000);
    engine_set_fade(&e, 441);
    engine_play(&e, LS + 1500);
    engine_set_loop(&e, LS - 10, LS + 1990);
    bool room = e.pos == LS + 1500 && e.wrap_at == LS + 1990 && e.wrap_to == LS - 10;
    engine_set_loop(&e, LS, LS + 2000);
    engine_play(&e, LS + 1550);
    engine_set_loop(&e, LS - 10, LS + 1990);
    bool faded = e.pos == LS + 1550 && e.wrap_at == LS + 1991 && e.wrap_to == LS - 9;
    engine_render(&e, out, 441);
    bool round = e.pos == LS - 9 && e.wrap_at == LS + 1990 && e.wrap_to == LS - 10;
    CHECK(hard && room && faded && round,
          "a loop taken back from under the playhead: the playhead comes round by the "
          "length of the loop, at once with no fade and a whole fade on with one, and the "
          "next pass goes from the new end to the new start");

    /* A loop not much longer than its fade has little room to come round
     * into: the pass waits for the loop start to come up, so that it is not
     * left with a stub of a fade to its next turn. */
    engine_set_loop(&e, LS, LS + 2000);
    engine_play(&e, LS + 700);
    engine_set_loop(&e, LS, LS + 600);
    bool waits = e.wrap_at == LS + 1200 && e.wrap_to == LS;
    engine_set_loop(&e, LS, LS + 2000);
    engine_play(&e, LS + 900);
    engine_set_loop(&e, LS, LS + 600);
    bool lands = e.wrap_at == LS + 1341 && e.wrap_to == LS + 141;
    CHECK(waits && lands,
          "in a loop of 600 frames with a fade of 441, a playhead brought round lands where "
          "a whole fade is left to the loop end, or else on the loop start");
}

/* A loop shortened under a held note, with a fade. The note does not run on
 * to where the loop ended, and is not cut: a playhead that the new end has
 * been taken back from under, or to less than a fade ahead of, comes round
 * with one fade of the usual length, in step when the loop is, and from then
 * on what comes out is the note and its loop, sample for sample: what a
 * note played with the short loop from the start gives. */
static void test_shortened_note(const Sample *s)
{
    enum { CYCLE = 100, FRAMES = 60000, MOVES = 4000, N = 8000 };
    static float wave[FRAMES], out[2 * N], ref_out[N];
    const float *src = s->ch[0];
    float natural = max_step(src, 0, (int)s->frames);

    /* The reed, in a loop of 80 cycles cut down to its first 20, with the
     * playhead at every sort of place in the loop when that is done: with
     * room for the fade before the new end, with less, past it, and in the
     * fade of the loop as it was. */
    int64_t ls = sample_zero_near(s, 11000, 200, 0, s->frames), cut = ls, le;
    for (int i = 0; i < 20; i++)
        cut = sample_zero_step(s, cut, 1, 0, s->frames);
    le = cut;
    for (int i = 0; i < 60; i++)
        le = sample_zero_step(s, le, 1, 0, s->frames);
    static const int fades[] = {441, 77};
    for (size_t k = 0; k < sizeof fades / sizeof fades[0]; k++) {
        int64_t n = fades[k], longest = 0, lag = 0;
        int room = 0, near = 0, past = 0, fading = 0, wrong = 0, apart = 0, stopped = 0,
            unsettled = 0, steep = 0;
        for (int64_t off = 0; off < le - ls; off += 53) {
            Engine e;
            play_loop(&e, s, ls, le, n);
            for (int64_t left = le + off; left > 0; left -= N)
                engine_render(&e, out, (int)(left < N ? left : N));
            bool blending = e.xf_len != 0;
            int64_t at = e.pos;
            engine_set_loop(&e, ls, cut);
            if (blending) fading++;
            else if (at + n <= cut) room++;
            else if (at < cut) near++;
            else past++;
            stopped += e.pos != at; /* with a fade the playhead is not moved */

            /* Until the playhead is in the loop with nothing left over. */
            Fade f = fade_at(&e, e.wrap_at, n, e.wrap_to);
            bool round = !blending && e.wrap_at != cut;
            int took = 0;
            while ((e.xf_len || e.wrap_at != cut || e.pos >= cut) && took < N) {
                int64_t pos = e.pos;
                engine_render(&e, out + took, 1);
                if (round)
                    wrong += fabsf(out[took] - fade_play(src, pos, f)) > 1e-6f;
                took++;
            }
            unsettled += took == N || e.pos < ls || e.pos + n > cut || e.wrap_to != ls;
            stopped += !e.playing;
            if (took > longest) longest = took;
            if (round && llabs(f.lag) > lag) lag = llabs(f.lag);

            /* A note played with the short loop from the start, at the same place. */
            Engine ref;
            play_loop(&ref, s, ls, cut, n);
            for (int i = 0; i < 2 * cut && (ref.pos != e.pos || ref.xf_len); i++)
                engine_render(&ref, ref_out, 1);
            apart += ref.pos != e.pos;
            engine_render(&e, out + took, N);
            engine_render(&ref, ref_out, N);
            apart += memcmp(out + took, ref_out, sizeof ref_out) != 0;
            steep += max_step(out, 0, took + N) > fade_step(natural, f);
        }
        CHECK(room > 20 && near > 3 * (n > 100) && past > 100 && fading > 3 * (n > 100) &&
              stopped == 0 && unsettled == 0 && longest <= 2 * n &&
              wrong == 0 && lag == 0 && steep == 0 && apart == 0,
              "the reed held in a loop of 80 cycles that is cut down to 20, with a %.1f ms "
              "fade: wherever the playhead is (%d times short of the new end with room for the "
              "fade, %d with less, %d past it, %d in a fade), the note sounds on and is in the "
              "short loop within %d frames; it comes round with one fade, in step (out of "
              "step by %d at most), as a fade there is worked out to play (%d frames differ), "
              "with no click (%d too steep); from then on it is the note and its loop sample "
              "for sample, as played with that loop from the start (%d differ)",
              n * 1000.0 / s->rate, room, near, past, fading, (int)longest, (int)lag, wrong,
              steep, apart);
        CHECK(longest < (le - cut) / 4,
              "it does not run on to where the loop ended: of the %d frames the loop was cut "
              "by, the playhead goes on for %d at most before it is in the short loop",
              (int)(le - cut), (int)longest);
    }

    /* A note that is the same cycle over and over, whose loop is made
     * shorter and longer by whole cycles at either end, and moved, again and
     * again. A loop of whole cycles plays as the note itself going on, so
     * nothing at all may be heard of any of it. */
    for (int i = 0; i < FRAMES; i++) {
        double x = 2 * M_PI * (i % CYCLE) / CYCLE;
        wave[i] = (float)(0.5 * sin(x) + 0.2 * sin(2 * x + 1) + 0.1 * sin(5 * x));
    }
    static const int held[] = {441, 0, 5, 3000};
    unsigned seed = 3;
    int differ = 0, bent = 0, halted = 0, moves = 0, shorter = 0, passes = 0;
    for (size_t k = 0; k < sizeof held / sizeof held[0]; k++) {
        Engine e;
        engine_init(&e, wave, NULL, 1, FRAMES, 22050);
        int64_t from = 20000, to = 30000, t = 0;
        engine_set_loop(&e, from, to);
        engine_set_fade(&e, held[k]);
        engine_play(&e, 0);
        for (int move = 0; move < MOVES; move++) {
            seed = seed * 1664525u + 1013904223u;
            int frames = (int)((seed >> 8) % (move ? 800 : 1)) + (move ? 0 : 31000);
            int64_t before = e.pos;
            for (int done = 0; done < frames; done += N) {
                int now = frames - done < N ? frames - done : N;
                engine_render(&e, out, now);
                for (int i = 0; i < now; i++)
                    differ += fabsf(out[i] - wave[(t + i) % CYCLE]) > 1e-5f;
                t += now;
            }
            passes += e.pos < before;
            bent += e.xf_len && e.xf_lag;
            halted += !e.playing;
            seed = seed * 1664525u + 1013904223u;
            int kind = (int)((seed >> 8) % 6), far = (int)((seed >> 12) % 3);
            int by = ((seed >> 16) & 1 ? 1 : -1) * CYCLE *
                     (1 + (int)((seed >> 20) % (far ? 4 : 80)));
            int64_t a = from + (kind >= 3 ? by : 0), b = to + (kind != 3 ? by : 0);
            if (a < 2000 || b > FRAMES - 1000 || b - a < CYCLE)
                continue;
            shorter += b - a < to - from;
            from = a;
            to = b;
            engine_set_loop(&e, from, to);
            moves++;
        }
    }
    CHECK(differ == 0 && bent == 0 && halted == 0 && moves > 3 * MOVES && shorter > MOVES &&
          passes > 500,
          "a note of one cycle repeated, whose loop is changed %d times while it is held "
          "(%d times made shorter), by whole cycles, with fades of none to 3000 frames: the "
          "note sounds on, no fade glides (%d do), and what is heard is the note going on "
          "as if nothing had been done, sample for sample (%d frames differ; %d passes)",
          moves, shorter, bent, differ, passes);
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

/* The end fade: with looping off, or the playhead past the loop, the note
 * runs on to the end of the recording, and its last frames are faded out. */
static void test_end_fade(const Sample *s)
{
    enum { N = 60000, FRAMES = 30000 };
    static float out[N], ref[N], tone[FRAMES];
    const float *src = s->ch[0];
    const int rate = s->rate, frames = (int)s->frames;
    float natural = max_step(src, 0, frames);
    int64_t ls = sample_zero_near(s, 12000, 200, 0, s->frames);
    int64_t le = sample_zero_near(s, ls + 2250, 200, 0, s->frames);
    Engine e;

    /* The reed with looping off, through to its end: as recorded up to the
     * fade, then each frame at left / (n + 1) of its level. A fade longer
     * than the note is one over the whole of it. */
    play_loop(&e, s, ls, le, 441);
    CHECK(e.end_fade == 0, "an engine begins without an end fade");
    static const int lengths[] = {1, 110, 2205, 50000};
    for (size_t q = 0; q < sizeof lengths / sizeof *lengths; q++) {
        int n = lengths[q], m = n < frames ? n : frames;
        play_loop(&e, s, ls, le, 441);
        engine_set_end_fade(&e, n);
        engine_set_loop_on(&e, false);
        memset(out, 0, sizeof out);
        engine_render(&e, out, N);
        double worst = 0;
        for (int i = frames - m; i < frames; i++)
            worst = fmax(worst, fabs(out[i] - (double)(frames - i) / (m + 1) * src[i]));
        CHECK(!memcmp(out, src, sizeof(float) * (size_t)(frames - m)) && worst < 1e-7 &&
              !e.playing && out[frames] == 0 && e.end_level == 1,
              "with looping off and an end fade of %d frames the note is as recorded up to "
              "its last %d, which fade out to nothing (within %.1g)", n, m, worst);
    }

    /* A tone that stops short: without the fade it ends on a step as large
     * as its last sample, with it on none larger than its own. */
    for (int i = 0; i < FRAMES; i++)
        tone[i] = (float)(0.5 * sin(2 * M_PI * 220.5 * i / rate + 1));
    float own = max_step(tone, 0, FRAMES), last = fabsf(tone[FRAMES - 1]);
    float steps[2];
    for (int with = 0; with <= 1; with++) {
        engine_init(&e, tone, NULL, 1, FRAMES, rate);
        engine_set_loop_on(&e, false);
        engine_set_end_fade(&e, with ? rate / 200 : 0);
        engine_play(&e, 0);
        memset(out, 0, sizeof out);
        engine_render(&e, out, N);
        steps[with] = max_step(out, 0, N);
    }
    CHECK(last > 0.3f && fabsf(steps[0] - last) < 1e-6f && steps[1] <= own * 1.02f,
          "a tone that stops short at %.2f of full scale ends on a step of %.4f as "
          "recorded, and with an end fade of 5 ms on none larger than its own %.4f (%.4f)",
          last, steps[0], own, steps[1]);

    /* A loop that comes round is never touched, though it end where the
     * recording does, inside what the end fade would fade. */
    int same = 0;
    for (int fade = 0; fade <= 441; fade += 441) {
        for (int with = 0; with <= 1; with++) {
            engine_init(&e, tone, NULL, 1, FRAMES, rate);
            engine_set_loop(&e, 20000, FRAMES);
            engine_set_fade(&e, fade);
            engine_set_end_fade(&e, with ? 2205 : 0);
            engine_play(&e, 0);
            engine_render(&e, with ? out : ref, N);
        }
        same += !memcmp(out, ref, sizeof out) && e.playing && e.pos >= 20000;
    }
    CHECK(same == 2, "a loop that runs to the end of the recording comes round as it does "
          "without an end fade, sample for sample, with a loop fade and without");

    /* Past the loop the playhead is on its way to the end, looping or not. */
    play_loop(&e, s, ls, le, 441);
    engine_set_end_fade(&e, 110);
    engine_play(&e, le + 5000);
    memset(out, 0, sizeof out);
    engine_render(&e, out, N);
    int rest = frames - (int)le - 5000;
    double worst = 0;
    for (int i = rest - 110; i < rest; i++)
        worst = fmax(worst, fabs(out[i] - (double)(rest - i) / 111 * src[le + 5000 + i]));
    CHECK(!memcmp(out + e.fade_len, src + le + 5000 + e.fade_len,
                  sizeof(float) * (size_t)(rest - 110 - e.fade_len)) && worst < 1e-7 && !e.playing,
          "played from past the loop end with looping on, the release fades at its end too");

    /* Looping turned off when the playhead is already within the fade of
     * the end: it is faded from there over what is left. Turned on again,
     * the level comes back up over 5 ms. Neither clicks. */
    for (int back = 0; back <= 1; back++) {
        engine_init(&e, tone, NULL, 1, FRAMES, rate);
        engine_set_loop(&e, 20000, FRAMES);
        engine_set_end_fade(&e, 2205);
        engine_play(&e, 0);
        memset(out, 0, sizeof out);
        int at = FRAMES - 600, on = at + 300;
        engine_render(&e, out, at);
        engine_set_loop_on(&e, false);
        if (back) {
            engine_render(&e, out + at, on - at);
            engine_set_loop_on(&e, true);
            engine_render(&e, out + on, N - on);
            double low = 0, high = 0;
            for (int i = on - 4; i < on; i++)
                low = fmax(low, fabs(out[i] / tone[i]));
            /* Round the loop it is the tone again, in full, once 5 ms have gone. */
            int ok = 1;
            for (int i = on + e.fade_len; i < FRAMES; i++)
                ok = ok && out[i] == tone[i];
            for (int i = FRAMES; i < FRAMES + 3000; i++)
                ok = ok && out[i] == tone[20000 + i - FRAMES];
            for (int i = on; i < on + e.fade_len; i++)
                high = fmax(high, fabs(out[i] - tone[i]));
            CHECK(low < 0.52 && low > 0.45 && ok && e.playing &&
                  max_step(out, at - 100, FRAMES + 3000) <= own * 1.02f,
                  "looping turned on again half way down an end fade brings the note back up "
                  "from %.2f of its level in 5 ms, and round its loop, without a click "
                  "(largest step %.4f, the tone's %.4f)", low,
                  max_step(out, at - 100, FRAMES + 3000), own);
        } else {
            engine_render(&e, out + at, N - at);
            double worst = 0;
            for (int i = at; i < FRAMES; i++)
                worst = fmax(worst, fabs(out[i] - (double)(FRAMES - i) / 601 * tone[i]));
            CHECK(!memcmp(out, tone, sizeof(float) * (size_t)at) && worst < 1e-7 && !e.playing &&
                  max_step(out, at - 100, N) <= own * 1.02f,
                  "looping turned off %d frames from the end, inside an end fade of 2205, "
                  "fades the note from there over those %d (largest step %.4f, the tone's "
                  "%.4f)", FRAMES - at, FRAMES - at, max_step(out, at - 100, N), own);
        }
    }

    /* Stopped half way down the fade, the note dies from the level it has. */
    engine_init(&e, tone, NULL, 1, FRAMES, rate);
    engine_set_loop_on(&e, false);
    engine_set_end_fade(&e, 2205);
    engine_play(&e, 0);
    memset(out, 0, sizeof out);
    engine_render(&e, out, FRAMES - 1100);
    float level = e.end_level;
    engine_stop(&e);
    engine_render(&e, out + FRAMES - 1100, 2000);
    CHECK(fabsf(level - 0.5f) < 0.01f && max_step(out, FRAMES - 1200, FRAMES) <= own * 1.02f &&
          out[FRAMES - 1100 + e.fade_len] == 0,
          "stopped half way down an end fade, the note dies away from the level it had "
          "there (%.2f), without a step up (largest step %.4f, the tone's %.4f)", level,
          max_step(out, FRAMES - 1200, FRAMES), own);

    /* The playhead told to stop so many frames on: it leaves its loop, plays
     * that many frames more, and the end fade ends there. With fewer to go
     * than the fade is long the note is faded over those there are. */
    static const struct { int fade, more; } ends[] = {
        {110, 5000}, {110, 110}, {2205, 700}, {0, 3000}, {110, 1}, {110, 0}, {110, 40000},
    };
    for (size_t q = 0; q < sizeof ends / sizeof *ends; q++) {
        int n = ends[q].fade, more = ends[q].more, held = (int)le + 2 * (int)(le - ls) + 900;
        play_loop(&e, s, ls, le, 441);
        engine_set_end_fade(&e, n);
        memset(out, 0, sizeof out);
        engine_render(&e, out, held);
        int64_t from = e.pos;
        engine_end_in(&e, more);
        engine_render(&e, out + held, N - held);
        /* Never fewer than one frame, nor more than the recording has. */
        int played = more < 1 ? 1 : more > frames - from ? frames - (int)from : more;
        int faded = n < played ? n : played;
        double worst = 0;
        for (int i = 0; i < played; i++) {
            int left = played - i;
            double g = left <= faded ? (double)left / (faded + 1) : 1;
            worst = fmax(worst, fabs(out[held + i] - g * src[from + i]));
        }
        CHECK(from > ls && from < le - 441 && worst < 1e-7 && out[held + played] == 0 &&
              !memcmp(out + held, src + from, sizeof(float) * (size_t)(played - faded)) &&
              !e.playing && !e.loop_on && e.pos == from + played &&
              (!n || played < 2 || max_step(out, held - 100, N) <= natural),
              "told to stop %d frames on with an end fade of %d, the note leaves its loop "
              "and plays %d frames more, the last %d of them fading to nothing there%s", more,
              n, played, faded, more > frames - from ? ": the recording ends first" : "");
    }
    /* The end is moved while the fade is under way: it goes on from the
     * level it has. And looping turned on again takes the end away. */
    play_loop(&e, s, ls, le, 441);
    engine_set_end_fade(&e, 1000);
    memset(out, 0, sizeof out);
    int held = (int)le + 900;
    engine_render(&e, out, held);
    engine_end_in(&e, 1500);
    engine_render(&e, out + held, 1000);
    float before = e.end_level;
    engine_end_in(&e, 200);
    engine_render(&e, out + held + 1000, 50);
    float during = e.end_level;
    engine_set_loop_on(&e, true);
    engine_render(&e, out + held + 1050, N - held - 1050);
    CHECK(fabsf(before - 0.5f) < 0.01f && during < before && during > 0.3f &&
          e.playing && e.loop_on && e.end_at == frames && e.pos >= ls && e.pos < le &&
          e.end_level == 1 && max_step(out, held, N) <= natural * 1.05f,
          "an end brought nearer half way down the fade fades on from that level (%.2f, then "
          "%.2f), and looping turned on again has the note back in its loop at full level, "
          "without a click (largest step %.4f, the note's %.4f)", before, during,
          max_step(out, held, N), natural);
}

/* ---------- the keyboard ---------- */

/* What the engine plays of the note from its start with that loop and fade,
 * which is what the root key plays. */
static void root_stream(const Sample *s, int64_t ls, int64_t le, int64_t fade, float *out, int n)
{
    Engine e;
    play_loop(&e, s, ls, le, fade);
    engine_render(&e, out, n);
}

/* That stream at a place between its frames, worked out the long way: every
 * frame within 96 of the place, weighed by the sinc that passes all that a
 * recording holds. Frames from before the note began are silence. */
static double stream_at(const float *x, int n, double pos)
{
    enum { REACH = 96 };
    int64_t i0 = (int64_t)floor(pos);
    double acc = 0, sum = 0;
    for (int64_t k = i0 - REACH + 1; k <= i0 + REACH; k++) {
        double t = pos - (double)k, u = t / REACH;
        double w = (fabs(t) < 1e-9 ? 1 : sin(M_PI * t) / (M_PI * t)) * (0.5 + 0.5 * cos(M_PI * u));
        sum += w;
        if (k >= 0 && k < n)
            acc += w * x[k];
    }
    return acc / sum;
}

static void press(Keys *k, const Sample *s, int64_t ls, int64_t le, int64_t fade, int note,
                  int root)
{
    Engine like;
    play_loop(&like, s, ls, le, fade);
    keys_note_on(k, &like, note, note_ratio(note, root));
}

static void test_note_names(void)
{
    char buf[8];
    int n = -1;
    note_name(60, buf, sizeof buf);
    CHECK(!strcmp(buf, "C4"), "note 60 is named C4 (%s)", buf);
    note_name(55, buf, sizeof buf);
    CHECK(!strcmp(buf, "G3"), "note 55 is named G3 (%s)", buf);
    note_name(61, buf, sizeof buf);
    CHECK(!strcmp(buf, "C#4"), "note 61 is named C#4 (%s)", buf);
    note_name(0, buf, sizeof buf);
    CHECK(!strcmp(buf, "C-1"), "note 0 is named C-1 (%s)", buf);
    note_name(127, buf, sizeof buf);
    CHECK(!strcmp(buf, "G9"), "note 127 is named G9 (%s)", buf);

    int all = 1;
    for (int i = NOTE_MIN; i <= NOTE_MAX; i++) {
        note_name(i, buf, sizeof buf);
        all = all && note_parse(buf, 60, &n) && n == i;
    }
    CHECK(all, "every note is read back from its name");
    CHECK(note_parse("g3", 60, &n) && n == 55, "g3 is read as G3");
    CHECK(note_parse(" F#2 ", 60, &n) && n == 42, "F#2 is read with spaces round it");
    CHECK(note_parse("Bb4", 60, &n) && n == 70, "Bb4 is read as A#4 (%d)", n);
    CHECK(note_parse("bb", 60, &n) && n == 58, "a note without an octave is the nearest of that name: "
          "bb by C4 is A#3 (%d)", n);
    CHECK(note_parse("d", 55, &n) && n == 50, "d by G3 is D3 (%d)", n);
    CHECK(note_parse("a", 55, &n) && n == 57, "a by G3 is A3 (%d)", n);
    CHECK(note_parse("c-1", 60, &n) && n == 0, "c-1 is the lowest note");
    CHECK(note_parse("72", 60, &n) && n == 72, "a plain number is the number of the note");
    CHECK(!note_parse("", 60, &n) && !note_parse("h3", 60, &n) && !note_parse("c4x", 60, &n) &&
          !note_parse("a9", 60, &n) && !note_parse("128", 60, &n) && !note_parse("c 12", 60, &n),
          "what is not a note on the keyboard is refused");

    CHECK(note_nearest(440) == 69 && note_nearest(196) == 55 && note_nearest(261.6) == 60 &&
          note_nearest(450) == 69 && note_nearest(0) == -1 && note_nearest(1e6) == -1,
          "the note nearest to a pitch is found");
    CHECK(note_ratio(55, 55) == 1, "the root key plays the note at exactly its own speed");
    CHECK(fabs(note_ratio(67, 55) - 2) < 1e-12 && fabs(note_ratio(43, 55) - 0.5) < 1e-12,
          "an octave up is twice as fast and an octave down half");
    CHECK(fabs(1200 * log2(note_ratio(62, 55) / 1.5)) < 2.0 &&
          fabs(note_ratio(62, 55) - pow(2, 7 / 12.0)) < 1e-12,
          "a fifth up is seven twelfths of an octave, %.2f cents from three to two",
          1200 * log2(note_ratio(62, 55) / 1.5));
    CHECK(note_is_black(61) && note_is_black(70) && !note_is_black(60) && !note_is_black(64) &&
          !note_is_black(65), "the black keys are told from the white");

    /* The computer keys: three octaves from an octave below the root, laid
     * out as the keys are. */
    char keys[NOTE_MAX + 1], got[40];
    note_typing(60 - 12, keys);
    memcpy(got, keys + 48, 37);
    got[37] = 0;
    CHECK(!strcmp(got, "zsxdcvgbhnjm,l.;/q2w3e4rt6y7ui9o0p-[]"),
          "with the root on C4 the computer keys play C3 to C6 as a keyboard lies: %s", got);
    CHECK(!keys[47] && !keys[85], "and nothing outside those three octaves");
    note_typing(55 - 12, keys);
    memcpy(got, keys + 43, 37);
    got[37] = 0;
    CHECK(!strcmp(got, "zsxdcvgbhnmk,l.;/q2w3er5t6y7ui9o0p[=]") && keys[55] == ',' &&
          keys[62] == 'w', "with the root on G3 they play G2 to G5, the root on the comma and "
          "the fifth above it on W: %s", got);
    int fits = 1;
    for (int root = NOTE_MIN; root <= NOTE_MAX; root++) {
        char seen[128] = {0};
        note_typing(root - 12, keys);
        for (int n = NOTE_MIN; n <= NOTE_MAX; n++) {
            int in = n >= root - 12 && n <= root + 24, c = (unsigned char)keys[n];
            /* Every note in reach has a key of its own, on a row for its colour. */
            fits = fits && (in ? c && !seen[c]++ : !c) &&
                   (!c || !strchr(note_is_black(n) ? "zxcvbnm,./qwertyuiop[]"
                                                   : "asdfghjkl;'1234567890-=", c));
        }
        int black = note_is_black(root);
        fits = fits && keys[root] == (black ? 'k' : ',') &&
               (root < 12 || keys[root - 12] == (black ? 'a' : 'z')) &&
               (root + 12 > NOTE_MAX || keys[root + 12] == (black ? '5' : 't')) &&
               (root + 24 > NOTE_MAX || keys[root + 24] == (black ? '=' : ']'));
    }
    CHECK(fits, "from any root the computer keys reach an octave below it and two above, each "
          "note on a key of its own, the root on the comma or, when it is a black key, on K");
}

/* The keys play the looped note as an instrument: the root key as recorded,
 * and every other key the same thing faster or slower. */
static void test_keys(const Sample *s)
{
    enum { N = 60000, ROOT = 55 };
    static float out[N], ref[2 * N], mix[N];
    static Keys k;
    const float *src = s->ch[0];
    const int rate = s->rate, fade = rate / 50;

    double hz = sample_pitch(s);
    CHECK(fabs(hz - 196.0) < 0.2 && note_nearest(hz) == ROOT,
          "the pitch of the reed is found: %.2f Hz, nearest G3", hz);
    {
        static float noise[8000], tone[8000];
        Sample z = {0};
        z.rate = 8000;
        z.channels = 1;
        z.frames = 8000;
        for (int i = 0; i < 8000; i++) {
            noise[i] = (float)rand() / RAND_MAX - 0.5f;
            tone[i] = (float)(0.5 * sin(2 * M_PI * 440.0 * i / 8000) +
                              0.3 * sin(2 * M_PI * 880.0 * i / 8000 + 1) +
                              0.4 * sin(2 * M_PI * 1320.0 * i / 8000 + 2));
        }
        z.ch[0] = z.mix = noise;
        CHECK(sample_pitch(&z) == 0, "noise has no pitch to find");
        z.ch[0] = z.mix = tone;
        hz = sample_pitch(&z);
        CHECK(fabs(hz - 440) < 0.5, "a tone with strong overtones has the pitch of its "
              "fundamental: %.2f Hz", hz);
    }

    /* A loop of about twenty cycles, in step, so that it comes round often. */
    int64_t ls = sample_zero_near(s, 12000, 200, 0, s->frames);
    int64_t le = sample_zero_near(s, ls + 2250, 200, 0, s->frames);

    /* The root key: the note as the engine plays it, sample for sample. */
    keys_init(&k, rate);
    keys_set_release(&k, KEYS_FADE, k.release);
    root_stream(s, ls, le, fade, ref, N);
    memset(out, 0, sizeof out);
    press(&k, s, ls, le, fade, ROOT, ROOT);
    keys_mix(&k, out, N);
    CHECK(!memcmp(out, ref, sizeof out) && !memcmp(out, src, sizeof(float) * (size_t)(le - fade)),
          "the root key plays the note as recorded, attack and loop, sample for sample");
    CHECK(keys_sounding(&k) == 1 && keys_newest(&k) && keys_newest(&k)->note == ROOT &&
          keys_newest(&k)->eng.pos >= ls && keys_newest(&k)->eng.pos < le,
          "the note holds in its loop for as long as the key is down");

    /* Let go with the release set to fade, it dies away without a click and
     * is gone. */
    float step = max_step(out, N - 4000, N);
    memset(out, 0, sizeof out);
    keys_note_off(&k, ROOT);
    CHECK(!keys_newest(&k) && keys_sounding(&k) == 1, "a key let go is no longer held");
    keys_mix(&k, out, 4000);
    int tail = 0;
    for (int i = 0; i < 4000; i++)
        if (out[i] != 0)
            tail = i + 1;
    double early = 0, late = 0;
    for (int i = 0; i < 300; i++) {
        early += (double)out[i] * out[i];
        late += (double)out[k.release - 300 + i] * out[k.release - 300 + i];
    }
    CHECK(tail > k.release / 2 && tail <= k.release && keys_sounding(&k) == 0,
          "a note let go dies away in %d ms and is gone", tail * 1000 / rate);
    CHECK(late < 0.001 * early && max_step(out, 0, 4000) <= step * 1.01f,
          "it dies away smoothly: no step larger than the note's own (%.4f, %.4f)",
          max_step(out, 0, 4000), step);

    /* Every other key plays what the root key plays, faster or slower: the
     * attack from its first sample, then the loop coming round with its
     * fade, all at the speed of the key. Checked against the root key's
     * output read the long way at that speed, over the attack and many
     * times round the loop; first a loop in step, then one out of step,
     * which glides. */
    static const int keys[] = {62, 43, 74, 56, 54};
    for (int glide = 0; glide <= 1; glide++) {
        int64_t end = le + (glide ? 31 : 0);
        Engine probe;
        play_loop(&probe, s, ls, end, fade);
        int64_t lag = engine_fade_lag(&probe, end, ls, fade);
        if (glide)
            CHECK(lag != 0, "the loop that is out of step glides by %lld samples", (long long)lag);
        else
            CHECK(lag == 0, "the loop in step does not glide");
        root_stream(s, ls, end, fade, ref, 2 * N);
        for (size_t q = 0; q < sizeof keys / sizeof *keys; q++) {
            int key = keys[q];
            double ratio = note_ratio(key, ROOT);
            int n = (int)fmin(N, (2 * N - 200) / ratio);
            memset(out, 0, sizeof out);
            keys_init(&k, rate);
            press(&k, s, ls, end, fade, key, ROOT);
            keys_mix(&k, out, n);
            double worst = 0, peak = 0;
            for (int i = 0; i < n; i++) {
                worst = fmax(worst, fabs(out[i] - stream_at(ref, 2 * N, i * ratio)));
                peak = fmax(peak, fabs(out[i]));
            }
            int rounds = (int)((n * ratio - ls) / (double)(end - ls));
            char name[8];
            note_name(key, name, sizeof name);
            CHECK(worst < 0.002 * peak && rounds >= (ratio > 1 ? 20 : 5),
                  "%s is the root key's note %+d semitones%s: attack and %d times round the "
                  "loop, within %.4f%% of its peak", name, key - ROOT,
                  glide ? ", gliding" : "", rounds, 100 * worst / peak);
        }
    }

    /* A fifth above the root sounds a fifth above it, and holds its level
     * and its smoothness as the loop comes round up there. */
    root_stream(s, ls, le, fade, ref, N);
    memset(out, 0, sizeof out);
    keys_init(&k, rate);
    press(&k, s, ls, le, fade, ROOT + 7, ROOT);
    keys_mix(&k, out, N);
    double held = pitch_hz(ref, 20000, N, rate), fifth = pitch_hz(out, 20000, N, rate);
    double cents = 1200 * log2(fifth / held);
    CHECK(fabs(cents - 700) < 0.5, "a fifth above the root is heard %.2f cents above it: "
          "%.2f Hz against %.2f Hz", cents, fifth, held);
    /* The reed swells and sinks a little within this loop, on any key. */
    int period = (int)lround(rate / fifth), cycle = (int)lround(rate / held);
    double lo, hi, root_lo, root_hi;
    level_range(out, 20000, N - 2 * period, period, &lo, &hi);
    level_range(ref, 20000, N - 2 * cycle, cycle, &root_lo, &root_hi);
    CHECK(hi - lo < root_hi - root_lo + 0.1,
          "its level holds as the loop comes round as it does on the root key: within %.2f dB "
          "over %d rounds, the root key's within %.2f dB", hi - lo,
          (int)((N - 20000) * note_ratio(ROOT + 7, ROOT) / (double)(le - ls)), root_hi - root_lo);
    CHECK(max_step(out, 20000, N) < 1.6f * max_step(ref, 20000, N),
          "nothing clicks: its largest step is %.4f, the root key's %.4f, at one and a half "
          "times the speed", max_step(out, 20000, N), max_step(ref, 20000, N));

    /* The loop can be moved under held keys, as under Play. */
    int64_t ls2 = sample_zero_near(s, 20000, 200, 0, s->frames);
    int64_t le2 = sample_zero_near(s, ls2 + 2250, 200, 0, s->frames);
    keys_set_loop(&k, ls2, le2);
    keys_set_fade(&k, 0);
    memset(out, 0, sizeof out);
    keys_mix(&k, out, N);
    const Voice *v = keys_newest(&k);
    CHECK(v && v->eng.loop_start == ls2 && v->eng.loop_end == le2 && v->eng.pos >= ls2 &&
          v->eng.pos < le2 && v->eng.xfade == 0, "a loop moved under a held key is the loop it plays");
    keys_set_loop_on(&k, false);
    memset(out, 0, sizeof out);
    keys_mix(&k, out, N);
    CHECK(keys_sounding(&k) == 0 && fabsf(out[N - 1]) == 0,
          "with looping off a held key plays out through the release and ends");

    /* Several keys at once: each its own note, and together kept within
     * full scale. The same note twice is two notes. */
    static const int chord[] = {55, 59, 62, 67, 55, 43};
    keys_init(&k, rate);
    keys_set_release(&k, KEYS_FADE, k.release);
    memset(mix, 0, sizeof mix);
    for (size_t q = 0; q < sizeof chord / sizeof *chord; q++)
        press(&k, s, ls, le, fade, chord[q], ROOT);
    CHECK(keys_sounding(&k) == 6 && keys_newest(&k)->note == 43, "six keys down are six notes");
    keys_mix(&k, mix, N);
    float top = 0, raw = 0;
    for (size_t q = 0; q < sizeof chord / sizeof *chord; q++) {
        static Keys one;
        keys_init(&one, rate);
        memset(out, 0, sizeof out);
        press(&one, s, ls, le, fade, chord[q], ROOT);
        keys_mix(&one, out, N);
        for (int i = 0; i < N; i++)
            ref[i] = (q ? ref[i] : 0) + out[i];
    }
    for (int i = 0; i < N; i++) {
        top = fmaxf(top, fabsf(mix[i]));
        raw = fmaxf(raw, fabsf(ref[i]));
    }
    CHECK(raw > 1.2f && top <= 1.0f, "a chord that adds up to %.2f of full scale is turned down "
          "to stay within it (%.3f)", raw, top);
    /* Turned down as a whole, not clipped: at any moment late in the chord
     * it is the sum of its notes at one level. */
    double err = 0, least = 1, most = 0;
    for (int w = N - 8000; w + 400 <= N; w += 400) {
        double ab = 0, bb = 0;
        for (int i = w; i < w + 400; i++) {
            ab += (double)mix[i] * ref[i];
            bb += (double)ref[i] * ref[i];
        }
        for (int i = w; i < w + 400; i++)
            err = fmax(err, fabs(mix[i] - ab / bb * ref[i]));
        least = fmin(least, ab / bb);
        most = fmax(most, ab / bb);
    }
    CHECK(err < 0.03 && most < 1 && least > 1 / raw - 0.02,
          "it is the sum of its notes at %.2f to %.2f of their level, within %.3f", least, most,
          err);
    keys_note_off(&k, 55);
    CHECK(keys_sounding(&k) == 6 && keys_newest(&k)->note == 43,
          "letting go of a key lets its notes die away and leaves the others held");
    keys_all_off(&k);
    memset(mix, 0, sizeof mix);
    keys_mix(&k, mix, N);
    CHECK(keys_sounding(&k) == 0 && k.limit == 1 && mix[N - 1] == 0,
          "with every key let go the keyboard falls silent and the level comes back");

    /* More keys than there are voices: the newest sound, the oldest give way. */
    keys_init(&k, rate);
    for (int i = 0; i < KEYS_VOICES + 3; i++)
        press(&k, s, ls, le, fade, 40 + i, ROOT);
    memset(mix, 0, sizeof mix);
    keys_mix(&k, mix, k.cut);
    int oldest = 1000;
    for (int i = 0; i < KEYS_SLOTS; i++)
        if (k.v[i].on && k.v[i].note < oldest)
            oldest = k.v[i].note;
    CHECK(keys_sounding(&k) == KEYS_VOICES && keys_newest(&k)->note == 40 + KEYS_VOICES + 2 &&
          oldest == 43, "past %d notes at once the oldest give way to the newest", KEYS_VOICES);
}

/* What a note does once its key is let go: it plays on from where it is
 * through the rest of the note, or, set to fade, dies away over the fade
 * length. */
static void test_keys_release(const Sample *s)
{
    enum { N = 100000, ROOT = 55 };
    static float out[N], ref[N], solo[N];
    static Keys k;
    const float *src = s->ch[0];
    const int rate = s->rate, fade = rate / 50, frames = (int)s->frames;
    float natural = max_step(src, 0, frames);

    /* A loop of about twenty cycles, in step. */
    int64_t ls = sample_zero_near(s, 12000, 200, 0, s->frames);
    int64_t le = sample_zero_near(s, ls + 2250, 200, 0, s->frames);
    int len = (int)(le - ls);

    /* The root key, let go in the body of its loop after going round it
     * some times: from there on it is the recording, to its last frame. */
    int held = (int)le + 3 * len + len / 3;
    keys_init(&k, rate);
    CHECK(k.mode == KEYS_PLAY_OUT, "a note let go plays out unless it is set to fade");
    root_stream(s, ls, le, fade, ref, held);
    memset(out, 0, sizeof out);
    press(&k, s, ls, le, fade, ROOT, ROOT);
    keys_mix(&k, out, held);
    int64_t at = k.v[0].eng.pos;
    keys_note_off(&k, ROOT);
    const Voice *v = keys_shown(&k);
    CHECK(!keys_newest(&k) && keys_sounding(&k) == 1 && v && v->note == ROOT && !v->held &&
          v->out && !v->rel_len && !v->eng.loop_on,
          "a key let go is no longer held, and its note goes on sounding, out of its loop");
    int rest = frames - (int)at;
    keys_mix(&k, out + held, rest - 1);
    CHECK(keys_sounding(&k) == 1 && keys_shown(&k) == v && v->eng.pos == frames - 1 &&
          v->eng.pos > le, "it plays on past the loop end, to the last frame of the note");
    keys_mix(&k, out + held + rest - 1, N - held - rest + 1);
    int after = 0;
    for (int i = held + rest; i < N; i++)
        after += out[i] != 0;
    CHECK(at > ls && at < le - fade && !memcmp(out, ref, sizeof(float) * (size_t)held) &&
          !memcmp(out + held, src + at, sizeof(float) * (size_t)rest) && !after &&
          keys_sounding(&k) == 0 && !keys_shown(&k),
          "the root key let go at %.3f s, in its loop, plays the rest of the note from there "
          "as recorded, sample for sample (%.3f s of it), and is gone when the note ends",
          (double)at / rate, (double)rest / rate);
    CHECK(max_step(out, held - 100, held + rest) <= natural,
          "nothing clicks where it is let go, nor as it leaves the loop: the largest step is "
          "%.4f, in the note %.4f", max_step(out, held - 100, held + rest), natural);

    /* Let go before it has reached its loop, it is the whole recording. */
    keys_init(&k, rate);
    memset(out, 0, sizeof out);
    press(&k, s, ls, le, fade, ROOT, ROOT);
    keys_mix(&k, out, 3000);
    keys_note_off(&k, ROOT);
    keys_mix(&k, out + 3000, N - 3000);
    CHECK(!memcmp(out, src, sizeof(float) * (size_t)frames) && out[frames] == 0 &&
          keys_sounding(&k) == 0,
          "let go in its attack, the note plays through its loop once and on to its end: the "
          "recording, sample for sample");

    /* Let go while the loop is fading back into its start: it is what the
     * engine plays when looping is turned off at that moment. What had
     * faded in fades away again and the note plays on from the loop end. */
    double dip = 0, bump = 0;
    float steepest = 0;
    int cases = 0, same = 0, ends = 0;
    for (int into = 1; into < fade; into += 37, cases++) {
        int down = (int)le + 2 * len - fade + into;
        Engine e;
        play_loop(&e, s, ls, le, fade);
        engine_render(&e, ref, down);
        engine_set_loop_on(&e, false);
        engine_render(&e, ref + down, N - down);
        keys_init(&k, rate);
        memset(out, 0, sizeof out);
        press(&k, s, ls, le, fade, ROOT, ROOT);
        keys_mix(&k, out, down);
        int fading = k.v[0].eng.xf_len != 0;
        keys_note_off(&k, ROOT);
        keys_mix(&k, out + down, N - down);
        int end = down + frames - (int)(le - fade + into);
        same += fading && !memcmp(out, ref, sizeof out);
        ends += !memcmp(out + end - 4000, src + frames - 4000, sizeof(float) * 4000) &&
                out[end] == 0 && keys_sounding(&k) == 0;
        steepest = fmaxf(steepest, max_step(out, down - 100, down + 2 * fade));
        /* The level of the note where it leaves the loop, a cycle at a time,
         * against the levels the recording has there and before the loop
         * start, which are the two it was fading between. */
        int cycle = len / 20;
        for (int i = down - into; i + cycle <= down + fade; i += cycle / 4) {
            double got = 0, end = 0, start = 0;
            for (int j = 0; j < cycle; j++) {
                int64_t o = i - (down - into) + j - fade;
                got += (double)out[i + j] * out[i + j];
                end += (double)src[le + o] * src[le + o];
                start += (double)src[ls + o] * src[ls + o];
            }
            dip = fmax(dip, 10 * log10(fmin(end, start) / got));
            bump = fmax(bump, 10 * log10(got / fmax(end, start)));
        }
    }
    CHECK(cases >= 10 && same == cases && ends == cases,
          "let go at %d moments of the loop fade, the note plays on from the loop end as the "
          "engine does with looping turned off there, and ends as the recording does", cases);
    CHECK(steepest <= natural * 1.05f && dip < 0.1 && bump < 0.1,
          "what had faded in fades away without a click or a dip: the largest step is %.4f, "
          "in the note %.4f, and the level stays between those of the two it was fading "
          "between (%.2f dB under, %.2f dB over)", steepest, natural, dip, bump);

    /* Other keys play out what the root key plays out, at their speed. */
    static const int keys[] = {62, 43, 74};
    for (size_t q = 0; q < sizeof keys / sizeof *keys; q++) {
        int key = keys[q];
        double ratio = note_ratio(key, ROOT);
        int down = (int)((double)(le + len / 2) / ratio);
        keys_init(&k, rate);
        memset(out, 0, sizeof out);
        press(&k, s, ls, le, fade, key, ROOT);
        keys_mix(&k, out, down);
        /* What its engine has played by now is what the root key would
         * have, and is let go there. */
        int got = (int)k.v[0].got;
        Engine e;
        play_loop(&e, s, ls, le, fade);
        engine_render(&e, ref, got);
        int64_t from = e.pos;
        engine_set_loop_on(&e, false);
        engine_render(&e, ref + got, N - got);
        keys_note_off(&k, key);
        int n = (int)fmin(N, (got + (double)(frames - from)) / ratio + 64);
        keys_mix(&k, out + down, N - down);
        double worst = 0, peak = 0;
        int tail = 0;
        for (int i = 0; i < n; i++) {
            worst = fmax(worst, fabs(out[i] - stream_at(ref, N, i * ratio)));
            peak = fmax(peak, fabs(out[i]));
        }
        for (int i = 0; i < N; i++)
            if (fabsf(out[i]) > 1e-4f)
                tail = i + 1;
        char name[8];
        note_name(key, name, sizeof name);
        CHECK(from > ls && from < le && worst < 0.002 * peak && keys_sounding(&k) == 0 &&
              abs(tail - (int)((got + (double)(frames - from)) / ratio)) < 300,
              "%s let go in its loop plays out what the root key does, %+d semitones: the "
              "rest of the note in %.2f s, within %.4f%% of its peak", name, key - ROOT,
              (tail - down) / (double)rate, 100 * worst / peak);
    }

    /* A note that is playing out has left its loop for good: turning
     * looping off and on, moving the loop or changing its fade under it
     * changes nothing of it. */
    keys_init(&k, rate);
    memset(out, 0, sizeof out);
    press(&k, s, ls, le, fade, ROOT, ROOT);
    keys_mix(&k, out, held);
    keys_note_off(&k, ROOT);
    keys_mix(&k, out + held, 500);
    keys_set_loop_on(&k, false);
    keys_set_loop_on(&k, true);
    keys_set_loop(&k, ls + 300, le + 4000);
    keys_set_fade(&k, 3 * fade);
    keys_mix(&k, out + held + 500, N - held - 500);
    CHECK(!memcmp(out + held, src + at, sizeof(float) * (size_t)rest) && out[held + rest] == 0 &&
          keys_sounding(&k) == 0,
          "a note that is playing out stays out of its loop when looping is turned off and "
          "on and the loop is moved under it");

    /* The playhead to show: the key pressed last that is down, and with
     * none down the note let go last. */
    keys_init(&k, rate);
    memset(out, 0, sizeof out);
    for (int i = 0; i < 3; i++)
        press(&k, s, ls, le, fade, 50 + i, ROOT);
    int shown_held = keys_shown(&k) == keys_newest(&k) && keys_shown(&k)->note == 52;
    keys_note_off(&k, 52);
    int shown_next = keys_shown(&k)->note == 51 && keys_shown(&k)->held;
    keys_note_off(&k, 50);
    keys_note_off(&k, 51);
    int shown_last = keys_shown(&k)->note == 51 && !keys_shown(&k)->held && !keys_newest(&k);
    press(&k, s, ls, le, fade, 60, ROOT);
    CHECK(shown_held && shown_next && shown_last && keys_shown(&k)->note == 60 &&
          keys_sounding(&k) == 4,
          "the note to show is the one from the key pressed last that is down, and with no "
          "key down the one let go last");

    /* Set to fade, a note let go dies away over the fade length, still
     * going round its loop: what it would have played held, at a level
     * that falls to nothing. */
    static const int lengths[] = {1, 221, 1323, 11025};
    for (size_t q = 0; q < sizeof lengths / sizeof *lengths; q++) {
        int n = lengths[q];
        keys_init(&k, rate);
        keys_set_release(&k, KEYS_FADE, n);
        root_stream(s, ls, le, fade, ref, N);
        memset(out, 0, sizeof out);
        press(&k, s, ls, le, fade, ROOT, ROOT);
        keys_mix(&k, out, held);
        keys_note_off(&k, ROOT);
        int phase = keys_shown(&k) && !keys_shown(&k)->out && keys_shown(&k)->rel_len == n;
        keys_mix(&k, out + held, n - 1);
        int64_t pos = k.v[0].eng.pos;
        int alive = keys_sounding(&k) == 1;
        keys_mix(&k, out + held + n - 1, N - held - n + 1);
        double worst = 0;
        int tail = 0;
        for (int i = 0; i < n; i++) {
            double t = (double)(n - i) / n;
            worst = fmax(worst, fabs(out[held + i] - t * t * ref[held + i]));
        }
        for (int i = held; i < N; i++)
            if (out[i] != 0)
                tail = i + 1 - held;
        CHECK(phase && alive && pos >= ls && pos < le && tail <= n && (n < 3 || tail > n / 2) &&
              worst < 1e-6 && keys_sounding(&k) == 0 &&
              !memcmp(out, ref, sizeof(float) * (size_t)held),
              "with a fade of %d frames a note let go dies away in its loop over %d (%.1f ms)",
              n, tail, tail * 1000.0 / rate);
        if (n > 2 * len)
            CHECK(max_step(out, held - 100, held + n) <= natural * 1.05f,
                  "a fade longer than the loop takes it round the loop as it dies, without "
                  "a click (largest step %.4f)", max_step(out, held - 100, held + n));
    }

    /* Setting it to fade has the notes that are playing out die away from
     * then; set back, one that is dying away goes on doing so, and the next
     * note let go plays out. */
    keys_init(&k, rate);
    memset(out, 0, sizeof out);
    press(&k, s, ls, le, fade, ROOT, ROOT);
    keys_mix(&k, out, held);
    keys_note_off(&k, ROOT);
    keys_mix(&k, out + held, 2000);
    keys_set_release(&k, KEYS_FADE, 1000);
    int dying = keys_shown(&k) && keys_shown(&k)->rel_len == 1000;
    keys_mix(&k, out + held + 2000, 300);
    keys_set_release(&k, KEYS_PLAY_OUT, 1000);
    press(&k, s, ls, le, fade, ROOT + 12, ROOT);
    keys_note_off(&k, ROOT + 12);
    int outs = 0;
    for (int i = 0; i < KEYS_SLOTS; i++)
        outs += k.v[i].on && k.v[i].out && !k.v[i].rel_len;
    static Keys one;
    keys_init(&one, rate);
    memset(solo, 0, sizeof solo);
    press(&one, s, ls, le, fade, ROOT + 12, ROOT);
    keys_note_off(&one, ROOT + 12);
    keys_mix(&one, solo + held + 2300, N - held - 2300);
    keys_mix(&k, out + held + 2300, N - held - 2300);
    double worst = 0;
    for (int i = 0; i < 2000; i++)
        worst = fmax(worst, fabs(out[held + i] - src[at + i]));
    for (int i = 0; i < N - held - 2000; i++) {
        double t = i < 1000 ? (double)(1000 - i) / 1000 : 0;
        double want = (at + 2000 + i < frames ? t * t * src[at + 2000 + i] : 0) +
                      solo[held + 2000 + i];
        worst = fmax(worst, fabs(out[held + 2000 + i] - want));
    }
    CHECK(dying && outs == 1 && worst < 1e-6 && keys_sounding(&k) == 0,
          "set to fade while a note plays out, the note dies away from then over the fade "
          "length; set back while it does, it goes on dying away and the next note let go "
          "plays out (within %.1g)", worst);

    /* A key that stops playing is silenced, whatever notes let go do. */
    keys_init(&k, rate);
    memset(out, 0, sizeof out);
    press(&k, s, ls, le, fade, ROOT, ROOT);
    keys_mix(&k, out, held);
    keys_note_drop(&k, ROOT);
    keys_mix(&k, out + held, N - held);
    int tail = 0;
    for (int i = held; i < N; i++)
        if (out[i] != 0)
            tail = i + 1 - held;
    CHECK(tail > k.release / 2 && tail <= k.release && keys_sounding(&k) == 0,
          "a note that is dropped dies away over the fade length (%d ms) though notes let go "
          "play out", tail * 1000 / rate);

    /* The end fade is the engine's: a note that plays out, and a held one
     * with looping off, have the last of the recording faded as the engine
     * has it, on any key. On a tone that stops short, at full level. */
    {
        enum { FRAMES = 30000 };
        static float tone[FRAMES];
        for (int i = 0; i < FRAMES; i++)
            tone[i] = (float)(0.5 * sin(2 * M_PI * 220.5 * i / rate + 1));
        float own = max_step(tone, 0, FRAMES), last = fabsf(tone[FRAMES - 1]);
        const int n = rate / 200;
        Engine like;
        engine_init(&like, tone, NULL, 1, FRAMES, rate);
        engine_set_loop(&like, 20000, FRAMES - 3000);
        engine_set_end_fade(&like, n);
        static const int keys[] = {60, 67, 53};
        for (int let_go = 0; let_go <= 1; let_go++) {
            for (size_t q = 0; q < sizeof keys / sizeof *keys; q++) {
                double ratio = note_ratio(keys[q], 60);
                int down = (int)(45000 / ratio);
                keys_init(&k, rate);
                memset(out, 0, sizeof out);
                keys_note_on(&k, &like, keys[q], ratio);
                keys_mix(&k, out, down);
                int64_t from = k.v[0].eng.pos;
                if (let_go)
                    keys_note_off(&k, keys[q]);
                else
                    keys_set_loop_on(&k, false);
                keys_mix(&k, out + down, N - down);
                float step = max_step(out, down - 100, N);
                int rest = FRAMES - (int)from;
                double worst = 0;
                for (int i = 0; keys[q] == 60 && i < rest; i++) {
                    int left = rest - i;
                    double g = left <= n ? (double)left / (n + 1) : 1;
                    worst = fmax(worst, fabs(out[down + i] - g * tone[from + i]));
                }
                int exact = keys[q] != 60 ||
                            (!memcmp(out + down, tone + from, sizeof(float) * (size_t)(rest - n)) &&
                             worst < 1e-7 && out[down + rest] == 0);
                CHECK(last > 0.1f && from >= 20000 && from < FRAMES - 3000 && exact &&
                      keys_sounding(&k) == 0 && step <= own * (ratio > 1 ? ratio : 1) * 1.1f,
                      "a note that stops short at %.2f of full scale, %s %+d semitones from "
                      "its root, ends without a click: the end fade takes its last %d frames "
                      "down, and its largest step is %.4f, the note's %.4f", last,
                      let_go ? "let go to play out" : "held with looping turned off",
                      keys[q] - 60, n, step, own);
            }
        }
        /* It can be changed under a note that is sounding. */
        keys_init(&k, rate);
        memset(out, 0, sizeof out);
        keys_note_on(&k, &like, 60, 1);
        keys_mix(&k, out, 45000);
        int64_t from = k.v[0].eng.pos;
        keys_set_end_fade(&k, 0);
        keys_note_off(&k, 60);
        keys_mix(&k, out + 45000, N - 45000);
        int rest = FRAMES - (int)from;
        CHECK(!memcmp(out + 45000, tone + from, sizeof(float) * (size_t)rest) &&
              out[45000 + rest] == 0 && fabsf(out[45000 + rest - 1]) == last,
              "with the end fade set to 0 under it, the note plays out to its last sample as "
              "recorded, and stops there");
    }

    /* The tail: how much of the note a note let go plays. The root key
     * plays that many frames of the recording from where it was, the last
     * of them under the end fade, and is gone. */
    static const struct { int tail, fade; } tails[] = {
        {6615, 110}, {300, 110}, {4000, 6000}, {1, 110}, {50000, 110},
    };
    for (size_t q = 0; q < sizeof tails / sizeof *tails; q++) {
        int tail = tails[q].tail, n = tails[q].fade;
        Engine like;
        play_loop(&like, s, ls, le, fade);
        engine_set_end_fade(&like, n);
        keys_init(&k, rate);
        keys_set_tail(&k, tail);
        memset(out, 0, sizeof out);
        keys_note_on(&k, &like, ROOT, 1);
        keys_mix(&k, out, held);
        keys_note_off(&k, ROOT);
        keys_mix(&k, out + held, N - held);
        int played = tail > rest ? rest : tail, faded = n < played ? n : played;
        double worst = 0;
        for (int i = 0; i < played; i++) {
            int left = played - i;
            double g = left <= faded ? (double)left / (faded + 1) : 1;
            worst = fmax(worst, fabs(out[held + i] - g * src[at + i]));
        }
        CHECK(worst < 1e-7 && out[held + played] == 0 && keys_sounding(&k) == 0 &&
              !memcmp(out, ref, sizeof(float) * (size_t)held) &&
              !memcmp(out + held, src + at, sizeof(float) * (size_t)(played - faded)) &&
              (played < 2 || max_step(out, held - 100, N) <= natural),
              "with a tail of %d frames and an end fade of %d the root key let go plays %d "
              "frames more of the recording, the last %d fading out, and is gone%s", tail, n,
              played, faded, tail > rest ? ": the recording ends first" : "");
    }
    /* With no tail at all the note stops as the engine is stopped. */
    keys_init(&k, rate);
    keys_set_tail(&k, 0);
    memset(out, 0, sizeof out);
    press(&k, s, ls, le, fade, ROOT, ROOT);
    keys_mix(&k, out, held);
    keys_note_off(&k, ROOT);
    keys_mix(&k, out + held, N - held);
    int stop = 0;
    for (int i = held; i < N; i++)
        if (out[i] != 0)
            stop = i + 1 - held;
    CHECK(stop > 0 && stop <= rate / 200 && keys_sounding(&k) == 0 &&
          max_step(out, held - 100, N) <= natural,
          "with a tail of 0 the note dies in the %d frames of the engine's short fade, "
          "without a click", stop);

    /* Other keys play the same frames of the note, at their speed: what
     * the root key's engine plays when it is told to stop that many frames
     * on from where the note is heard to be. */
    for (size_t q = 0; q < sizeof keys / sizeof *keys; q++) {
        int key = keys[q], tail = 6000, n = 1500;
        double ratio = note_ratio(key, ROOT);
        int down = (int)((double)(le + len / 2) / ratio);
        Engine like;
        play_loop(&like, s, ls, le, fade);
        engine_set_end_fade(&like, n);
        keys_init(&k, rate);
        keys_set_tail(&k, tail);
        memset(out, 0, sizeof out);
        keys_note_on(&k, &like, key, ratio);
        keys_mix(&k, out, down);
        int heard = (int)floor(k.v[0].at); /* the frame of what the engine plays it is at */
        Engine e = like;
        engine_render(&e, ref, heard);
        engine_end_in(&e, tail);
        engine_render(&e, ref + heard, N - heard);
        keys_note_off(&k, key);
        keys_mix(&k, out + down, N - down);
        double worst = 0, peak = 0;
        int end = 0, n_out = (int)((heard + tail) / ratio) + 400;
        for (int i = 0; i < n_out; i++) {
            worst = fmax(worst, fabs(out[i] - stream_at(ref, N, i * ratio)));
            peak = fmax(peak, fabs(out[i]));
        }
        for (int i = 0; i < N; i++)
            if (fabsf(out[i]) > 1e-4f)
                end = i + 1;
        char name[8];
        note_name(key, name, sizeof name);
        CHECK(worst < 0.002 * peak && keys_sounding(&k) == 0 &&
              abs(end - (int)((heard + tail) / ratio)) < 40 + (int)(60 / ratio),
              "%s let go with a tail of %d frames plays those frames of the note, %+d "
              "semitones: %.0f ms of sound after the key comes up, within %.4f%% of its peak",
              name, tail, key - ROOT, (end - down) * 1000.0 / rate, 100 * worst / peak);
    }

    /* A note that is playing out keeps the tail it was let go with. */
    keys_init(&k, rate);
    keys_set_tail(&k, 5000);
    memset(out, 0, sizeof out);
    press(&k, s, ls, le, fade, ROOT, ROOT);
    keys_mix(&k, out, held);
    keys_note_off(&k, ROOT);
    keys_set_tail(&k, 100);
    keys_mix(&k, out + held, 3000);
    keys_set_tail(&k, -1);
    keys_mix(&k, out + held + 3000, N - held - 3000);
    CHECK(!memcmp(out + held, src + at, sizeof(float) * 5000) && out[held + 5000] == 0 &&
          keys_sounding(&k) == 0,
          "a note that is playing out keeps the tail it was let go with when the tail is "
          "set anew");

    /* A key pressed again while its note is playing out starts the note
     * afresh, from its attack: what was left of the first gives way to it,
     * dying away in 10 ms, and the key plays the one note, as it did when
     * first pressed. With all of the note for a tail, and with some. */
    static const int again[] = {-1, 6615};
    for (size_t q = 0; q < sizeof again / sizeof *again; q++) {
        enum { INTO = 3000, END = 110 };
        int tail = again[q], second = held + INTO;
        Engine like;
        play_loop(&like, s, ls, le, fade);
        engine_set_end_fade(&like, END);
        root_stream(s, ls, le, fade, ref, held);
        keys_init(&k, rate);
        keys_set_tail(&k, tail);
        int n = k.cut;
        memset(out, 0, sizeof out);
        keys_note_on(&k, &like, ROOT, 1);
        keys_mix(&k, out, held);
        keys_note_off(&k, ROOT);
        keys_mix(&k, out + held, INTO);
        const Voice *old = keys_shown(&k);
        int mid = keys_sounding(&k) == 1 && old && old->out && old->eng.playing;
        keys_note_on(&k, &like, ROOT, 1);
        const Voice *now = keys_newest(&k);
        int struck = now && now != old && now == keys_shown(&k) && now->note == ROOT &&
                     !now->out && now->eng.pos == 0 && now->eng.loop_on &&
                     keys_sounding(&k) == 2 && old->on && !old->held && old->cut_len == n;
        keys_mix(&k, out + second, n);
        int alone = keys_sounding(&k) == 1 && keys_newest(&k) == now;
        keys_mix(&k, out + second + n, held - n);
        keys_note_off(&k, ROOT);
        keys_mix(&k, out + second + held, N - second - held);
        double worst = 0;
        for (int i = 0; i < n; i++) {
            double t = (double)(n - i) / n;
            worst = fmax(worst, fabs(out[second + i] - (ref[i] + t * t * src[at + INTO + i])));
        }
        int played = tail < 0 ? rest : tail;
        CHECK(mid && struck && k.limit == 1 &&
              !memcmp(out, ref, sizeof(float) * (size_t)held) &&
              !memcmp(out + held, src + at, sizeof(float) * INTO),
              "a key pressed again %d frames into its tail of %d strikes its note anew, at "
              "its attack and held in its loop, and the note that was playing out gives way",
              INTO, played);
        CHECK(worst < 1e-6 && alone &&
              !memcmp(out + second + n, ref + n, sizeof(float) * (size_t)(held - n)),
              "what was left of the first dies away under the attack in %d ms, and from "
              "there the key plays the note from its start, sample for sample (within %.1g "
              "while both sound)", (n * 1000 + rate / 2) / rate, worst);
        CHECK(max_step(out, second - 100, second + 2 * n) <= natural,
              "nothing clicks where the note starts again: the largest step is %.4f, in the "
              "note %.4f", max_step(out, second - 100, second + 2 * n), natural);
        CHECK(!memcmp(out + second + held, src + at, sizeof(float) * (size_t)(played - END)) &&
              fabsf(out[second + held + played - 1]) <= fabsf(src[at + played - 1]) / END &&
              out[second + held + played] == 0 && keys_sounding(&k) == 0,
              "let go again, it plays out afresh from where it then is: %d frames of the "
              "recording, and is gone", played);
    }

    /* On other keys as well: what is heard is the first note dying away
     * and the second on its own. */
    for (size_t q = 0; q < sizeof keys / sizeof *keys; q++) {
        int key = keys[q];
        double ratio = note_ratio(key, ROOT);
        int down = (int)((double)(le + len / 2) / ratio), second = down + 2000;
        keys_init(&one, rate);
        memset(ref, 0, sizeof ref);
        press(&one, s, ls, le, fade, key, ROOT);
        keys_mix(&one, ref, down);
        keys_note_off(&one, key);
        keys_mix(&one, ref + down, N - down);
        keys_init(&one, rate);
        memset(solo, 0, sizeof solo);
        press(&one, s, ls, le, fade, key, ROOT);
        keys_mix(&one, solo + second, N - second);
        keys_init(&k, rate);
        memset(out, 0, sizeof out);
        press(&k, s, ls, le, fade, key, ROOT);
        keys_mix(&k, out, down);
        keys_note_off(&k, key);
        keys_mix(&k, out + down, 2000);
        press(&k, s, ls, le, fade, key, ROOT);
        keys_mix(&k, out + second, N - second);
        int n = k.cut;
        double worst = 0, was = 0;
        for (int i = 0; i < n; i++) {
            double t = (double)(n - i) / n;
            worst = fmax(worst, fabs(out[second + i] - (t * t * ref[second + i] + solo[second + i])));
            was = fmax(was, fabs(ref[second + i]));
        }
        char name[8];
        note_name(key, name, sizeof name);
        CHECK(was > 0.05 && worst < 1e-6 && k.limit == 1 && keys_sounding(&k) == 1 &&
              keys_newest(&k) && !memcmp(out, ref, sizeof(float) * (size_t)second) &&
              !memcmp(out + second + n, solo + second + n,
                      sizeof(float) * (size_t)(N - second - n)),
              "%s pressed again while it plays out, %+d semitones from the root, starts "
              "afresh as well: the first note dies away in %d ms and the second is the key "
              "played on its own (within %.1g)", name, key - ROOT, (n * 1000 + rate / 2) / rate,
              worst);
    }

    /* It is the note of that key that gives way, and only one that is
     * playing out: other keys play out under it, a note that is dying away
     * goes on doing so, and no other note has to make room. */
    {
        keys_init(&k, rate);
        for (int i = 0; i < KEYS_VOICES; i++)
            press(&k, s, ls, le, fade, 48 + i, ROOT);
        keys_note_off(&k, 50);
        keys_note_off(&k, 53);
        press(&k, s, ls, le, fade, 50, ROOT);
        int cut = 0, held_n = 0, out_n = 0, wrong = 0;
        for (int i = 0; i < KEYS_SLOTS; i++) {
            const Voice *v = &k.v[i];
            if (!v->on)
                continue;
            if (v->cut_len)
                cut++, wrong += v->note != 50 || v->held;
            else if (v->held)
                held_n++;
            else
                out_n += v->out && v->note == 53;
        }
        CHECK(cut == 1 && !wrong && held_n == KEYS_VOICES - 1 && out_n == 1 &&
              keys_newest(&k)->note == 50 && keys_sounding(&k) == KEYS_VOICES + 1,
              "with %d notes sounding, a key pressed again while it plays out takes the "
              "place of its own note: the other keys go on, held or playing out",
              KEYS_VOICES);

        int cuts[3] = {0, 0, 0};
        for (int way = 0; way < 3; way++) {
            keys_init(&k, rate);
            memset(out, 0, sizeof out);
            if (way == 0)
                keys_set_release(&k, KEYS_FADE, 2000);
            press(&k, s, ls, le, fade, ROOT, ROOT);
            keys_mix(&k, out, held);
            if (way == 2) {
                keys_set_release(&k, KEYS_PLAY_OUT, 2000);
                keys_note_drop(&k, ROOT);
            } else {
                keys_note_off(&k, ROOT);
            }
            if (way == 1)
                keys_set_release(&k, KEYS_FADE, 2000);
            keys_mix(&k, out + held, 500);
            press(&k, s, ls, le, fade, ROOT, ROOT);
            for (int i = 0; i < KEYS_SLOTS; i++)
                cuts[way] += k.v[i].on && k.v[i].cut_len;
            keys_mix(&k, out + held + 500, 1000);
            cuts[way] += keys_sounding(&k) != 2;
            keys_mix(&k, out + held + 1500, 1000);
            cuts[way] += keys_sounding(&k) != 1;
        }
        CHECK(!cuts[0] && !cuts[1] && !cuts[2],
              "a note that is dying away over the fade length, let go on Fade, faded as it "
              "played out or dropped, goes on doing so under its key pressed again");

        /* Struck over and over, faster than a note can give way. */
        keys_init(&k, rate);
        memset(out, 0, sizeof out);
        for (int i = 0; i < 3 * KEYS_SLOTS; i++) {
            press(&k, s, ls, le, fade, ROOT, ROOT);
            keys_mix(&k, out + 3 * i, 3);
            keys_note_off(&k, ROOT);
        }
        press(&k, s, ls, le, fade, ROOT, ROOT);
        int live = 0;
        for (int i = 0; i < KEYS_SLOTS; i++)
            live += k.v[i].on && !k.v[i].cut_len;
        keys_mix(&k, out, k.cut);
        CHECK(live == 1 && keys_sounding(&k) == 1 && keys_newest(&k) &&
              keys_newest(&k)->eng.pos == k.cut,
              "a key struck over and over leaves the one note sounding, the last");
    }

    /* A note that gives way to a newer one dies away in 10 ms rather than
     * being cut off; the first to give way is the one let go longest ago,
     * and with none let go the one pressed longest ago. Told on a quiet
     * copy of the reed, so that seventeen of them stay within full scale. */
    {
        static float quiet[44100];
        Sample z = *s;
        for (int i = 0; i < frames; i++)
            quiet[i] = 0.04f * src[i];
        z.ch[0] = z.mix = quiet;
        enum { T = 30000, M = 34000 };
        static float sum[M];
        keys_init(&k, rate);
        memset(out, 0, sizeof out);
        memset(sum, 0, sizeof sum);
        for (int i = 0; i < KEYS_VOICES; i++)
            press(&k, &z, ls, le, fade, 48 + i, ROOT);
        keys_mix(&k, out, T - 6000);
        keys_note_off(&k, 53);
        keys_mix(&k, out + T - 6000, 3000);
        keys_note_off(&k, 50);
        keys_mix(&k, out + T - 3000, 3000);
        press(&k, &z, ls, le, fade, 70, ROOT);
        int n = k.cut, first = -1, count = 0;
        for (int i = 0; i < KEYS_SLOTS; i++) {
            if (k.v[i].on && k.v[i].cut_len) {
                first = k.v[i].note;
                count++;
            }
        }
        int sounding = keys_sounding(&k);
        keys_mix(&k, out + T, M - T);
        /* Every other note on its own, and the one that gave way. */
        for (int i = 0; i <= KEYS_VOICES; i++) {
            int key = i < KEYS_VOICES ? 48 + i : 70;
            keys_init(&one, rate);
            memset(solo, 0, sizeof solo);
            press(&one, &z, ls, le, fade, key, ROOT);
            int start = key == 70 ? T : 0;
            if (key == 53 || key == 50) {
                int let = key == 53 ? T - 6000 : T - 3000;
                keys_mix(&one, solo, let);
                keys_note_off(&one, key);
                keys_mix(&one, solo + let, M - let);
            } else {
                keys_mix(&one, solo + start, M - start);
            }
            for (int j = 0; j < M; j++) {
                double t = key != 53 || j < T ? 1 : j < T + n ? (double)(T + n - j) / n : 0;
                sum[j] += (float)(t * t * solo[j]);
            }
        }
        double worst = 0, peak = 0;
        for (int j = 0; j < M; j++) {
            worst = fmax(worst, fabs(out[j] - sum[j]));
            peak = fmax(peak, fabs(out[j]));
        }
        CHECK(sounding == KEYS_VOICES + 1 && count == 1 && first == 53 && peak < 1 &&
              worst < 2e-5 && keys_sounding(&k) == KEYS_VOICES,
              "with %d notes sounding a new one has the note let go longest ago give way: it "
              "dies away in %d ms, and the rest go on as they were (within %.1g)", KEYS_VOICES,
              n * 1000 / rate, worst);
        press(&k, &z, ls, le, fade, 71, ROOT);
        press(&k, &z, ls, le, fade, 72, ROOT);
        int second = 0, third = 0;
        for (int i = 0; i < KEYS_SLOTS; i++) {
            second += k.v[i].on && k.v[i].cut_len && k.v[i].note == 50;
            third += k.v[i].on && k.v[i].cut_len && k.v[i].note == 48 && !k.v[i].held;
        }
        CHECK(second == 1 && third == 1 && keys_newest(&k)->note == 72,
              "then the other note that was let go, and then the key pressed longest ago");
        /* Past the spare voices too, the newest notes sound. */
        for (int i = 0; i < 2 * KEYS_SLOTS; i++)
            press(&k, &z, ls, le, fade, 80 + i, ROOT);
        memset(out, 0, sizeof out);
        keys_mix(&k, out, 2 * n);
        int newest = 0;
        for (int i = 0; i < KEYS_SLOTS; i++)
            newest += k.v[i].on && k.v[i].note >= 80 + 2 * KEYS_SLOTS - KEYS_VOICES;
        CHECK(keys_sounding(&k) == KEYS_VOICES && newest == KEYS_VOICES,
              "however many keys are pressed at once, the newest %d sound", KEYS_VOICES);
    }
}

/* Played above the root, what the note holds too high to be played at the
 * output rate is left out, and does not fold down into tones that were never
 * in the note; what it holds below that is played at its level. */
static void test_keys_range(void)
{
    enum { RATE = 22050, FRAMES = 60000, N = 20000 }; /* a whole number of cycles of each tone */
    static float tone[FRAMES], out[N];
    static Keys k;
    static const struct { double f; int up; int kept; } cases[] = {
        {0.10, 12, 1}, {0.30, 12, 0}, {0.20, 7, 1}, {0.40, 7, 0}, {0.03, 36, 1}, {0.10, 36, 0},
        {0.40, -12, 1}, {0.35, -1, 1}, {0.05, 1, 1},
    };
    for (size_t q = 0; q < sizeof cases / sizeof *cases; q++) {
        double f = cases[q].f, ratio = note_ratio(60 + cases[q].up, 60);
        for (int i = 0; i < FRAMES; i++)
            tone[i] = (float)(0.5 * sin(2 * M_PI * f * i));
        Engine like;
        engine_init(&like, tone, NULL, 1, FRAMES, RATE);
        engine_set_loop(&like, 0, FRAMES);
        keys_init(&k, RATE);
        memset(out, 0, sizeof out);
        keys_note_on(&k, &like, 60 + cases[q].up, ratio);
        keys_mix(&k, out, N);
        /* Its level once under way, and how much of that is the tone at the
         * pitch of the key. */
        double sq = 0, re = 0, im = 0;
        int from = N / 4, n = N - from;
        for (int i = from; i < N; i++) {
            sq += (double)out[i] * out[i];
            re += out[i] * cos(2 * M_PI * f * ratio * i);
            im += out[i] * sin(2 * M_PI * f * ratio * i);
        }
        double rms = sqrt(sq / n), amp = 2 * sqrt(re * re + im * im) / n;
        if (cases[q].kept)
            CHECK(fabs(amp / 0.5 - 1) < 0.01 && fabs(rms / (0.5 * M_SQRT1_2) - 1) < 0.01,
                  "a tone at %.2f of the rate played %+d semitones keeps its level: %.4f of it",
                  f, cases[q].up, amp / 0.5);
        else
            CHECK(rms < 0.001 * 0.5, "a tone at %.2f of the rate played %+d semitones would lie "
                  "above half the rate and is left out: %.1f dB", f, cases[q].up,
                  20 * log10(rms / (0.5 * M_SQRT1_2) + 1e-12));
    }

    /* A note in two channels keeps them apart on every key. */
    static float right[FRAMES], both[2 * N];
    for (int i = 0; i < FRAMES; i++) {
        tone[i] = (float)(0.5 * sin(2 * M_PI * 0.01 * i));
        right[i] = (float)(0.25 * sin(2 * M_PI * 0.02 * i));
    }
    for (int up = 0; up <= 7; up += 7) {
        double ratio = note_ratio(60 + up, 60), worst = 0;
        Engine like;
        engine_init(&like, tone, right, 2, FRAMES, RATE);
        engine_set_loop(&like, 0, FRAMES);
        keys_init(&k, RATE);
        memset(both, 0, sizeof both);
        keys_note_on(&k, &like, 60 + up, ratio);
        keys_mix(&k, both, N);
        /* From once the tones are under way: they set in with a corner,
         * which is not a tone. */
        for (int i = up ? 200 : 0; i < N; i++) {
            worst = fmax(worst, fabs(both[2 * i] - 0.5 * sin(2 * M_PI * 0.01 * ratio * i)));
            worst = fmax(worst, fabs(both[2 * i + 1] - 0.25 * sin(2 * M_PI * 0.02 * ratio * i)));
        }
        CHECK(worst < (up ? 1e-4 : 1e-7), "a note in two channels played %+d semitones is each "
              "channel at that speed, within %.6f", up, worst);
    }
}

/* The lowest and highest level of v from `from` to `to`, in dB, taking the
 * level over `period` frames at a time. */
static void level_span(const float *v, int from, int to, int period, double *lo, double *hi)
{
    double acc = 0;
    for (int i = 0; i < period; i++)
        acc += (double)v[from + i] * v[from + i];
    *lo = *hi = 10 * log10(acc / period);
    for (int i = from; i + period < to; i++) {
        acc += (double)v[i + period] * v[i + period] - (double)v[i] * v[i];
        double db = 10 * log10(fmax(acc, 1e-12) / period);
        if (db < *lo) *lo = db;
        if (db > *hi) *hi = db;
    }
}

/* The loop end taken back while a key is held, with the note at every sort
 * of place in the loop: the key goes on sounding, and what it plays is what
 * the engine plays when its loop is cut short at that moment, at the speed
 * of the key. test_shortened_note checks the engine itself: that it comes
 * round into the short loop in step and is from then on the note and its
 * loop. Here every key is held to that, with no gap and no click of its
 * own. */
static void test_keys_shortened(const Sample *s)
{
    enum { ROOT = 55, AFTER = 14000, REF = 46000, OUT = 92000, LEAD = 1000 };
    static float out[OUT], ref[REF];
    static Keys k;
    const float *src = s->ch[0];
    const int rate = s->rate;

    /* The reed in a loop of 80 cycles, cut down to its first 20. */
    int64_t ls = sample_zero_near(s, 11000, 200, 0, s->frames), cut = ls, le;
    for (int i = 0; i < 20; i++)
        cut = sample_zero_step(s, cut, 1, 0, s->frames);
    le = cut;
    for (int i = 0; i < 60; i++)
        le = sample_zero_step(s, le, 1, 0, s->frames);
    int cycle = (int)((cut - ls) / 20);
    double note_lo, note_hi;
    level_span(src, (int)ls - 441 - cycle, (int)le + cycle, cycle, &note_lo, &note_hi);

    static const int fades[] = {441, 0};
    static const int keys[] = {55, 62, 43, 74};
    for (size_t f = 0; f < sizeof fades / sizeof *fades; f++) {
        for (size_t q = 0; q < sizeof keys / sizeof *keys; q++) {
            int key = keys[q], fade = fades[f];
            double ratio = note_ratio(key, ROOT);
            int period = (int)lround(cycle / ratio);
            int cases = 0, room = 0, near = 0, past = 0, fading = 0;
            int dropped = 0, outside = 0, differ = 0, gaps = 0, compared = 0;
            double worst = 0, steepest = 0, dip = 0, bump = 0;
            for (int64_t off = 0; off < le - ls; off += 397, cases++) {
                int m = (int)((double)(le + off) / ratio), n = (int)(AFTER / ratio);
                memset(out, 0, sizeof(float) * (size_t)(m + n));
                keys_init(&k, rate);
                press(&k, s, ls, le, fade, key, ROOT);
                keys_mix(&k, out, m);

                /* Where the key's own engine is when the end is taken back:
                 * above the root it is ahead of what has been heard. */
                const Voice *v = keys_newest(&k);
                int64_t played = key == ROOT ? m : v->got, at = v->eng.pos;
                if (v->eng.xf_len) fading++;
                else if (at + fade <= cut) room++;
                else if (at < cut) near++;
                else past++;
                keys_set_loop(&k, ls, cut);
                keys_mix(&k, out + m, n);

                v = keys_newest(&k);
                dropped += !v || keys_sounding(&k) != 1 || v->note != key;
                outside += !v || !v->eng.playing || v->eng.pos < ls || v->eng.pos >= cut ||
                           v->eng.wrap_at != cut || v->eng.wrap_to != ls;

                /* The engine, with its loop cut short at that same frame.
                 * With no fade it jumps back, in step, and what it plays
                 * has a corner there. */
                Engine e;
                int64_t jumps[64];
                int nj = 0;
                play_loop(&e, s, ls, le, fade);
                for (int64_t i = 0, last = -1; i < REF; i++) {
                    if (i == played)
                        engine_set_loop(&e, ls, cut);
                    int64_t pos = e.pos;
                    engine_render(&e, ref + i, 1);
                    if (fade == 0 && pos != last + 1 && nj < 64)
                        jumps[nj++] = i;
                    last = pos;
                }

                /* A key off the root is compared at every fifth frame, by
                 * the curve that passes all a recording holds; the corners
                 * are left out, where no two curves agree. */
                int from = m - (int)(LEAD / ratio), to = m + n;
                if (key == ROOT) {
                    differ += memcmp(out + from, ref + from, sizeof(float) * (size_t)(to - from)) != 0;
                } else {
                    double far = 0, peak = 0;
                    for (int i = from, j = 0; i < to; i++) {
                        peak = fmax(peak, fabs(out[i]));
                        while (j < nj && jumps[j] + 100 < i * ratio) j++;
                        if (i % 5 || (j < nj && jumps[j] - 100 < i * ratio))
                            continue;
                        far = fmax(far, fabs(out[i] - stream_at(ref, REF, i * ratio)));
                        compared++;
                    }
                    worst = fmax(worst, far / peak);
                }
                steepest = fmax(steepest, max_step(out, from, to) /
                                              (ratio * max_step(ref, (int)(from * ratio),
                                                                (int)(to * ratio))));
                double lo, hi;
                level_span(out, from, to, period, &lo, &hi);
                dip = fmax(dip, note_lo - lo);
                bump = fmax(bump, hi - note_hi);
                gaps += lo < note_lo - 0.5 || hi > note_hi + 0.5;
            }
            char name[8];
            note_name(key, name, sizeof name);
            char close[80];
            if (key == ROOT)
                snprintf(close, sizeof close, "sample for sample (%d times not)", differ);
            else
                snprintf(close, sizeof close, "at the speed of the key, within %.4f%% of its peak",
                         100 * worst);
            CHECK(past >= 10 && room >= 3 && (fade == 0 || near + fading >= 1) && dropped == 0 &&
                  outside == 0 && differ == 0 && worst < 0.0005 && gaps == 0 && steepest < 1.1 &&
                  (key == ROOT || compared > cases * 2000 / ratio),
                  "%s held while the loop end is taken back, with a %.0f ms fade, %d times "
                  "(%d with the note past the new end, %d near it or in a fade, %d short of "
                  "it): the key holds (%d dropped) and is in the short loop (%d not); it "
                  "plays what the engine plays with its loop cut short there, %s; "
                  "no gap (level %.2f dB below and %.2f dB above the note's at most) and no "
                  "click (steepest step %.2f of the engine's at that speed)",
                  name, fade * 1000.0 / rate, cases, past, near + fading, room, dropped, outside,
                  close, fmax(dip, 0), fmax(bump, 0), steepest);
        }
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
        test_match(s);
        test_engine(s);
        test_shortened_loop(s);
        test_shift_loop(s);
        test_loop_fade(s);
        test_fade_level(s);
        test_held_note(s);
        test_glide(s);
        test_nudged_note(s);
        test_pitch(s);
        test_slid_note(s);
        test_shortened_note(s);
        test_end_fade(s);
        test_keys(s);
        test_keys_release(s);
        test_keys_shortened(s);
        test_save(s, argv[1]);
    }
    test_note_names();
    test_keys_range();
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
