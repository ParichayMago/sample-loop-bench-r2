#ifndef SAMPLE_H
#define SAMPLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PEAK_LEVELS 4
#define PEAK_FACTOR 16

typedef struct {
    float *mn, *mx;
    int64_t n;
    int64_t block;
} PeakLevel;

typedef struct {
    char *path;
    int rate;
    int channels;        /* channels kept for display and playback: 1 or 2 */
    int file_channels;   /* channels in the file */
    int64_t frames;
    float *ch[2];
    float *mix;          /* mono mix; aliases ch[0] for mono files */
    PeakLevel peaks[2][PEAK_LEVELS];

    uint8_t *raw;        /* original file bytes, kept so saving never re-encodes audio */
    size_t raw_len;

    bool has_loop;       /* loop points found in the file's smpl chunk */
    int64_t loop_start;  /* first frame of the loop */
    int64_t loop_end;    /* one past the last frame of the loop */
    bool has_root;       /* the file's smpl chunk names the key the note was recorded at */
    int root_note;       /* that key, numbered as in MIDI: 60 is C4 */
    bool has_keys;       /* the file's inst chunk names the keys the note is played on */
    int key_low;         /* the lowest of them and the highest, numbered the same way */
    int key_high;
} Sample;

/* Returns NULL and sets *err (malloc'd) on failure. */
Sample *sample_load(const char *path, char **err);
void sample_free(Sample *s);

/* Writes the original audio plus a smpl chunk holding the loop and the root
 * note: the key that plays the note as recorded, numbered as in MIDI. The
 * keys the note is played on, from `key_low` to `key_high`, are written to
 * an inst chunk, along with the root note, when they are fewer than all the
 * keys from 0 to 127 or the file has an inst chunk already. */
bool sample_save(const Sample *s, const char *path, int64_t loop_start,
                 int64_t loop_end, int root_note, int key_low, int key_high, char **err);

/* Min and max of channel c over frames [a, b). False if the range is empty. */
bool sample_peaks(const Sample *s, int c, int64_t a, int64_t b, float *mn, float *mx);

/* Rising zero crossings of the mono mix: frame i where mix[i-1] < 0 <= mix[i].
 * Both return -1 when there is none in range. */
int64_t sample_zero_near(const Sample *s, int64_t pos, int64_t radius, int64_t lo, int64_t hi);
int64_t sample_zero_step(const Sample *s, int64_t pos, int dir, int64_t lo, int64_t hi);

/* How well the end of a loop lines up with its start, from 0 to 1: the `span`
 * frames of the recording that lead up to `loop_end` are compared, sample by
 * sample, with the `span` frames that lead up to `loop_start`. 1 when they are
 * the same wave, so that the loop comes round as if the note had never left;
 * 0 when they have nothing in common or pull against each other. It is one
 * minus the size of their difference next to the size of the two together, so
 * a step in level counts against it as well as a wave out of step. Where the
 * note begins less than `span` frames before the loop start, the frames that
 * are missing are taken from after the two points instead. Returns -1 when
 * the note does not have `span` frames to compare there: a loop that takes up
 * the whole note, or all but a little of it. */
double sample_match(const Sample *s, int64_t loop_start, int64_t loop_end, int64_t span);

/* The pitch of the note in Hz, measured on its sustained part: how often the
 * wave there repeats. 0 when it does not repeat steadily enough to tell, as
 * for noise, or repeats slower than 25 times a second. */
double sample_pitch(const Sample *s);

/* A starting loop inside the sustained part of the note. */
void sample_default_loop(const Sample *s, int64_t *loop_start, int64_t *loop_end);

#endif
