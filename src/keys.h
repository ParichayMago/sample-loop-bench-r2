#ifndef KEYS_H
#define KEYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "engine.h"

/* Notes are numbered as in MIDI: 60 is C4, 69 is A4 at 440 Hz. */
#define NOTE_MIN 0
#define NOTE_MAX 127

/* "C4", "F#3", "A-1". */
void note_name(int note, char *buf, size_t n);
/* Reads a note as it is named: a letter, a sharp (#) or a flat (b) if any,
 * and the octave, as in "g3", "F#2" or "Bb4". Without an octave it is the
 * note of that name nearest to `near`. A plain number is taken as the number
 * of the note. False when the text is not a note between NOTE_MIN and
 * NOTE_MAX. */
bool note_parse(const char *text, int near, int *note);
/* The note nearest to a pitch in Hz, or -1 when it is off the scale. */
int note_nearest(double hz);
/* How many times as fast as it was recorded the note is played by the key
 * `note`, when the key `root` plays it as recorded: twice for each octave up,
 * a twelfth of that, evenly, for each key. Exactly 1 on the root key. */
double note_ratio(int note, int root);
bool note_is_black(int note);

/* How far the computer keys reach: three octaves, from `lowest` to
 * NOTE_REACH above it. */
#define NOTE_REACH 36
/* The computer keys that play the notes from `lowest` up, laid out as the
 * keys of a keyboard are: the white keys along the row from Z and then the
 * row from Q, and each black key on the row above, between the two it lies
 * between. For each note, `keys` gets the character of the key that plays
 * it, or 0. The four rows hold three octaves from any note: with `lowest` an
 * octave below the root, a root on a white key is on the comma, the octave
 * above it on T and the one above that on ], and a root on a black key is on
 * K, with 5 and = above it. */
void note_typing(int lowest, char keys[NOTE_MAX + 1]);

#define KEYS_VOICES 16
/* The curve the note is read on between its frames: a sinc of this many
 * zero crossings either side, drawn out for keys above the root so that
 * nothing of the note is played above half the output rate, where it would
 * fold back down as tones that are not in the note. */
#define KEYS_ZC 16
#define KEYS_STRETCH 16 /* as far as it is drawn out: four octaves up */
#define KEYS_HALF (KEYS_ZC * KEYS_STRETCH)
#define KEYS_BUF (8 * KEYS_HALF)

/* One note sounding from a key. It is the note as the engine plays it, the
 * attack and then the loop coming round with its fade, sped up or slowed
 * down as a whole: every key plays what the root key plays, at its own
 * pitch, so a loop that comes round cleanly on the root does so on all of
 * them. */
typedef struct {
    Engine eng;
    bool on;        /* sounding */
    bool held;      /* its key is down; when not, it is dying away */
    int note;
    uint64_t order; /* later notes have higher ones */
    double ratio;   /* frames of the note played per frame of output */

    double at;      /* where in what the engine plays the next output frame is read */
    int64_t got;    /* frames the engine has played so far */
    int have;       /* how many of the last of them are in buf */
    int quiet;      /* frames since the engine fell silent */
    float buf[2][KEYS_BUF];

    int rel_left, rel_len; /* what is left of the dying away, in output frames */
} Voice;

typedef struct {
    Voice v[KEYS_VOICES];
    uint64_t order;
    int channels;
    int release;  /* how long a note takes to die away once its key is let go, in frames */
    float limit;  /* how far the output is turned down to keep it within full scale */
    float recover; /* by how much that comes back with each frame */
    int hold, hold_left; /* frames it waits first, since the output last came near full scale */
} Keys;

void keys_init(Keys *k, int rate);
/* Starts the note from its attack at `ratio` times its speed, with the loop,
 * the fade and the looping of `like`. */
void keys_note_on(Keys *k, const Engine *like, int note, double ratio);
/* Lets go of the notes sounding from that key: they die away. */
void keys_note_off(Keys *k, int note);
void keys_all_off(Keys *k);
/* These pass on to the notes that are sounding what the engine calls of the
 * same name do. */
void keys_set_loop(Keys *k, int64_t loop_start, int64_t loop_end);
void keys_set_loop_on(Keys *k, bool on);
void keys_set_fade(Keys *k, int64_t frames);
/* The note pressed last whose key is still down, or NULL. */
const Voice *keys_newest(const Keys *k);
int keys_sounding(const Keys *k);
/* Adds the notes that are sounding to `frames` interleaved frames in `out`.
 * A note on the root key is added as the engine plays it, sample for
 * sample. When the notes together pass full scale the whole of `out` is
 * turned down by just what keeps it within it, and comes back up by 12 dB a
 * second once it has stayed clear of full scale for a quarter of a second;
 * output that stays within full scale is not touched. */
void keys_mix(Keys *k, float *out, int frames);

#endif
