#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include <SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "engine.h"
#include "keys.h"
#include "sample.h"

#define APP_NAME "Sample Loop Bench"

#define RULER_H 24
#define HANDLE_W 44
#define HANDLE_H 18
#define GRAB_TOL 6.0
#define SNAP_PX 12.0
#define SNAP_TICK 14.0
#define MIN_LOOP 2
#define MAX_PX_PER_SAMPLE 32.0
#define SEAM_MIN 16
#define SEAM_MAX 4096
#define FADE_DEFAULT_MS 20.0
#define FADE_MAX_MS 5000.0
#define FADE_BAR 5.0
#define END_DEFAULT_MS 5.0
#define RELEASE_DEFAULT_MS 60.0
#define RELEASE_MIN_MS 1.0
#define RELEASE_MAX_MS 5000.0
#define TAIL_STEP_MS 10.0

#define DRAG_START_PX 4.0
#define NUDGE_READOUT_MS 3000
#define NUDGE_COARSE 10 /* steps an arrow key takes with Shift held */

#define KEYBOARD_H 116       /* the keyboard, with the strip above its keys */
#define KEYS_STRIP 18    /* where the root key is pointed out */
#define KEY_MIN_W 26.0   /* a white key is at least this wide */
#define KEYS_OCTAVES 5   /* as many octaves are shown as there is room for, up to this */
#define ROOT_DEFAULT 60
#define KEY_DIM 0.7      /* how far a white key that does not play is darkened */
/* The computer keys that play, when they have a note: the rows from Z and
 * from Q for the white keys, and the row above each for the black ones. */
#define TYPED_KEYS "zxcvbnm,./asdfghjkl;'qwertyuiop[]1234567890-="
#define TYPED_MAX 24
enum { HELD_MOUSE = 1, HELD_TYPED = 2 };
/* What the note whose playhead is shown is doing: held by its key, or let
 * go and playing out through the rest of the note, or let go and dying away. */
enum { NOTE_HELD, NOTE_OUT, NOTE_DYING };

/* What can be moved: either marker, or the whole loop at the length it has. */
enum { MARK_NONE = -1, MARK_START = 0, MARK_END = 1, MARK_LOOP = 2 };

typedef struct { double r, g, b; } Color;
static const Color C_BG = {0.090, 0.098, 0.118};
static const Color C_RULER = {0.125, 0.137, 0.165};
static const Color C_GRID = {0.200, 0.216, 0.255};
static const Color C_TEXT = {0.640, 0.675, 0.735};
static const Color C_TEXT_HI = {0.880, 0.900, 0.930};
static const Color C_WAVE = {0.330, 0.430, 0.540};
static const Color C_WAVE_LOOP = {0.560, 0.830, 1.000};
static const Color C_START = {0.370, 0.830, 0.550};
static const Color C_END = {1.000, 0.560, 0.370};
static const Color C_PLAY = {1.000, 0.945, 0.660};
static const Color C_FADE = {0.780, 0.600, 1.000};
static const Color C_KEY = {0.840, 0.855, 0.885};
static const Color C_KEY_BLACK = {0.120, 0.130, 0.158};
static const Color C_KEY_INK = {0.130, 0.145, 0.180};
static const Color C_ROOT = {0.560, 0.830, 1.000};
static const Color C_KEY_DIM_BLACK = {0.170, 0.182, 0.212}; /* a black key that does not play */

typedef struct {
    GtkWidget *win, *wave, *overview, *seam;
    GtkWidget *save_btn, *play_btn, *play_img, *play_lbl, *loop_btn, *snap_btn;
    GtkWidget *fade_spin, *fade_note, *end_spin;
    GtkWidget *stepping; /* the box whose - or + is held down, without typing in it */
    GtkWidget *keys_box, *keyboard, *root_spin, *low_spin, *high_spin, *keys_note;
    GtkWidget *release_out, *release_fade, *release_title, *release_spin;
    GtkWidget *zoom_in_btn, *zoom_out_btn, *fit_btn, *zoom_loop_btn;
    GtkWidget *info, *loop_label, *pos_label, *audio_box, *audio_label;

    Sample *smp;
    Engine eng;
    SDL_AudioDeviceID dev;
    const char *audio_note; /* set when the note cannot be heard */

    int64_t loop_s, loop_e; /* loop plays frames [loop_s, loop_e) */
    double fade_ms;         /* loop fade asked for; the loop may allow less */
    double end_ms;          /* end fade: how long the end of the recording takes to fade out */
    int64_t fade_lag;       /* how far the two sides of that fade are out of step, in frames */
    double fade_like;       /* how alike they are once the fade has them in step, 0 to 1 */
    double match;           /* how well the loop end lines up with the start; see match_span */
    gboolean pitch_known;   /* the two ends of the loop are the same wave, so its pitch can be told */
    double pitch_cents;     /* how far the held loop is from the recorded note; above zero is sharp */
    int64_t cursor;         /* where Play starts from */
    gboolean modified;
    gboolean ui_playing;
    int64_t play_pos;  /* playhead as last read from the engine */
    int64_t play_wrap; /* where the pass being played comes round into the loop */
    gboolean play_looping; /* it will: the note is held in its loop */
    int64_t play_end;  /* where the note being played stops, short of the end of the recording */
    int64_t play_end_fade; /* how much of it before there the end fade fades */
    int64_t play_fade; /* length of the fade that pass is in, 0 when it is not fading */
    int64_t play_into; /* the place in the loop that fade is blending into */
    int64_t play_lag;  /* how far the two sides of that fade are out of step */
    double play_like;  /* how alike they are once in step */
    int64_t shown_pos;

    Keys keys;                 /* the notes sounding from the keyboard */
    int root;                  /* the key that plays the note as recorded */
    int low, high;             /* the lowest and highest keys that play; those outside are silent */
    int type_base;             /* the lowest note the computer keys play: octaves from the root */
    char type_key[NOTE_MAX + 1]; /* the computer key that plays each note, or 0 */
    guint8 held[NOTE_MAX + 1]; /* what holds each key down: HELD_MOUSE, HELD_TYPED */
    struct {
        guint code; /* a computer key that is down */
        int note;   /* the key it pressed */
    } typed[TYPED_MAX];
    int typed_n;
    gboolean mouse_down; /* the mouse is pressing keys */
    int mouse_note;      /* the key under it, or -1 */
    int key_note;        /* the key whose note the playhead shows, or -1 */
    int key_phase;       /* what that note is doing: NOTE_HELD, NOTE_OUT, NOTE_DYING */
    gboolean release_fades; /* a note let go dies away, rather than playing out */
    double release_ms;      /* over this long */
    gboolean tail_all;      /* one that plays out plays all the rest of the note */
    double tail_ms;         /* or else this much of it */

    double view_start; /* frame at the left edge of the waveform */
    double spp;        /* frames per pixel */
    gboolean fit_mode;

    int active, hover, drag;
    double drag_off;
    int64_t drag_orig;
    /* A press inside the loop: a click that moves the playhead, unless the
     * pointer goes on to move, which drags the loop. */
    gboolean press_pending;
    double press_x;
    int64_t press_frame;
    int64_t snap_hint; /* crossing the dragged marker snaps to, or -1 */
    guint nudge_timer; /* runs while the readout stays up after an arrow key */
    double pointer_x;
    gboolean shift;
    gboolean panning;

    cairo_surface_t *wave_mask, *ov_mask;
    int mask_w, mask_h, ov_w, ov_h;
    double mask_start, mask_spp;

    guint tick_id;
    int seam_half;
    const char *state_file;
} App;

/* ---------- small helpers ---------- */

static void set_color(cairo_t *cr, Color c, double a)
{
    cairo_set_source_rgba(cr, c.r, c.g, c.b, a);
}

static double s2x(const App *a, double s) { return (s - a->view_start) / a->spp; }
static double x2s(const App *a, double x) { return a->view_start + x * a->spp; }
static int wave_w(const App *a) { return MAX(gtk_widget_get_allocated_width(a->wave), 1); }
static int wave_h(const App *a) { return MAX(gtk_widget_get_allocated_height(a->wave), 1); }

static PangoLayout *text_layout(GtkWidget *w, const char *str, double scale, gboolean bold)
{
    PangoLayout *l = gtk_widget_create_pango_layout(w, str);
    PangoFontDescription *fd = pango_font_description_copy(
        pango_context_get_font_description(gtk_widget_get_pango_context(w)));
    int size = pango_font_description_get_size(fd);
    if (size > 0) {
        if (pango_font_description_get_size_is_absolute(fd))
            pango_font_description_set_absolute_size(fd, size * scale);
        else
            pango_font_description_set_size(fd, (int)(size * scale));
    }
    if (bold)
        pango_font_description_set_weight(fd, PANGO_WEIGHT_BOLD);
    pango_layout_set_font_description(l, fd);
    pango_font_description_free(fd);
    return l;
}

static void draw_text(GtkWidget *w, cairo_t *cr, const char *str, double x, double y,
                      double ax, double ay, double scale, gboolean bold)
{
    PangoLayout *l = text_layout(w, str, scale, bold);
    int tw, th;
    pango_layout_get_pixel_size(l, &tw, &th);
    cairo_move_to(cr, floor(x - ax * tw), floor(y - ay * th));
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static double text_width(GtkWidget *w, const char *str, double scale, gboolean bold)
{
    PangoLayout *l = text_layout(w, str, scale, bold);
    int tw, th;
    pango_layout_get_pixel_size(l, &tw, &th);
    g_object_unref(l);
    return tw;
}

static void group_digits(char *out, size_t n, int64_t v)
{
    char raw[32];
    g_snprintf(raw, sizeof raw, "%" G_GINT64_FORMAT, v);
    size_t len = strlen(raw), o = 0;
    for (size_t i = 0; i < len && o + 2 < n; i++) {
        if (i && (len - i) % 3 == 0)
            out[o++] = ',';
        out[o++] = raw[i];
    }
    out[o] = 0;
}

static void queue_all(App *a)
{
    gtk_widget_queue_draw(a->wave);
    gtk_widget_queue_draw(a->overview);
    gtk_widget_queue_draw(a->seam);
}

static void scroll_deltas(GdkEventScroll *ev, double *dx, double *dy)
{
    *dx = *dy = 0;
    switch (ev->direction) {
    case GDK_SCROLL_UP: *dy = -1; break;
    case GDK_SCROLL_DOWN: *dy = 1; break;
    case GDK_SCROLL_LEFT: *dx = -1; break;
    case GDK_SCROLL_RIGHT: *dx = 1; break;
    case GDK_SCROLL_SMOOTH: gdk_event_get_scroll_deltas((GdkEvent *)ev, dx, dy); break;
    }
}

/* The loop fade in frames: as asked for, and as the loop allows. */
static int64_t fade_want(const App *a)
{
    return (int64_t)llround(a->fade_ms * a->smp->rate / 1000.0);
}

static int64_t fade_frames(const App *a)
{
    return engine_fade_len(fade_want(a), a->loop_s, a->loop_e);
}

/* The end fade in frames. */
static int64_t end_want(const App *a)
{
    return (int64_t)llround(a->end_ms * a->smp->rate / 1000.0);
}

/* Reads where the pass being played is; call with the audio locked. */
/* The stretch the match figure is taken over: what leads up to the loop end
 * against what leads up to the loop start, for as long as the fade blends the
 * two, and for 10 ms when the fade is shorter than that or off. */
static int64_t match_span(const App *a)
{
    return MAX(MAX(fade_frames(a), a->smp->rate / 100), 1);
}

/* The figure as shown. It is cut off rather than rounded, so that 100% is
 * shown only for a loop end that is the same as the start all the way. */
static void match_text(const App *a, char *buf, size_t n)
{
    if (a->match < 0)
        g_strlcpy(buf, "Match \u2014", n);
    else if (a->match >= 1)
        g_strlcpy(buf, "Match 100%", n);
    else
        g_snprintf(buf, n, "Match %.1f%%", floor(a->match * 1000) / 10);
}

/* How far the pitch of the held loop is from that of the note as recorded,
 * and which way, as shown. Under a twentieth of a cent it is in tune: the
 * figure would read 0.0. */
static void pitch_text(const App *a, char *buf, size_t n)
{
    double off = fabs(a->pitch_cents);
    if (!a->pitch_known)
        g_strlcpy(buf, "Pitch \u2014", n);
    else if (off < 0.05)
        g_strlcpy(buf, "Pitch in tune", n);
    else
        g_snprintf(buf, n, "Pitch %.*f cents %s", off < 99.95 ? 1 : 0, off,
                   a->pitch_cents > 0 ? "sharp" : "flat");
}

/* The note whose playhead is shown: the one from the key pressed last that
 * is still down; when no key is, the one let go last that is still playing
 * out or dying away; and when there is none, the one Play plays. */
static const Engine *shown_engine(const App *a)
{
    const Voice *v = keys_shown(&a->keys);
    return v ? &v->eng : &a->eng;
}

static int voice_phase(const Voice *v)
{
    return v->held ? NOTE_HELD : v->rel_len ? NOTE_DYING : NOTE_OUT;
}

/* How long a note let go takes to die away, when it does, in frames. */
static int release_frames(const App *a)
{
    return (int)llround(a->release_ms * a->smp->rate / 1000.0);
}

/* The longest tail the box holds, which stands for all of the note: the
 * length of the note, rounded up to a step of the box. */
static double tail_max_ms(const App *a)
{
    double ms = a->smp ? a->smp->frames * 1000.0 / a->smp->rate : 60000;
    return MAX(ceil(ms / TAIL_STEP_MS), 1) * TAIL_STEP_MS;
}

/* How much of the note a note let go to play out plays, in frames; below 0
 * for all of it. */
static int64_t tail_frames(const App *a)
{
    return a->tail_all ? -1 : (int64_t)llround(a->tail_ms * a->smp->rate / 1000.0);
}

/* TRUE while there is a playhead to show: Play is on, or a key is down, or
 * the note of a key that was let go is still sounding. */
static gboolean head_moving(const App *a)
{
    return a->ui_playing || a->key_note >= 0;
}

static void read_pass(App *a)
{
    const Engine *e = shown_engine(a);
    gboolean fading = e->playing && e->xf_len && !e->xf_dying;
    a->play_wrap = e->wrap_at;
    a->play_looping = e->loop_on;
    a->play_end = e->playing ? e->end_at : e->frames;
    a->play_end_fade = e->end_on ? e->end_span - 1 : MIN(e->end_fade, e->end_at - e->pos);
    a->play_fade = fading ? e->xf_len : 0;
    a->play_into = fading ? e->xf_pos + e->xf_len - e->xf_k : 0;
    a->play_lag = fading ? e->xf_lag : 0;
    a->play_like = e->xf_like;
}

/* ---------- audio ---------- */

static void audio_cb(void *ud, Uint8 *stream, int len)
{
    App *a = ud;
    int frames = len / (int)(sizeof(float) * a->eng.channels);
    engine_render(&a->eng, (float *)stream, frames);
    keys_mix(&a->keys, (float *)stream, frames);
}

static void audio_lock(App *a) { if (a->dev) SDL_LockAudioDevice(a->dev); }
static void audio_unlock(App *a) { if (a->dev) SDL_UnlockAudioDevice(a->dev); }

static void audio_close(App *a)
{
    if (a->dev)
        SDL_CloseAudioDevice(a->dev);
    a->dev = 0;
}

static void audio_open(App *a)
{
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = a->smp->rate;
    want.format = AUDIO_F32SYS;
    want.channels = (Uint8)a->smp->channels;
    want.samples = 256;
    while (want.samples < 2048 && want.samples * 64 < a->smp->rate)
        want.samples *= 2;
    want.callback = audio_cb;
    want.userdata = a;

    a->audio_note = NULL;
    if (SDL_GetCurrentAudioDriver())
        a->dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!a->dev) {
        /* No sound output: run on a silent device so the loop and the
         * playhead still move. */
        SDL_AudioQuit();
        if (SDL_AudioInit("dummy") == 0)
            a->dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    }
    if (!a->dev)
        a->audio_note = "Playback is unavailable: no audio output could be opened";
    else if (!g_strcmp0(SDL_GetCurrentAudioDriver(), "dummy"))
        a->audio_note = "No audio device found, playing silently";
    if (a->dev)
        SDL_PauseAudioDevice(a->dev, 0);
}

/* ---------- view ---------- */

static void view_clamp(App *a)
{
    if (!a->smp)
        return;
    int W = wave_w(a);
    double max_spp = (double)a->smp->frames / W;
    if (a->fit_mode)
        a->spp = max_spp;
    if (a->spp < 1.0 / MAX_PX_PER_SAMPLE) a->spp = 1.0 / MAX_PX_PER_SAMPLE;
    if (a->spp > max_spp) a->spp = max_spp;
    double max_start = (double)a->smp->frames - W * a->spp;
    if (a->view_start > max_start) a->view_start = max_start;
    if (a->view_start < 0) a->view_start = 0;
}

static void view_changed(App *a)
{
    view_clamp(a);
    gtk_widget_queue_draw(a->wave);
    gtk_widget_queue_draw(a->overview);
}

static void view_fit(App *a)
{
    a->fit_mode = TRUE;
    a->view_start = 0;
    view_changed(a);
}

static void view_zoom_at(App *a, double x, double factor)
{
    if (!a->smp)
        return;
    double anchor = x2s(a, x);
    a->fit_mode = FALSE;
    a->spp *= factor;
    view_clamp(a);
    a->view_start = anchor - x * a->spp;
    view_changed(a);
}

static void view_pan(App *a, double frames)
{
    if (!a->smp)
        return;
    a->fit_mode = FALSE;
    a->view_start += frames;
    view_changed(a);
}

static void view_zoom_loop(App *a)
{
    if (!a->smp)
        return;
    double len = (double)(a->loop_e - a->loop_s);
    a->fit_mode = FALSE;
    a->spp = len * 1.3 / wave_w(a);
    a->view_start = (double)a->loop_s - len * 0.15;
    view_changed(a);
}

/* ---------- state shown outside the canvases ---------- */

static void update_title(App *a)
{
    if (!a->smp) {
        gtk_window_set_title(GTK_WINDOW(a->win), APP_NAME);
        return;
    }
    char *base = g_path_get_basename(a->smp->path);
    char *title = g_strdup_printf("%s%s \u2014 " APP_NAME, a->modified ? "*" : "", base);
    gtk_window_set_title(GTK_WINDOW(a->win), title);
    g_free(title);
    g_free(base);
}

static void update_loop_label(App *a)
{
    if (!a->smp) {
        gtk_label_set_text(GTK_LABEL(a->loop_label), "");
        return;
    }
    char s[32], e[32], n[32];
    double rate = a->smp->rate;
    group_digits(s, sizeof s, a->loop_s);
    group_digits(e, sizeof e, a->loop_e);
    group_digits(n, sizeof n, a->loop_e - a->loop_s);
    char *m = g_strdup_printf(
        "<span font_features='tnum=1'>"
        "<span foreground='#5fd48c'><b>Loop start</b></span>  %s  <span alpha='65%%'>%.4f s</span>"
        "        <span foreground='#ff8f5e'><b>Loop end</b></span>  %s  <span alpha='65%%'>%.4f s</span>"
        "        <b>Length</b>  %s samples  <span alpha='65%%'>%.2f ms</span></span>",
        s, a->loop_s / rate, e, a->loop_e / rate, n, (a->loop_e - a->loop_s) * 1000.0 / rate);
    gtk_label_set_markup(GTK_LABEL(a->loop_label), m);
    g_free(m);

    /* Beside the fade box: the longest fade the loop allows, when that is
     * less than was asked for; how far the fade glides, when the end of the
     * loop is out of step with the start; and how far the middle of the fade
     * is raised to hold the level, when the two sides are still not alike. */
    int64_t fade = fade_frames(a);
    a->fade_lag = fade ? engine_fade_lag(&a->eng, a->loop_e, a->loop_s, fade) : 0;
    a->fade_like = fade ? engine_fade_like_at(&a->eng, a->loop_e, a->loop_s, fade, a->fade_lag) : 1;
    a->match = sample_match(a->smp, a->loop_s, a->loop_e, match_span(a));
    a->pitch_known = engine_loop_cents(&a->eng, a->loop_s, a->loop_e, &a->pitch_cents);
    float go, gi;
    engine_fade_gains(a->fade_like, 0.5, &go, &gi);
    double lift = 20 * log10(go + gi);
    gboolean limited = fade < fade_want(a), glides = a->fade_lag != 0, lifted = lift >= 0.05;
    gint64 off = llabs(a->fade_lag);
    const char *unit = off == 1 ? "sample" : "samples";
    char max_ms[32] = "", glide[40] = "", lift_db[32] = "";
    if (limited)
        g_snprintf(max_ms, sizeof max_ms, "max %.1f ms", fade * 1000.0 / rate);
    if (glides)
        g_snprintf(glide, sizeof glide, "glide %" G_GINT64_FORMAT " %s", off, unit);
    if (lifted)
        g_snprintf(lift_db, sizeof lift_db, "lift +%.1f dB", lift);
    /* Two lines fit in the row. */
    m = g_strconcat(max_ms, limited && (glides || lifted) ? "\n" : "", glide,
                    glides && lifted ? (limited ? "  \u00b7  " : "\n") : "", lift_db, NULL);
    gtk_label_set_text(GTK_LABEL(a->fade_note), m);
    g_free(m);
    char *glide_tip = !glides ? g_strdup("") : g_strdup_printf(
        "The end of the loop is %" G_GINT64_FORMAT " %s out of step with the sound before the "
        "loop start. Rather than let the two cancel where they overlap, the fade plays the "
        "note a little %s for its length, so that it comes round in step: a bend in pitch, "
        "which grows with this figure. Moving the loop end %" G_GINT64_FORMAT " %s %s, or the "
        "loop start as far %s, brings it to 0.",
        off, unit, a->fade_lag > 0 ? "slower" : "faster", off, unit,
        a->fade_lag > 0 ? "earlier" : "later", a->fade_lag > 0 ? "later" : "earlier");
    m = g_strconcat(
        !limited ? ""
        : a->loop_e - a->loop_s <= a->loop_s
            ? "The fade can be no longer than the loop."
            : "The fade can be no longer than the part of the note before the loop start, "
              "which is what fades in.",
        limited && (glides || lifted) ? "\n" : "",
        glide_tip,
        glides && lifted ? "\n" : "",
        !lifted ? ""
        : glides ? "Even so the two are not the same wave, and partly cancel. Both are raised "
                   "by up to this much in the middle of the fade to keep the level of the note "
                   "from dipping."
                 : "The end of the loop and the sound before the loop start are not alike, so "
                   "they partly cancel where they overlap. Both are raised by up to this much in "
                   "the middle of the fade to keep the level of the note from dipping.",
        NULL);
    gtk_widget_set_tooltip_text(a->fade_note, *m ? m : NULL);
    g_free(m);
    g_free(glide_tip);
}

static void update_pos_label(App *a, int64_t pos)
{
    if (!a->smp) {
        gtk_label_set_text(GTK_LABEL(a->pos_label), "");
        return;
    }
    char what[24] = "Stopped";
    if (a->key_note >= 0) {
        char name[8];
        note_name(a->key_note, name, sizeof name);
        g_snprintf(what, sizeof what, "%s %s",
                   a->key_phase == NOTE_HELD ? "Playing"
                   : a->key_phase == NOTE_OUT ? "Playing out" : "Fading", name);
    } else if (a->ui_playing) {
        g_strlcpy(what, "Playing", sizeof what);
    }
    char *m = g_markup_printf_escaped(
        "<span font_features='tnum=1'><b>%s</b>  %.3f s</span>", what,
        pos / (double)a->smp->rate);
    gtk_label_set_markup(GTK_LABEL(a->pos_label), m);
    g_free(m);
    a->shown_pos = pos;
}

static void update_sensitivity(App *a)
{
    gboolean on = a->smp != NULL;
    GtkWidget *ws[] = {a->save_btn, a->play_btn, a->loop_btn, a->snap_btn, a->zoom_in_btn,
                       a->zoom_out_btn, a->fit_btn, a->zoom_loop_btn};
    for (size_t i = 0; i < G_N_ELEMENTS(ws); i++)
        gtk_widget_set_sensitive(ws[i], on);
    gtk_widget_set_visible(a->overview, on);
    gtk_widget_set_visible(a->info, on);
    gtk_widget_set_visible(a->seam, on);
    gtk_widget_set_visible(a->keys_box, on);
}

static void sync_play_ui(App *a, gboolean playing)
{
    a->ui_playing = playing;
    gtk_image_set_from_icon_name(GTK_IMAGE(a->play_img),
                                 playing ? "media-playback-stop-symbolic"
                                         : "media-playback-start-symbolic",
                                 GTK_ICON_SIZE_BUTTON);
    gtk_label_set_text(GTK_LABEL(a->play_lbl), playing ? "Stop" : "Play");
}

/* ---------- loop editing ---------- */

static void set_loop(App *a, int64_t s, int64_t e, gboolean by_user)
{
    if (s == a->loop_s && e == a->loop_e)
        return;
    a->loop_s = s;
    a->loop_e = e;
    audio_lock(a);
    engine_set_loop(&a->eng, s, e);
    keys_set_loop(&a->keys, s, e);
    read_pass(a);
    audio_unlock(a);
    if (by_user && !a->modified) {
        a->modified = TRUE;
        update_title(a);
    }
    update_loop_label(a);
    queue_all(a);
}

static gboolean snap_on(App *a)
{
    return gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->snap_btn));
}

/* Where the thing being moved is: the whole loop is placed by its start. */
static int64_t mark_pos(const App *a, int which)
{
    return which == MARK_END ? a->loop_e : a->loop_s;
}

static Color mark_color(int which)
{
    return which == MARK_START ? C_START : which == MARK_END ? C_END : C_WAVE_LOOP;
}

static void marker_range(App *a, int which, int64_t *lo, int64_t *hi)
{
    if (which == MARK_START) {
        *lo = 0;
        *hi = a->loop_e - MIN_LOOP;
    } else if (which == MARK_END) {
        *lo = a->loop_s + MIN_LOOP;
        *hi = a->smp->frames;
    } else {
        /* The whole loop stops at either end of the note; it is not squeezed. */
        *lo = 0;
        *hi = a->smp->frames - (a->loop_e - a->loop_s);
    }
}

static void move_marker(App *a, int which, int64_t pos, gboolean allow_snap)
{
    int64_t lo, hi;
    marker_range(a, which, &lo, &hi);
    pos = CLAMP(pos, lo, hi);
    if (allow_snap && snap_on(a)) {
        /* Pull towards a crossing only when one is close on screen, so that
         * zoomed in far the marker still follows the pointer between them. */
        int64_t z = sample_zero_near(a->smp, pos, (int64_t)(SNAP_PX * a->spp), lo, hi);
        if (z >= 0)
            pos = z;
    }
    if (which == MARK_START)
        set_loop(a, pos, a->loop_e, TRUE);
    else if (which == MARK_END)
        set_loop(a, a->loop_s, pos, TRUE);
    else
        set_loop(a, pos, pos + (a->loop_e - a->loop_s), TRUE);
}

/* An arrow key has no pointer to hold the readout up, so it stays beside what
 * the key moved for a moment after the last press. */
static gboolean nudge_readout_over(gpointer ud)
{
    App *a = ud;
    a->nudge_timer = 0;
    gtk_widget_queue_draw(a->wave);
    return G_SOURCE_REMOVE;
}

static void hide_nudge_readout(App *a)
{
    if (!a->nudge_timer)
        return;
    g_source_remove(a->nudge_timer);
    a->nudge_timer = 0;
    gtk_widget_queue_draw(a->wave);
}

/* Moves what the arrow keys move by `steps` samples, or as many zero
 * crossings on. The keys place a marker on any sample, whether or not a drag
 * would snap: one sample is the finest a loop point can be set. */
static void nudge_marker(App *a, int dir, int steps, gboolean crossings)
{
    if (a->nudge_timer)
        g_source_remove(a->nudge_timer);
    a->nudge_timer = g_timeout_add(NUDGE_READOUT_MS, nudge_readout_over, a);
    gtk_widget_queue_draw(a->wave);

    int64_t lo, hi;
    marker_range(a, a->active, &lo, &hi);
    int64_t pos = mark_pos(a, a->active);
    for (int i = 0; i < steps; i++) {
        int64_t next = crossings ? sample_zero_step(a->smp, pos, dir, lo, hi) : pos + dir;
        if (next < lo || next > hi)
            break;
        pos = next;
    }
    move_marker(a, a->active, pos, FALSE);
}

static int64_t drag_target(App *a)
{
    return (int64_t)llround(x2s(a, a->pointer_x - a->drag_off));
}

/* Finds the crossing nearest to where the marker is being dragged, which is
 * where it lands once the pointer comes within snapping distance. */
static void update_snap_hint(App *a)
{
    int64_t hint = -1;
    if (a->drag != MARK_NONE && !a->shift && snap_on(a)) {
        int64_t lo, hi;
        marker_range(a, a->drag, &lo, &hi);
        double reach = MIN(wave_w(a) * a->spp, a->smp->rate / 10.0);
        reach = MAX(reach, SNAP_PX * a->spp);
        hint = sample_zero_near(a->smp, CLAMP(drag_target(a), lo, hi), (int64_t)reach, lo, hi);
    }
    if (hint != a->snap_hint) {
        a->snap_hint = hint;
        gtk_widget_queue_draw(a->wave);
    }
}

static void drag_update(App *a)
{
    move_marker(a, a->drag, drag_target(a), !a->shift);
    update_snap_hint(a);
}

/* ---------- transport ---------- */

static gboolean on_tick(GtkWidget *w, GdkFrameClock *clock, gpointer ud);

static void ensure_tick(App *a)
{
    if (!a->tick_id)
        a->tick_id = gtk_widget_add_tick_callback(a->wave, on_tick, a, NULL);
}

static void set_playing(App *a, gboolean on)
{
    if (!a->smp)
        return;
    audio_lock(a);
    if (on)
        engine_play(&a->eng, a->cursor);
    else
        engine_stop(&a->eng);
    audio_unlock(a);
    sync_play_ui(a, on);
    if (a->key_note < 0) { /* or the playhead is with the note of a key */
        a->play_pos = a->cursor;
        a->play_wrap = a->loop_e;
        a->play_looping = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->loop_btn));
        a->play_end = a->smp->frames;
        a->play_fade = 0;
        update_pos_label(a, a->cursor);
    }
    ensure_tick(a);
    queue_all(a);
}

static void set_cursor_pos(App *a, int64_t pos)
{
    a->cursor = CLAMP(pos, 0, a->smp->frames - 1);
    audio_lock(a);
    engine_seek(&a->eng, a->cursor);
    audio_unlock(a);
    if (a->key_note < 0) {
        a->play_pos = a->cursor;
        a->play_wrap = a->loop_e;
        a->play_looping = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->loop_btn));
        a->play_end = a->smp->frames;
        a->play_fade = 0;
    }
    if (!head_moving(a))
        update_pos_label(a, a->cursor);
    queue_all(a);
}

static gboolean on_tick(GtkWidget *w, GdkFrameClock *clock, gpointer ud)
{
    App *a = ud;
    if (!a->smp) {
        a->tick_id = 0;
        return G_SOURCE_REMOVE;
    }

    audio_lock(a);
    gboolean playing = a->eng.playing;
    const Voice *key = keys_shown(&a->keys);
    int note = key ? key->note : -1, phase = key ? voice_phase(key) : NOTE_HELD;
    int64_t pos = shown_engine(a)->pos;
    read_pass(a);
    audio_unlock(a);
    a->play_pos = pos;
    gboolean moving = playing || note >= 0;

    if (a->drag != MARK_NONE) {
        /* Scroll the view when a marker is dragged against its edge. */
        double edge = 28, W = wave_w(a), v = 0;
        if (a->pointer_x < edge)
            v = a->pointer_x - edge;
        else if (a->pointer_x > W - edge)
            v = a->pointer_x - (W - edge);
        if (v != 0) {
            double before = a->view_start;
            a->fit_mode = FALSE;
            a->view_start += CLAMP(v, -80, 80) * 0.3 * a->spp;
            view_clamp(a);
            if (a->view_start != before) {
                drag_update(a);
                view_changed(a);
            }
        }
    }

    if (playing != a->ui_playing || note != a->key_note || phase != a->key_phase) {
        sync_play_ui(a, playing);
        a->key_note = note;
        a->key_phase = phase;
        update_pos_label(a, moving ? pos : a->cursor);
        queue_all(a);
    }
    if (moving) {
        if (llabs(pos - a->shown_pos) >= a->smp->rate / 20)
            update_pos_label(a, pos);
        gtk_widget_queue_draw(a->wave);
        gtk_widget_queue_draw(a->overview);
    }

    if (!moving && a->drag == MARK_NONE) {
        a->tick_id = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

/* ---------- waveform rendering ---------- */

/* Draws frames as an opaque shape; the caller colours it through a mask. */
static void render_lane(cairo_t *cr, const Sample *s, int c0, int nc, const float *line,
                        double view_start, double spp, int W, double top, double h)
{
    double mid = top + h / 2, amp = MAX(h / 2 - 5, 1);

    if (spp >= 1.0) {
        for (int x = 0; x < W; x++) {
            int64_t f0 = (int64_t)floor(view_start + x * spp) - 1;
            int64_t f1 = (int64_t)floor(view_start + (x + 1) * spp);
            if (f1 <= f0 + 1)
                f1 = f0 + 2;
            float mn = 0, mx = 0;
            gboolean any = FALSE;
            for (int c = c0; c < c0 + nc; c++) {
                float lo, hi;
                if (!sample_peaks(s, c, f0, f1, &lo, &hi))
                    continue;
                mn = any ? MIN(mn, lo) : lo;
                mx = any ? MAX(mx, hi) : hi;
                any = TRUE;
            }
            if (!any)
                continue;
            double y0 = mid - mx * amp, y1 = mid - mn * amp;
            if (y1 - y0 < 1.0) {
                y0 = (y0 + y1) / 2 - 0.5;
                y1 = y0 + 1.0;
            }
            cairo_rectangle(cr, x, y0, 1, y1 - y0);
        }
        cairo_fill(cr);
        return;
    }

    int64_t f0 = (int64_t)floor(view_start) - 1, f1 = (int64_t)ceil(view_start + W * spp) + 1;
    f0 = MAX(f0, 0);
    f1 = MIN(f1, s->frames - 1);
    for (int64_t f = f0; f <= f1; f++)
        cairo_line_to(cr, (f - view_start) / spp, mid - line[f] * amp);
    cairo_set_line_width(cr, 1.5);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);
    if (1.0 / spp >= 6.0) {
        for (int64_t f = f0; f <= f1; f++) {
            double x = (f - view_start) / spp, y = mid - line[f] * amp;
            cairo_new_sub_path(cr);
            cairo_arc(cr, x, y, 2.2, 0, 2 * G_PI);
        }
        cairo_fill(cr);
    }
}

static cairo_surface_t *new_mask(cairo_t *like, int w, int h)
{
    return cairo_surface_create_similar(cairo_get_target(like), CAIRO_CONTENT_ALPHA, w, h);
}

static void ensure_wave_mask(App *a, cairo_t *like, int W, int H)
{
    if (a->wave_mask && a->mask_w == W && a->mask_h == H && a->mask_start == a->view_start &&
        a->mask_spp == a->spp)
        return;
    if (a->wave_mask)
        cairo_surface_destroy(a->wave_mask);
    a->wave_mask = new_mask(like, W, H);
    a->mask_w = W;
    a->mask_h = H;
    a->mask_start = a->view_start;
    a->mask_spp = a->spp;

    cairo_t *m = cairo_create(a->wave_mask);
    cairo_set_source_rgba(m, 0, 0, 0, 1);
    double lane_h = (double)H / a->smp->channels;
    for (int c = 0; c < a->smp->channels; c++)
        render_lane(m, a->smp, c, 1, a->smp->ch[c], a->view_start, a->spp, W, c * lane_h, lane_h);
    cairo_destroy(m);
}

static void ensure_ov_mask(App *a, cairo_t *like, int W, int H)
{
    if (a->ov_mask && a->ov_w == W && a->ov_h == H)
        return;
    if (a->ov_mask)
        cairo_surface_destroy(a->ov_mask);
    a->ov_mask = new_mask(like, W, H);
    a->ov_w = W;
    a->ov_h = H;
    cairo_t *m = cairo_create(a->ov_mask);
    cairo_set_source_rgba(m, 0, 0, 0, 1);
    render_lane(m, a->smp, 0, a->smp->channels, a->smp->mix, 0, (double)a->smp->frames / W, W, 0, H);
    cairo_destroy(m);
}

static void drop_masks(App *a)
{
    if (a->wave_mask)
        cairo_surface_destroy(a->wave_mask);
    if (a->ov_mask)
        cairo_surface_destroy(a->ov_mask);
    a->wave_mask = a->ov_mask = NULL;
}

/* Paints a mask in one colour inside the loop and another outside it. */
static void paint_mask(cairo_t *cr, cairo_surface_t *mask, double y, double w, double h,
                       double xs, double xe)
{
    xs = CLAMP(xs, 0, w);
    xe = CLAMP(xe, 0, w);
    cairo_save(cr);
    cairo_rectangle(cr, 0, y, xs, h);
    cairo_rectangle(cr, xe, y, w - xe, h);
    cairo_clip(cr);
    set_color(cr, C_WAVE, 1);
    cairo_mask_surface(cr, mask, 0, y);
    cairo_restore(cr);

    cairo_save(cr);
    cairo_rectangle(cr, xs, y, xe - xs, h);
    cairo_clip(cr);
    set_color(cr, C_WAVE_LOOP, 1);
    cairo_mask_surface(cr, mask, 0, y);
    cairo_restore(cr);
}

static void draw_ruler(App *a, cairo_t *cr, int W)
{
    set_color(cr, C_RULER, 1);
    cairo_rectangle(cr, 0, 0, W, RULER_H);
    cairo_fill(cr);

    double rate = a->smp->rate;
    double raw = 90.0 * a->spp / rate;
    double p = pow(10, floor(log10(raw)));
    double mult = raw / p <= 1 ? 1 : raw / p <= 2 ? 2 : raw / p <= 5 ? 5 : 10;
    double step = mult * p;
    int minor = mult == 2 ? 4 : 5;
    int decimals = CLAMP((int)ceil(-log10(step) - 1e-9), 0, 7);
    double sub = step / minor;

    int64_t k0 = (int64_t)floor(a->view_start / rate / sub);
    int64_t k1 = (int64_t)ceil(x2s(a, W) / rate / sub);
    cairo_set_line_width(cr, 1);
    for (int64_t k = k0; k <= k1; k++) {
        double x = floor(s2x(a, k * sub * rate)) + 0.5;
        gboolean major = k % minor == 0;
        set_color(cr, C_TEXT, major ? 0.8 : 0.35);
        cairo_move_to(cr, x, major ? RULER_H - 9 : RULER_H - 4);
        cairo_line_to(cr, x, RULER_H);
        cairo_stroke(cr);
        if (major) {
            char buf[40];
            g_snprintf(buf, sizeof buf, "%.*f s", decimals, k * sub);
            set_color(cr, C_TEXT, 1);
            draw_text(a->wave, cr, buf, x + 4, 2, 0, 0, 0.82, FALSE);
        }
    }
}

static void flag_rect(const App *a, int which, int W, int H, double *rx, double *ry)
{
    double x = floor(s2x(a, mark_pos(a, which)));
    if (which != MARK_END) {
        *rx = x + HANDLE_W > W ? x - HANDLE_W : x;
        *ry = RULER_H;
    } else {
        *rx = x - HANDLE_W < 0 ? x : x - HANDLE_W;
        *ry = H - HANDLE_H;
    }
}

static void draw_marker(App *a, cairo_t *cr, int which, int W, int H)
{
    Color c = which == MARK_START ? C_START : C_END;
    double x = floor(s2x(a, which == MARK_START ? a->loop_s : a->loop_e)) + 0.5;
    gboolean hot = a->hover == which || a->drag == which || a->drag == MARK_LOOP;
    if (x < -HANDLE_W - 2 || x > W + HANDLE_W + 2)
        return;

    set_color(cr, c, 1);
    cairo_set_line_width(cr, a->active == which || a->active == MARK_LOOP ? 2 : 1);
    cairo_move_to(cr, x, RULER_H);
    cairo_line_to(cr, x, H);
    cairo_stroke(cr);

    double rx, ry;
    flag_rect(a, which, W, H, &rx, &ry);
    cairo_rectangle(cr, rx, ry, HANDLE_W, HANDLE_H);
    cairo_fill(cr);
    if (hot) {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.28);
        cairo_rectangle(cr, rx, ry, HANDLE_W, HANDLE_H);
        cairo_fill(cr);
    }
    cairo_set_source_rgba(cr, 0.04, 0.05, 0.07, 1);
    draw_text(a->wave, cr, which == MARK_START ? "Start" : "End", rx + HANDLE_W / 2.0,
              ry + HANDLE_H / 2.0, 0.5, 0.5, 0.82, TRUE);
}

/* While a marker is dragged with snap on, faint ticks show the crossing it
 * will snap to: on the zero line, where the crossing is, and at the top and
 * bottom edges, where the waveform does not hide them. They are drawn under
 * the markers until the marker lands on the crossing, then lit up over it. */
static void draw_snap_hint(App *a, cairo_t *cr, double top, double h, gboolean over_markers)
{
    if (a->drag == MARK_NONE || a->snap_hint < 0)
        return;
    gboolean landed = a->snap_hint == mark_pos(a, a->drag);
    if (landed != over_markers)
        return;
    double x = floor(s2x(a, a->snap_hint)) + 1;
    int nch = a->smp->channels;
    for (int c = 0; c < nch; c++) {
        double mid = floor(top + (c + 0.5) * h / nch) + 0.5;
        cairo_move_to(cr, x, mid - SNAP_TICK);
        cairo_line_to(cr, x, mid + SNAP_TICK);
    }
    cairo_move_to(cr, x, top);
    cairo_line_to(cr, x, top + SNAP_TICK);
    cairo_move_to(cr, x, top + h - SNAP_TICK);
    cairo_line_to(cr, x, top + h);
    if (landed)
        cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
    else
        set_color(cr, a->drag == MARK_END ? C_END : C_START, 0.6);
    cairo_set_line_width(cr, 2);
    cairo_stroke(cr);
}

/* Shades where a loop fade blends: the last `n` frames before `end`, where
 * the loop fades out (solid line) under what fades in (dashed line). The
 * lines are the levels of the two, which bow upwards when the two sides are
 * not `like` each other and have to be raised to hold the level. What fades
 * in is the `n` frames leading up to `into`; those play unchanged where they
 * are, so they get only a bar along the top to point them out. */
static void draw_fade(App *a, cairo_t *cr, double top, double h, int W, int64_t end,
                      int64_t into, int64_t n, int64_t lag, double like, double strength)
{
    if (n <= 0)
        return;
    cairo_save(cr);
    cairo_rectangle(cr, 0, top, W, h);
    cairo_clip(cr);

    /* Drawn only as far as the edges of the view: zoomed in, a fade can be
     * millions of pixels wide. */
    double x1 = s2x(a, end), x0 = MIN(s2x(a, end - n), x1 - 2);
    double v0 = CLAMP(x0, -8, W + 8), v1 = CLAMP(x1, -8, W + 8);
    double t0 = (v0 - x0) / (x1 - x0), t1 = (v1 - x0) / (x1 - x0);
    set_color(cr, C_FADE, 0.24 * strength);
    cairo_rectangle(cr, v0, top, v1 - v0, h);
    cairo_fill(cr);
    const double dash[] = {5, 4};
    int steps = (int)CLAMP((v1 - v0) / 4, 1, 64);
    cairo_set_line_width(cr, 1.5);
    set_color(cr, C_FADE, 0.9 * strength);
    for (int side = 0; side < 2; side++) {
        for (int i = 0; i <= steps; i++) {
            float level[2];
            engine_fade_gains(like, t0 + (t1 - t0) * i / steps, &level[0], &level[1]);
            cairo_line_to(cr, v0 + (v1 - v0) * i / steps, top + h * (1 - level[side]));
        }
        cairo_set_dash(cr, dash, side ? 2 : 0, 0);
        cairo_stroke(cr);
    }
    cairo_set_dash(cr, NULL, 0, 0);

    /* A fade that glides takes what it fades in from that much further on. */
    double b1 = s2x(a, into), b0 = MIN(s2x(a, into - n + lag), b1 - 2);
    b0 = CLAMP(b0, -8, W + 8);
    b1 = CLAMP(b1, -8, W + 8);
    set_color(cr, C_FADE, 0.8 * strength);
    cairo_rectangle(cr, b0, top, b1 - b0, FADE_BAR);
    cairo_fill(cr);

    if (strength == 1) {
        /* For each, the longest name there is room for. */
        const char *const names[2][2] = {{lag ? "fade, gliding" : "fade", "fade"},
                                         {"fades in at loop end", NULL}};
        for (int part = 0; part < 2; part++) {
            double l0 = MAX(part ? b0 : v0, 0), l1 = MIN(part ? b1 : v1, W);
            for (int alt = 0; alt < 2 && names[part][alt]; alt++) {
                PangoLayout *l = text_layout(a->wave, names[part][alt], 0.82, FALSE);
                int tw, th;
                pango_layout_get_pixel_size(l, &tw, &th);
                gboolean fits = l1 - l0 >= tw + 12;
                if (fits) {
                    set_color(cr, C_FADE, 1);
                    cairo_move_to(cr, floor((l0 + l1 - tw) / 2), top + FADE_BAR + 3);
                    pango_cairo_show_layout(cr, l);
                }
                g_object_unref(l);
                if (fits)
                    break;
            }
        }
    }
    cairo_restore(cr);
}

/* Where the end fade lies: the last of the recording, which is faded out
 * when the playhead runs on to the end rather than coming round. */
static void draw_end_fade(App *a, cairo_t *cr, double top, double h, int W, int64_t end,
                          int64_t n, const char *name)
{
    if (n <= 0)
        return;
    double x1 = s2x(a, end), x0 = MIN(s2x(a, end - n), x1 - 2);
    double v0 = CLAMP(x0, -8, W + 8), v1 = CLAMP(x1, -8, W + 8);
    if (v1 <= v0)
        return;
    cairo_save(cr);
    cairo_rectangle(cr, 0, top, W, h);
    cairo_clip(cr);
    set_color(cr, C_TEXT, 0.16);
    cairo_rectangle(cr, v0, top, v1 - v0, h);
    cairo_fill(cr);
    /* The level, from full to nothing. */
    set_color(cr, C_TEXT_HI, 0.8);
    cairo_set_line_width(cr, 1.5);
    cairo_move_to(cr, v0, top + h * (v0 - x0) / (x1 - x0));
    cairo_line_to(cr, v1, top + h * (v1 - x0) / (x1 - x0));
    cairo_stroke(cr);
    PangoLayout *l = text_layout(a->wave, name, 0.82, FALSE);
    int tw, th;
    pango_layout_get_pixel_size(l, &tw, &th);
    double l0 = MAX(v0, 0), l1 = MIN(v1, W);
    if (l1 - l0 >= tw + 12) {
        set_color(cr, C_TEXT_HI, 1);
        cairo_move_to(cr, floor((l0 + l1 - tw) / 2), top + h - th - 4);
        pango_cairo_show_layout(cr, l);
    }
    g_object_unref(l);
    cairo_restore(cr);
}

/* TRUE while the pass being played is heading for a wrap somewhere other than
 * the end marker: the marker was taken back from under the playhead, which
 * is coming round into the loop a fade further on, or was moved once the
 * pass had begun to fade. A note that has been let go to play out is not
 * heading for one. */
static gboolean pass_finishing(const App *a)
{
    return head_moving(a) && a->play_wrap != a->loop_e && a->play_pos < a->play_wrap &&
           a->play_looping && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->loop_btn));
}

/* A dashed line where that pass will come round. */
static void draw_pass_end(App *a, cairo_t *cr, double top, double bottom)
{
    if (!pass_finishing(a))
        return;
    const double dash[] = {4, 4};
    double x = floor(s2x(a, a->play_wrap)) + 0.5;
    set_color(cr, C_END, 0.7);
    cairo_set_line_width(cr, 1);
    cairo_set_dash(cr, dash, 2, 0);
    cairo_move_to(cr, x, top);
    cairo_line_to(cr, x, bottom);
    cairo_stroke(cr);
    cairo_set_dash(cr, NULL, 0, 0);
}

/* What the readout is shown beside: the marker or the loop being dragged, or
 * the one an arrow key has just moved. MARK_NONE when it is not shown. */
static int readout_for(const App *a)
{
    if (!a->smp)
        return MARK_NONE;
    return a->drag != MARK_NONE ? a->drag : a->nudge_timer ? a->active : MARK_NONE;
}

/* The loop length shown beside a marker for as long as it is being moved, and
 * where the loop starts when it is the whole loop that is moved. */
static gboolean drag_readout(const App *a, char *buf, size_t n)
{
    int which = readout_for(a);
    if (which == MARK_NONE)
        return FALSE;
    double ms = (a->loop_e - a->loop_s) * 1000.0 / a->smp->rate;
    if (which == MARK_LOOP)
        g_snprintf(buf, n, "Loop %.2f ms from %.4f s", ms, a->loop_s / (double)a->smp->rate);
    else
        g_snprintf(buf, n, "Loop %.2f ms", ms);
    return TRUE;
}

/* Lays the readout out inside the loop, against the marker line and next to
 * the marker's flag: the loop figures, and under them how well the loop end
 * matches the start where it is now. For a move by the arrow keys, which is
 * how a loop is tuned, how far the held pitch is from the recorded note
 * comes under that. Returns its text layout, or NULL when nothing is being
 * moved. */
static PangoLayout *drag_readout_layout(const App *a, double box[4])
{
    char buf[64], match[32], pitch[48];
    if (!drag_readout(a, buf, sizeof buf))
        return NULL;
    int which = readout_for(a);
    match_text(a, match, sizeof match);
    pitch_text(a, pitch, sizeof pitch);
    gboolean keyed = a->drag == MARK_NONE;
    char *both = g_strconcat(buf, "\n", match, keyed ? "\n" : "", keyed ? pitch : "", NULL);
    int W = wave_w(a), H = wave_h(a);
    PangoLayout *l = text_layout(a->wave, both, 0.9, TRUE);
    g_free(both);
    int tw, th;
    pango_layout_get_pixel_size(l, &tw, &th);

    double x = floor(s2x(a, mark_pos(a, which)));
    double rx, ry, bw = tw + 14, bh = th + 6;
    flag_rect(a, which, W, H, &rx, &ry);
    double bx = rx >= x ? x + 6 : x - 6 - bw;
    double by = which != MARK_END ? ry + HANDLE_H + 5 : ry - 5 - bh;
    box[0] = floor(CLAMP(bx, 2, MAX(W - bw - 2, 2))) + 0.5;
    box[1] = floor(by) + 0.5;
    box[2] = bw;
    box[3] = bh;
    return l;
}

static void draw_drag_readout(App *a, cairo_t *cr)
{
    double box[4];
    PangoLayout *l = drag_readout_layout(a, box);
    if (!l)
        return;
    double bx = box[0], by = box[1], bw = box[2], bh = box[3];

    const double r = 4;
    cairo_new_sub_path(cr);
    cairo_arc(cr, bx + bw - r, by + r, r, -G_PI / 2, 0);
    cairo_arc(cr, bx + bw - r, by + bh - r, r, 0, G_PI / 2);
    cairo_arc(cr, bx + r, by + bh - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, bx + r, by + r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
    set_color(cr, C_BG, 0.92);
    cairo_fill_preserve(cr);
    set_color(cr, mark_color(readout_for(a)), 0.75);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    set_color(cr, C_TEXT_HI, 1);
    cairo_move_to(cr, floor(bx + 7), floor(by + 3));
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static gboolean wave_draw(GtkWidget *w, cairo_t *cr, App *a)
{
    int W = wave_w(a), H = wave_h(a);
    set_color(cr, C_BG, 1);
    cairo_paint(cr);

    if (!a->smp) {
        set_color(cr, C_TEXT_HI, 1);
        draw_text(w, cr, "Open a WAV file to set its loop", W / 2.0, H / 2.0 - 4, 0.5, 1, 1.5, FALSE);
        set_color(cr, C_TEXT, 1);
        draw_text(w, cr, "Use Open\u2026 or drop a file onto this window", W / 2.0, H / 2.0 + 6,
                  0.5, 0, 1.0, FALSE);
        return FALSE;
    }

    view_clamp(a);
    draw_ruler(a, cr, W);

    double top = RULER_H, h = H - RULER_H;
    double xs = s2x(a, a->loop_s), xe = s2x(a, a->loop_e);
    double cs = CLAMP(xs, 0, W), ce = CLAMP(xe, 0, W);

    /* The loop is lit up a little when it is what the arrow keys move, and
     * while the pointer is where a drag would move it. */
    set_color(cr, C_WAVE_LOOP, 0.075 + (a->active == MARK_LOOP ? 0.035 : 0) +
                                   (a->hover == MARK_LOOP || a->drag == MARK_LOOP ? 0.03 : 0));
    cairo_rectangle(cr, cs, top, ce - cs, h);
    cairo_fill(cr);

    int nch = a->smp->channels;
    cairo_set_line_width(cr, 1);
    for (int c = 0; c < nch; c++) {
        double mid = floor(top + (c + 0.5) * h / nch) + 0.5;
        set_color(cr, C_GRID, 1);
        cairo_move_to(cr, 0, mid);
        cairo_line_to(cr, W, mid);
        cairo_stroke(cr);
        if (c) {
            double y = floor(top + c * h / nch) + 0.5;
            set_color(cr, C_RULER, 1);
            cairo_move_to(cr, 0, y);
            cairo_line_to(cr, W, y);
            cairo_stroke(cr);
        }
    }

    ensure_wave_mask(a, cr, W, (int)h);
    paint_mask(cr, a->wave_mask, top, W, h, xs, xe);

    /* Where the loop blends as it is set, and, fainter, where the pass being
     * played is blending if that is somewhere else. */
    int64_t fade = fade_frames(a);
    draw_end_fade(a, cr, top, h, W, a->smp->frames, MIN(end_want(a), a->smp->frames), "end fade");
    /* Where the tail of the note being played ends, when that is short of
     * the end of the recording: a line there, and its end fade before it. */
    if (head_moving(a) && a->play_end < a->smp->frames) {
        double x = floor(s2x(a, a->play_end)) + 0.5;
        draw_end_fade(a, cr, top, h, W, a->play_end, a->play_end_fade, "fade");
        set_color(cr, C_TEXT_HI, 0.9);
        cairo_set_line_width(cr, 1);
        cairo_move_to(cr, x, top);
        cairo_line_to(cr, x, H);
        cairo_stroke(cr);
        set_color(cr, C_TEXT_HI, 1);
        draw_text(w, cr, "tail ends", x - 5, top + 4, 1, 0, 0.82, FALSE);
    }
    draw_fade(a, cr, top, h, W, a->loop_e, a->loop_s, fade, a->fade_lag, a->fade_like, 1);
    if (head_moving(a) && a->play_fade &&
        (a->play_wrap != a->loop_e || a->play_into != a->loop_s || a->play_fade > fade))
        draw_fade(a, cr, top, h, W, a->play_wrap, a->play_into, a->play_fade, a->play_lag,
                  a->play_like, 0.55);

    draw_snap_hint(a, cr, top, h, FALSE);
    draw_pass_end(a, cr, top, H);
    int front = a->active == MARK_START ? MARK_START : MARK_END;
    draw_marker(a, cr, MARK_START + MARK_END - front, W, H);
    draw_marker(a, cr, front, W, H);
    draw_snap_hint(a, cr, top, h, TRUE);

    /* Where Play starts from, and the moving playhead. */
    double xc = floor(s2x(a, a->cursor)) + 0.5;
    gboolean moving = head_moving(a);
    double xp = moving ? floor(s2x(a, a->play_pos)) + 0.5 : xc;
    set_color(cr, C_PLAY, moving ? 0.55 : 1);
    cairo_move_to(cr, xc - 5, RULER_H - 9);
    cairo_line_to(cr, xc + 5, RULER_H - 9);
    cairo_line_to(cr, xc, RULER_H - 1);
    cairo_close_path(cr);
    cairo_fill(cr);
    set_color(cr, C_PLAY, moving ? 1 : 0.6);
    cairo_set_line_width(cr, 1);
    cairo_move_to(cr, xp, moving ? 0 : RULER_H);
    cairo_line_to(cr, xp, H);
    cairo_stroke(cr);

    draw_drag_readout(a, cr);
    return FALSE;
}

static gboolean overview_draw(GtkWidget *w, cairo_t *cr, App *a)
{
    int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
    set_color(cr, C_RULER, 1);
    cairo_paint(cr);
    if (!a->smp || W < 2)
        return FALSE;
    view_clamp(a);

    double k = (double)W / a->smp->frames;
    double xs = a->loop_s * k, xe = a->loop_e * k;
    set_color(cr, C_WAVE_LOOP, 0.10);
    cairo_rectangle(cr, xs, 0, xe - xs, H);
    cairo_fill(cr);

    ensure_ov_mask(a, cr, W, H);
    paint_mask(cr, a->ov_mask, 0, W, H, xs, xe);

    double fw = fade_frames(a) * k;
    if (fw > 0) {
        fw = MAX(fw, 2);
        set_color(cr, C_FADE, 0.38);
        cairo_rectangle(cr, xe - fw, 0, fw, H);
        cairo_fill(cr);
        set_color(cr, C_FADE, 0.8);
        cairo_rectangle(cr, xs - fw, 0, fw, 3);
        cairo_fill(cr);
    }

    cairo_set_line_width(cr, 1);
    set_color(cr, C_START, 1);
    cairo_move_to(cr, floor(xs) + 0.5, 0);
    cairo_line_to(cr, floor(xs) + 0.5, H);
    cairo_stroke(cr);
    set_color(cr, C_END, 1);
    cairo_move_to(cr, MIN(floor(xe), W - 1) + 0.5, 0);
    cairo_line_to(cr, MIN(floor(xe), W - 1) + 0.5, H);
    cairo_stroke(cr);

    /* The part of the note shown in the main view. */
    double v0 = a->view_start * k, v1 = (a->view_start + wave_w(a) * a->spp) * k;
    if (v1 - v0 < W - 0.5) {
        cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
        cairo_rectangle(cr, 0, 0, v0, H);
        cairo_rectangle(cr, v1, 0, W - v1, H);
        cairo_fill(cr);
        double vw = MAX(v1 - v0, 3);
        set_color(cr, C_TEXT_HI, 0.9);
        cairo_rectangle(cr, floor(v0) + 0.5, 0.5, floor(vw), H - 1);
        cairo_stroke(cr);
    }

    double xp = floor((head_moving(a) ? a->play_pos : a->cursor) * k) + 0.5;
    set_color(cr, C_PLAY, head_moving(a) ? 1 : 0.6);
    cairo_move_to(cr, xp, 0);
    cairo_line_to(cr, xp, H);
    cairo_stroke(cr);
    return FALSE;
}

/* The seam: the samples played just before the loop end, followed by the
 * samples played just after the jump back to the loop start. Each side also
 * shows, dimmed, what the recording did next (or before), so a loop that
 * repeats cleanly shows the two curves lying on top of each other. With a
 * loop fade, what is played before the seam is the end of the loop giving
 * way to what the recording did before the loop start, the two gliding into
 * step if they are not; that is drawn too. */
static void seam_curve(cairo_t *cr, const float *v, int k0, int k1, double cx, double pps,
                       double mid, double amp, gboolean dots)
{
    gboolean open = FALSE;
    for (int k = k0; k <= k1; k++) {
        if (isnan(v[k]))
            continue;
        double x = cx + (k + 0.5) * pps, y = mid - v[k] * amp;
        if (open)
            cairo_line_to(cr, x, y);
        else
            cairo_move_to(cr, x, y);
        open = TRUE;
    }
    cairo_stroke(cr);
    if (!dots)
        return;
    for (int k = k0; k <= k1; k++) {
        if (isnan(v[k]))
            continue;
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx + (k + 0.5) * pps, mid - v[k] * amp, 2.2, 0, 2 * G_PI);
    }
    cairo_fill(cr);
}

static gboolean seam_draw(GtkWidget *w, cairo_t *cr, App *a)
{
    int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
    set_color(cr, C_BG, 1);
    cairo_paint(cr);
    if (!a->smp)
        return FALSE;

    const Sample *s = a->smp;
    int N = a->seam_half;
    int64_t fade = fade_frames(a);
    double cx = floor(W / 2.0) + 0.5, pps = (W / 2.0) / N;
    double top = 26, bottom = H - 8, mid = floor((top + bottom) / 2) + 0.5;

    /* The recording around the loop end and around the loop start, and what
     * is played up to the seam, each indexed by distance from the seam. */
    static float end_buf[2 * SEAM_MAX + 2], start_buf[2 * SEAM_MAX + 2], played_buf[SEAM_MAX + 2];
    float *at_end = end_buf + SEAM_MAX + 1, *at_start = start_buf + SEAM_MAX + 1;
    float *played = played_buf + SEAM_MAX + 1;
    float peak = 1e-4f;
    for (int k = -N - 1; k <= N; k++) {
        int64_t fe = a->loop_e + k, fs = a->loop_s + k;
        at_end[k] = fe >= 0 && fe < s->frames ? s->mix[fe] : NAN;
        at_start[k] = fs >= 0 && fs < s->frames ? s->mix[fs] : NAN;
        if (k >= -N && k < N) {
            if (!isnan(at_end[k])) peak = MAX(peak, fabsf(at_end[k]));
            if (!isnan(at_start[k])) peak = MAX(peak, fabsf(at_start[k]));
        }
        if (k < 0) {
            played[k] = at_end[k];
            if (k >= -fade)
                played[k] = engine_fade_frame(s->mix, s->frames, a->loop_e, a->loop_s, fade,
                                              a->fade_lag, a->fade_like, fade + k);
        }
    }
    double amp = ((bottom - top) / 2 - 3) / peak;

    set_color(cr, C_GRID, 1);
    cairo_set_line_width(cr, 1);
    cairo_move_to(cr, 0, mid);
    cairo_line_to(cr, W, mid);
    cairo_stroke(cr);

    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_width(cr, 1.5);
    set_color(cr, C_END, 0.38);
    seam_curve(cr, at_end, -1, N, cx, pps, mid, amp, FALSE);
    set_color(cr, C_START, 0.38);
    seam_curve(cr, at_start, -N - 1, 0, cx, pps, mid, amp, FALSE);

    gboolean dots = pps >= 6;
    cairo_set_line_width(cr, 2);
    set_color(cr, C_END, fade ? 0.6 : 1);
    seam_curve(cr, at_end, -N - 1, -1, cx, pps, mid, amp, dots && !fade);
    if (fade) {
        set_color(cr, C_FADE, 1);
        seam_curve(cr, played, -N - 1, -1, cx, pps, mid, amp, dots);
    }
    set_color(cr, C_START, 1);
    seam_curve(cr, at_start, 0, N, cx, pps, mid, amp, dots);

    /* The jump itself, from the last sample played to the first of the loop. */
    double y_last = mid - played[-1] * amp, y_first = mid - at_start[0] * amp;
    set_color(cr, C_TEXT_HI, 1);
    cairo_move_to(cr, cx - 0.5 * pps, y_last);
    cairo_line_to(cr, cx + 0.5 * pps, y_first);
    cairo_stroke(cr);

    set_color(cr, C_TEXT, 0.5);
    cairo_set_line_width(cr, 1);
    const double dash[] = {3, 3};
    cairo_set_dash(cr, dash, 2, 0);
    cairo_move_to(cr, cx, top - 4);
    cairo_line_to(cr, cx, H);
    cairo_stroke(cr);
    cairo_set_dash(cr, NULL, 0, 0);

    set_color(cr, C_TEXT_HI, 1);
    draw_text(w, cr, "Loop seam", 10, 5, 0, 0, 0.9, TRUE);
    set_color(cr, fade ? C_FADE : C_END, 1);
    draw_text(w, cr,
              !fade ? "end of loop \u2192"
              : a->fade_lag ? "end of loop, gliding \u2192" : "end of loop, fading \u2192",
              cx - 10, 5, 1, 0, 0.82, FALSE);
    set_color(cr, C_START, 1);
    draw_text(w, cr, "\u2192 back at loop start", cx + 10, 5, 0, 0, 0.82, FALSE);

    /* How far the first loop sample is from where the sound was heading:
     * on along the recording, or with a fade nearly all the way over to
     * the loop start already. */
    float expect = engine_fade_frame(s->mix, s->frames, a->loop_e, a->loop_s, fade, a->fade_lag,
                                     a->fade_like, fade);
    double step = fabsf(s->mix[a->loop_s] - expect);
    char step_s[48], each[40], over[32], match[32], pitch[48];
    g_snprintf(step_s, sizeof step_s, "Step at seam  %.1f%% of peak", 100.0 * step / peak);
    g_snprintf(each, sizeof each, "%d samples each side", N);
    g_snprintf(over, sizeof over, "over %.1f ms", match_span(a) * 1000.0 / s->rate);
    match_text(a, match, sizeof match);
    pitch_text(a, pitch, sizeof pitch);

    /* The match figure first, then as much of the rest as there is room for
     * beside the label in the middle: the pitch of the held loop before the
     * others. */
#define SEP "   \u00b7   "
    char *rest[] = {
        g_strconcat("  ", over, SEP, pitch, SEP, step_s, SEP, each, NULL),
        g_strconcat(SEP, pitch, SEP, step_s, SEP, each, NULL),
        g_strconcat(SEP, pitch, SEP, step_s, NULL),
        g_strconcat(SEP, pitch, NULL),
        g_strdup(""),
    };
#undef SEP
    double room = W - 10 - (cx + 10 + text_width(w, "\u2192 back at loop start", 0.82, FALSE) + 16);
    double mw = text_width(w, match, 0.82, TRUE);
    size_t pick = 0;
    while (pick + 1 < G_N_ELEMENTS(rest) && mw + text_width(w, rest[pick], 0.82, FALSE) > room)
        pick++;
    double rw = text_width(w, rest[pick], 0.82, FALSE);
    set_color(cr, C_TEXT, 1);
    draw_text(w, cr, rest[pick], W - 10, 5, 1, 0, 0.82, FALSE);
    set_color(cr, C_TEXT_HI, 1);
    draw_text(w, cr, match, W - 10 - rw, 5, 1, 0, 0.82, TRUE);
    for (size_t i = 0; i < G_N_ELEMENTS(rest); i++)
        g_free(rest[i]);
    return FALSE;
}

/* ---------- loop fade ---------- */

static void on_fade_changed(GtkSpinButton *sb, App *a)
{
    a->fade_ms = gtk_spin_button_get_value(sb);
    if (!a->smp)
        return;
    audio_lock(a);
    engine_set_fade(&a->eng, fade_want(a));
    keys_set_fade(&a->keys, fade_want(a));
    audio_unlock(a);
    update_loop_label(a);
    queue_all(a);
}

/* The fade box and the boxes that hold a note are typed in alike. */
static gboolean box_typing(App *a, GtkWidget *box)
{
    return gtk_window_get_focus(GTK_WINDOW(a->win)) == box;
}

static gboolean fade_typing(App *a) { return box_typing(a, a->fade_spin); }
static gboolean end_typing(App *a) { return box_typing(a, a->end_spin); }

/* The box a note is being typed into, the root or the low or high key, or
 * NULL. */
static GtkWidget *note_box_typing(App *a)
{
    GtkWidget *f = gtk_window_get_focus(GTK_WINDOW(a->win));
    return f && (f == a->root_spin || f == a->low_spin || f == a->high_spin) ? f : NULL;
}

/* Takes the keyboard away from a box, so that keys go to the editor. */
static void box_unfocus(App *a, GtkWidget *box)
{
    if (box_typing(a, box))
        gtk_window_set_focus(GTK_WINDOW(a->win), NULL);
    gtk_editable_select_region(GTK_EDITABLE(box), 0, 0);
}

/* The loop fade box and the end fade box. */
static void fade_unfocus(App *a)
{
    box_unfocus(a, a->fade_spin);
    box_unfocus(a, a->end_spin);
}

/* Ends typing in the fade box, taking what was typed as the fade or putting
 * back the fade there was. */
static void fade_done(App *a, gboolean keep)
{
    if (!fade_typing(a))
        return;
    if (keep) {
        gtk_spin_button_update(GTK_SPIN_BUTTON(a->fade_spin));
    } else {
        char *text = g_strdup_printf("%.1f", a->fade_ms);
        gtk_entry_set_text(GTK_ENTRY(a->fade_spin), text);
        g_free(text);
    }
    box_unfocus(a, a->fade_spin);
}

/* ---------- end fade ---------- */

static void on_end_changed(GtkSpinButton *sb, App *a)
{
    a->end_ms = gtk_spin_button_get_value(sb);
    if (!a->smp)
        return;
    audio_lock(a);
    engine_set_end_fade(&a->eng, end_want(a));
    keys_set_end_fade(&a->keys, end_want(a));
    audio_unlock(a);
    gtk_widget_queue_draw(a->wave);
}

/* Ends typing in the end fade box, taking what was typed as the end fade or
 * putting back the one there was. */
static void end_done(App *a, gboolean keep)
{
    if (!end_typing(a))
        return;
    if (keep) {
        gtk_spin_button_update(GTK_SPIN_BUTTON(a->end_spin));
    } else {
        char *text = g_strdup_printf("%.1f", a->end_ms);
        gtk_entry_set_text(GTK_ENTRY(a->end_spin), text);
        g_free(text);
    }
    box_unfocus(a, a->end_spin);
}

static gboolean end_scroll(GtkWidget *w, GdkEventScroll *ev, App *a)
{
    double dx, dy;
    if (end_typing(a))
        return FALSE;
    scroll_deltas(ev, &dx, &dy);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(w), a->end_ms - dy);
    return TRUE;
}

/* ---------- release ---------- */

/* Has the notes do, once their keys are let go, what is set beside the
 * keyboard. */
static void apply_release(App *a)
{
    if (!a->smp)
        return;
    audio_lock(a);
    keys_set_release(&a->keys, a->release_fades ? KEYS_FADE : KEYS_PLAY_OUT, release_frames(a));
    keys_set_tail(&a->keys, tail_frames(a));
    audio_unlock(a);
}

static void on_release_changed(GtkSpinButton *sb, App *a);

/* The one box under the switch holds the length that goes with what the
 * switch is on: how much of the note plays out, or how long the fade takes.
 * Each keeps its own figure. */
static void release_box_sync(App *a)
{
    static const char *const tail_tip =
        "The tail: how much of the note plays on once its key is let go, in milliseconds of "
        "the recording, when Release is set to Play out. The note leaves its loop, plays "
        "that much further from where the playhead is, and stops there, or at the end of "
        "the recording if that comes first; the End fade, set beside Loop, ends there. To "
        "fade over the whole tail, make the End fade as long. \"all\" plays all the rest of "
        "the note. Use \u2212 and +, scroll, or click the number and type one, then Enter "
        "(Esc puts the old one back); a number as long as the note or longer is all of it. "
        "It is used for the notes let go from then on. On a key above the root the same "
        "stretch of the note is over sooner, as the note is";
    static const char *const fade_tip =
        "The fade length: how long a note takes to die away once its key is let go, in "
        "milliseconds, when Release is set to Fade. Use \u2212 and +, scroll, or click the "
        "number and type one, then Enter (Esc puts the old one back). It is used for the "
        "notes let go from then on";
    GtkSpinButton *sb = GTK_SPIN_BUTTON(a->release_spin);
    double max = tail_max_ms(a);
    g_signal_handlers_block_by_func(sb, on_release_changed, a);
    if (a->release_fades) {
        gtk_spin_button_set_range(sb, RELEASE_MIN_MS, RELEASE_MAX_MS);
        gtk_spin_button_set_increments(sb, 1, 10);
        gtk_spin_button_set_value(sb, a->release_ms);
    } else {
        if (a->tail_all || a->tail_ms >= max) {
            a->tail_all = TRUE;
            a->tail_ms = max;
        }
        gtk_spin_button_set_range(sb, 0, max);
        gtk_spin_button_set_increments(sb, TAIL_STEP_MS, 10 * TAIL_STEP_MS);
        gtk_spin_button_set_value(sb, a->tail_ms);
    }
    g_signal_handlers_unblock_by_func(sb, on_release_changed, a);
    gtk_spin_button_update(sb); /* the same figure can read otherwise: 2000, or all */
    gtk_label_set_markup(GTK_LABEL(a->release_title),
                         a->release_fades ? "<b>Fade (ms)</b>" : "<b>Tail (ms)</b>");
    gtk_widget_set_tooltip_text(a->release_title, a->release_fades ? fade_tip : tail_tip);
    gtk_widget_set_tooltip_text(a->release_spin, a->release_fades ? fade_tip : tail_tip);
}

static void on_release_toggled(GtkToggleButton *b, App *a)
{
    a->release_fades = gtk_toggle_button_get_active(b);
    release_box_sync(a);
    apply_release(a);
}

static void on_release_changed(GtkSpinButton *sb, App *a)
{
    double v = gtk_spin_button_get_value(sb);
    if (a->release_fades) {
        a->release_ms = v;
    } else {
        a->tail_ms = v;
        a->tail_all = v >= tail_max_ms(a);
    }
    apply_release(a);
}

/* What the box reads for a figure: whole milliseconds, and "all" for a tail
 * as long as the note. */
static void release_box_text(const App *a, double v, char *buf, size_t n)
{
    if (!a->release_fades && v >= tail_max_ms(a))
        g_strlcpy(buf, "all", n);
    else
        g_snprintf(buf, n, "%.0f", v);
}

static gboolean release_box_output(GtkSpinButton *sb, App *a)
{
    char text[24];
    release_box_text(a, gtk_spin_button_get_value(sb), text, sizeof text);
    if (strcmp(text, gtk_entry_get_text(GTK_ENTRY(sb))))
        gtk_entry_set_text(GTK_ENTRY(sb), text);
    return TRUE;
}

/* It takes a number of milliseconds; one past either end of what the box
 * holds is taken as that end, so that a tail longer than the note is all of
 * it. */
static gint release_box_input(GtkSpinButton *sb, gdouble *value, App *a)
{
    char text[32], *end;
    g_strlcpy(text, gtk_entry_get_text(GTK_ENTRY(sb)), sizeof text);
    g_strstrip(text);
    double lo, hi, v = g_strtod(text, &end);
    gtk_spin_button_get_range(sb, &lo, &hi);
    if (!a->release_fades && !g_ascii_strcasecmp(text, "all"))
        v = hi;
    else if (end == text || *end || !isfinite(v))
        return GTK_INPUT_ERROR;
    *value = CLAMP(round(v), lo, hi);
    return TRUE;
}

static gboolean release_typing(App *a) { return box_typing(a, a->release_spin); }

/* Ends typing in the box, taking what was typed as the length or putting
 * back the one there was. */
static void release_done(App *a, gboolean keep)
{
    if (!release_typing(a))
        return;
    if (keep) {
        gtk_spin_button_update(GTK_SPIN_BUTTON(a->release_spin));
    } else {
        char text[24];
        release_box_text(a, gtk_spin_button_get_value(GTK_SPIN_BUTTON(a->release_spin)), text,
                         sizeof text);
        gtk_entry_set_text(GTK_ENTRY(a->release_spin), text);
    }
    box_unfocus(a, a->release_spin);
}

static gboolean release_scroll(GtkWidget *w, GdkEventScroll *ev, App *a)
{
    double dx, dy, step;
    if (release_typing(a))
        return FALSE;
    scroll_deltas(ev, &dx, &dy);
    gtk_spin_button_get_increments(GTK_SPIN_BUTTON(w), &step, NULL);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(w),
                              gtk_spin_button_get_value(GTK_SPIN_BUTTON(w)) -
                                  step * (dy > 0 ? 1 : dy < 0 ? -1 : 0));
    return TRUE;
}

/* Stepping a box with its buttons or the scroll wheel is not typing in it:
 * the keyboard stays with the editor, so the arrow keys go on moving the
 * markers and the playing keys go on playing. Clicking into the number or
 * the note is what starts typing. */
static gboolean box_press(GtkWidget *w, GdkEventButton *ev, App *a)
{
    GtkAllocation al;
    GdkRectangle text;
    int ox, oy;
    if (ev->type != GDK_BUTTON_PRESS) /* the extra event of a double click */
        return FALSE;
    gtk_widget_get_allocation(w, &al);
    gtk_entry_get_text_area(GTK_ENTRY(w), &text);
    gdk_window_get_origin(gtk_widget_get_window(w), &ox, &oy);
    double x = ev->x_root - ox - al.x;
    a->stepping = !box_typing(a, w) && (x < text.x || x >= text.x + text.width) ? w : NULL;
    return FALSE;
}

static gboolean fade_unfocus_idle(gpointer ud)
{
    fade_unfocus(ud);
    return G_SOURCE_REMOVE;
}

/* The boxes beside the keyboard. */
static void note_boxes_unfocus(App *a)
{
    box_unfocus(a, a->root_spin);
    box_unfocus(a, a->low_spin);
    box_unfocus(a, a->high_spin);
    box_unfocus(a, a->release_spin);
}

static gboolean notes_unfocus_idle(gpointer ud)
{
    note_boxes_unfocus(ud);
    return G_SOURCE_REMOVE;
}

static gboolean box_release(GtkWidget *w, GdkEventButton *ev, App *a)
{
    if (a->stepping == w) {
        a->stepping = NULL;
        /* Once the box has dealt with the release. */
        g_idle_add(w == a->fade_spin || w == a->end_spin ? fade_unfocus_idle
                                                          : notes_unfocus_idle, a);
    }
    return FALSE;
}

static gboolean fade_scroll(GtkWidget *w, GdkEventScroll *ev, App *a)
{
    double dx, dy;
    if (fade_typing(a))
        return FALSE;
    scroll_deltas(ev, &dx, &dy);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(w), a->fade_ms - dy);
    return TRUE;
}

/* Keys that edit a number: with the fade box focused they go to it, and
 * every other key keeps doing what it does in the editor. */
static gboolean fade_edit_key(guint key)
{
    if ((key >= GDK_KEY_0 && key <= GDK_KEY_9) || (key >= GDK_KEY_KP_0 && key <= GDK_KEY_KP_9))
        return TRUE;
    switch (key) {
    case GDK_KEY_period: case GDK_KEY_comma: case GDK_KEY_KP_Decimal: case GDK_KEY_KP_Separator:
    case GDK_KEY_BackSpace: case GDK_KEY_Delete: case GDK_KEY_KP_Delete:
    case GDK_KEY_Left: case GDK_KEY_Right: case GDK_KEY_Home: case GDK_KEY_End:
    case GDK_KEY_KP_Left: case GDK_KEY_KP_Right: case GDK_KEY_KP_Home: case GDK_KEY_KP_End:
    case GDK_KEY_Up: case GDK_KEY_Down: case GDK_KEY_Page_Up: case GDK_KEY_Page_Down:
    case GDK_KEY_KP_Up: case GDK_KEY_KP_Down: case GDK_KEY_KP_Page_Up: case GDK_KEY_KP_Page_Down:
        return TRUE;
    }
    return FALSE;
}

/* ---------- root note ---------- */

/* The keys shown: whole octaves from a C, five where there is room for them
 * and four where there is not, which is what it takes to show what the
 * computer keys reach: an octave below the root and two above. */
static void key_range(const App *a, int *lo, int *hi)
{
    int W = MAX(gtk_widget_get_allocated_width(a->keyboard), 1);
    int n = CLAMP((int)(W / (7 * KEY_MIN_W)), KEYS_OCTAVES - 1, KEYS_OCTAVES);
    int first = CLAMP(a->root / 12 - (n - 1) / 2, 0, 11 - n);
    *lo = first * 12;
    *hi = MIN(*lo + 12 * n, NOTE_MAX);
}

/* A key plays when it is one of the keys from the low key to the high key. */
static gboolean note_plays(const App *a, int note)
{
    return note >= a->low && note <= a->high;
}

/* The computer keys play three octaves, from an octave below the root unless
 * they are moved up or down by octaves, which they can be for as long as an
 * octave of them is left on the keys shown. */
static void set_type_base(App *a, int base)
{
    int lo, hi, home = a->root - 12;
    key_range(a, &lo, &hi);
    int octaves = (int)floor((base - home) / 12.0 + 0.5);
    while (octaves > 0 && home + 12 * octaves + 12 > hi) octaves--;
    while (octaves < 0 && home + 12 * octaves + NOTE_REACH - 12 < lo) octaves++;
    a->type_base = home + 12 * octaves;
    note_typing(a->type_base, a->type_key);

    /* What they are said to play is what sounds: the keys between the low
     * key and the high key. */
    int first = NOTE_MAX, last = NOTE_MIN;
    gboolean any = FALSE;
    for (int n = NOTE_MIN; n <= NOTE_MAX; n++) {
        if (n < lo || n > hi)
            a->type_key[n] = 0;
        if (!a->type_key[n])
            continue;
        any = TRUE;
        if (!note_plays(a, n))
            continue;
        first = MIN(first, n);
        last = MAX(last, n);
    }
    char from[8], to[8];
    note_name(first, from, sizeof from);
    note_name(last, to, sizeof to);
    const char *octave = "Page Up, Page Down: octave";
    char *m = !any ? g_strdup("")
            : first > last ? g_strdup_printf("These keys are outside the key range\n%s", octave)
            : first == last ? g_strdup_printf("%c plays %s\n%s",
                                              g_ascii_toupper(a->type_key[first]), from, octave)
            : g_strdup_printf("%c to %c play %s to %s\n%s", g_ascii_toupper(a->type_key[first]),
                              g_ascii_toupper(a->type_key[last]), from, to, octave);
    gtk_label_set_text(GTK_LABEL(a->keys_note), m);
    g_free(m);
    gtk_widget_queue_draw(a->keyboard);
}

static void set_root(App *a, int root, gboolean by_user)
{
    a->root = CLAMP(root, NOTE_MIN, NOTE_MAX);
    if (by_user && !a->modified) {
        a->modified = TRUE;
        update_title(a);
    }
    set_type_base(a, a->root - 12);
}

static void on_root_changed(GtkSpinButton *sb, App *a)
{
    int root = gtk_spin_button_get_value_as_int(sb);
    if (root != a->root)
        set_root(a, root, a->smp != NULL);
}

static void on_bound_changed(GtkSpinButton *sb, App *a);

/* The keys from `low` to `high` play, and no others: a key outside them that
 * is down falls silent, and stays so until it is pressed again. Neither bound
 * goes past the other. */
static void set_bounds(App *a, int low, int high, gboolean by_user)
{
    a->low = CLAMP(low, NOTE_MIN, NOTE_MAX);
    a->high = CLAMP(high, a->low, NOTE_MAX);
    if (by_user && !a->modified) {
        a->modified = TRUE;
        update_title(a);
    }
    for (int n = NOTE_MIN; n <= NOTE_MAX; n++) {
        if (!a->held[n] || note_plays(a, n))
            continue;
        a->held[n] = 0;
        audio_lock(a);
        keys_note_drop(&a->keys, n); /* silent, not let go to play out */
        audio_unlock(a);
    }

    /* Each box stops where the other is. */
    GtkSpinButton *lo = GTK_SPIN_BUTTON(a->low_spin), *hi = GTK_SPIN_BUTTON(a->high_spin);
    g_signal_handlers_block_by_func(lo, on_bound_changed, a);
    g_signal_handlers_block_by_func(hi, on_bound_changed, a);
    gtk_spin_button_set_range(lo, NOTE_MIN, NOTE_MAX);
    gtk_spin_button_set_value(lo, a->low);
    gtk_spin_button_set_range(lo, NOTE_MIN, a->high);
    gtk_spin_button_set_range(hi, NOTE_MIN, NOTE_MAX);
    gtk_spin_button_set_value(hi, a->high);
    gtk_spin_button_set_range(hi, a->low, NOTE_MAX);
    g_signal_handlers_unblock_by_func(lo, on_bound_changed, a);
    g_signal_handlers_unblock_by_func(hi, on_bound_changed, a);
    set_type_base(a, a->type_base);
}

static void on_bound_changed(GtkSpinButton *sb, App *a)
{
    int low = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(a->low_spin));
    int high = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(a->high_spin));
    if (low != a->low || high != a->high)
        set_bounds(a, low, high, a->smp != NULL);
}

/* A box that holds a note shows it by name, and takes one typed by name. */
static gboolean note_box_output(GtkSpinButton *sb, App *a)
{
    char name[8];
    note_name(gtk_spin_button_get_value_as_int(sb), name, sizeof name);
    if (strcmp(name, gtk_entry_get_text(GTK_ENTRY(sb))))
        gtk_entry_set_text(GTK_ENTRY(sb), name);
    return TRUE;
}

/* A note typed without its octave is the one nearest to the note in the box.
 * One that the box cannot go to, as the low key cannot go above the high
 * key, is taken as the nearest it can. */
static gint note_box_input(GtkSpinButton *sb, gdouble *value, App *a)
{
    int note;
    double lo, hi;
    if (!note_parse(gtk_entry_get_text(GTK_ENTRY(sb)), gtk_spin_button_get_value_as_int(sb), &note))
        return GTK_INPUT_ERROR;
    gtk_spin_button_get_range(sb, &lo, &hi);
    *value = CLAMP(note, lo, hi);
    return TRUE;
}

/* Ends typing in a box that holds a note, taking what was typed if it is a
 * note, and otherwise putting back the note there was. */
static void note_box_done(App *a, gboolean keep)
{
    GtkWidget *box = note_box_typing(a);
    if (!box)
        return;
    if (keep) {
        gtk_spin_button_update(GTK_SPIN_BUTTON(box));
    } else {
        char name[8];
        note_name(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(box)), name, sizeof name);
        gtk_entry_set_text(GTK_ENTRY(box), name);
    }
    box_unfocus(a, box);
}

static gboolean note_box_scroll(GtkWidget *w, GdkEventScroll *ev, App *a)
{
    double dx, dy;
    if (box_typing(a, w))
        return FALSE;
    scroll_deltas(ev, &dx, &dy);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(w),
                              gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(w)) -
                                  (dy > 0 ? 1 : dy < 0 ? -1 : 0));
    return TRUE;
}

/* Ends typing in either box, as a click elsewhere does. */
static void boxes_done(App *a)
{
    fade_done(a, TRUE);
    end_done(a, TRUE);
    note_box_done(a, TRUE);
    release_done(a, TRUE);
}

/* ---------- the keyboard ---------- */

/* How many white keys lie below a key, counted from the lowest C. */
static int white_index(int note)
{
    static const int below[12] = {0, 0, 1, 1, 2, 3, 3, 4, 4, 5, 5, 6};
    return note / 12 * 7 + below[note % 12];
}

/* Where a key is drawn in the keyboard. FALSE for a key that is not shown. */
static gboolean key_rect(const App *a, int note, double r[4])
{
    int lo, hi;
    key_range(a, &lo, &hi);
    if (note < lo || note > hi)
        return FALSE;
    double W = gtk_widget_get_allocated_width(a->keyboard);
    double H = gtk_widget_get_allocated_height(a->keyboard) - KEYS_STRIP;
    double ww = W / (white_index(hi) - white_index(lo) + 1);
    int wi = white_index(note) - white_index(lo);
    if (note_is_black(note)) {
        r[2] = floor(ww * 0.62);
        r[0] = floor((wi + 1) * ww - r[2] / 2);
        r[3] = floor(H * 0.6);
    } else {
        r[0] = floor(wi * ww);
        r[2] = floor((wi + 1) * ww) - r[0];
        r[3] = H;
    }
    r[1] = KEYS_STRIP;
    return TRUE;
}

/* The key at a place in the keyboard, or -1: the black keys lie over the
 * white ones. */
static int key_at(const App *a, double x, double y)
{
    int lo, hi, found = -1;
    key_range(a, &lo, &hi);
    for (int note = lo; note <= hi; note++) {
        double r[4];
        key_rect(a, note, r);
        if (x < r[0] || x >= r[0] + r[2] || y < r[1] || y >= r[1] + r[3])
            continue;
        if (note_is_black(note))
            return note;
        found = note;
    }
    return found;
}

/* The computer key that plays a key, as a letter to show on it, or 0. */
static char key_hint(const App *a, int note)
{
    return note >= NOTE_MIN && note <= NOTE_MAX ? g_ascii_toupper(a->type_key[note]) : 0;
}

/* Presses a key: the note sounds from its attack at the pitch of that key,
 * and holds in its loop for as long as anything holds the key down. A key
 * that is down already is not struck again; one pressed again while its note
 * is playing out starts the note afresh. Let go, the note plays out or
 * dies away, as the release is set. */
static void note_press(App *a, int note, int by)
{
    int lo, hi;
    key_range(a, &lo, &hi);
    if (!a->smp || note < lo || note > hi || !note_plays(a, note))
        return;
    gboolean was = a->held[note] != 0;
    a->held[note] |= (guint8)by;
    if (was)
        return;
    audio_lock(a);
    keys_note_on(&a->keys, &a->eng, note, note_ratio(note, a->root));
    audio_unlock(a);
    ensure_tick(a);
    gtk_widget_queue_draw(a->keyboard);
}

static void note_lift(App *a, int note, int by)
{
    if (note < NOTE_MIN || note > NOTE_MAX || !(a->held[note] & by))
        return;
    a->held[note] &= (guint8)~by;
    if (a->held[note])
        return;
    audio_lock(a);
    keys_note_off(&a->keys, note);
    audio_unlock(a);
    gtk_widget_queue_draw(a->keyboard);
}

/* A computer key goes down: it presses the key it plays, once, however long
 * it is held and repeats. */
static void typed_press(App *a, guint code, int note)
{
    for (int i = 0; i < a->typed_n; i++)
        if (a->typed[i].code == code)
            return;
    if (a->typed_n == TYPED_MAX)
        return;
    a->typed[a->typed_n].code = code;
    a->typed[a->typed_n].note = note;
    a->typed_n++;
    note_press(a, note, HELD_TYPED);
}

/* It comes up: the key it pressed is let go, unless another computer key
 * has come to hold the same one down. */
static gboolean typed_lift(App *a, guint code)
{
    for (int i = 0; i < a->typed_n; i++) {
        if (a->typed[i].code != code)
            continue;
        int note = a->typed[i].note;
        a->typed[i] = a->typed[--a->typed_n];
        gboolean still = FALSE;
        for (int j = 0; j < a->typed_n; j++)
            still = still || a->typed[j].note == note;
        if (!still)
            note_lift(a, note, HELD_TYPED);
        return TRUE;
    }
    return FALSE;
}

static void typed_lift_all(App *a)
{
    while (a->typed_n)
        typed_lift(a, a->typed[0].code);
}

static void mouse_key(App *a, int note)
{
    if (note == a->mouse_note)
        return;
    note_lift(a, a->mouse_note, HELD_MOUSE);
    a->mouse_note = note;
    note_press(a, note, HELD_MOUSE);
}

static gboolean keys_press(GtkWidget *w, GdkEventButton *ev, App *a)
{
    if (!a->smp || ev->button != 1 || ev->type != GDK_BUTTON_PRESS)
        return FALSE;
    boxes_done(a);
    a->mouse_down = TRUE;
    mouse_key(a, key_at(a, ev->x, ev->y));
    return TRUE;
}

/* Sliding over the keys with the button down plays each in turn. */
static gboolean keys_motion(GtkWidget *w, GdkEventMotion *ev, App *a)
{
    if (a->mouse_down)
        mouse_key(a, key_at(a, ev->x, ev->y));
    return TRUE;
}

static gboolean keys_release(GtkWidget *w, GdkEventButton *ev, App *a)
{
    if (ev->button == 1) {
        a->mouse_down = FALSE;
        mouse_key(a, -1);
    }
    return TRUE;
}

static void on_keys_resize(GtkWidget *w, GdkRectangle *r, App *a)
{
    set_type_base(a, a->type_base);
}

static void key_label(GtkWidget *w, cairo_t *cr, const char *str, double cx, double bottom,
                      double scale, gboolean bold)
{
    draw_text(w, cr, str, cx, bottom, 0.5, 1, scale, bold);
}

static gboolean keys_draw(GtkWidget *w, cairo_t *cr, App *a)
{
    int W = gtk_widget_get_allocated_width(w);
    set_color(cr, C_BG, 1);
    cairo_paint(cr);
    if (!a->smp)
        return FALSE;

    int lo, hi;
    key_range(a, &lo, &hi);
    for (int black = 0; black <= 1; black++) {
        for (int note = lo; note <= hi; note++) {
            double r[4];
            if (note_is_black(note) != black || !key_rect(a, note, r))
                continue;
            gboolean down = a->held[note] != 0, root = note == a->root;
            gboolean plays = note_plays(a, note);
            double x = r[0], y = r[1], kw = r[2], kh = r[3], cx = x + kw / 2;

            /* The key: lit while it is down, and tinted where the root is.
             * One that does not play is dimmed, the root as well. */
            Color base = black ? C_KEY_BLACK : C_KEY;
            set_color(cr, base, 1);
            cairo_rectangle(cr, x, y, kw, kh);
            cairo_fill(cr);
            if (root || down) {
                set_color(cr, down ? C_PLAY : C_ROOT, down ? (black ? 0.8 : 1) : black ? 0.45 : 0.75);
                cairo_rectangle(cr, x, y, kw, kh);
                cairo_fill(cr);
            }
            if (!plays) {
                set_color(cr, black ? C_KEY_DIM_BLACK : C_BG, black ? 1 : KEY_DIM);
                cairo_rectangle(cr, x, y, kw, kh);
                cairo_fill(cr);
            }
            set_color(cr, C_BG, 1);
            cairo_set_line_width(cr, 1);
            cairo_rectangle(cr, x + 0.5, y - 0.5, kw - (black ? 1 : 0), kh);
            cairo_stroke(cr);

            /* Its name, and above that the computer key that plays it. */
            char name[8], hint[2] = {key_hint(a, note), 0};
            note_name(note, name, sizeof name);
            gboolean dark = plays && (!black || down);
            double ink = plays ? 1 : 0.5;
            set_color(cr, dark ? C_KEY_INK : C_TEXT_HI, ink);
            double text_top;
            if (black) {
                /* Too narrow for the name in one line: the octave goes under. */
                char *oct = name + strcspn(name, "-0123456789"), pc[4];
                g_strlcpy(pc, name, MIN(sizeof pc, (size_t)(oct - name) + 1));
                key_label(w, cr, oct, cx, y + kh - 3, 0.68, root);
                key_label(w, cr, pc, cx, y + kh - 14, 0.68, root);
                text_top = y + kh - 28;
            } else {
                key_label(w, cr, name, cx, y + kh - 4, 0.78, root);
                text_top = y + kh - 20;
            }
            if (hint[0]) {
                set_color(cr, dark ? C_KEY_INK : C_TEXT_HI, 0.16 * ink);
                cairo_rectangle(cr, floor(cx) - 7.5, text_top - 15.5, 15, 15);
                cairo_fill(cr);
                set_color(cr, dark ? C_KEY_INK : C_TEXT_HI, 0.85 * ink);
                key_label(w, cr, hint, floor(cx), text_top - 1, 0.72, TRUE);
            }
        }
    }

    /* Above the keys, the root is pointed out by name. */
    double r[4];
    if (key_rect(a, a->root, r)) {
        char name[8], text[64];
        note_name(a->root, name, sizeof name);
        g_snprintf(text, sizeof text,
                   note_plays(a, a->root) ? "Root %s plays the note as recorded"
                                          : "Root %s is outside the key range, and silent",
                   name);
        double cx = floor(r[0] + r[2] / 2) + 0.5, tw = text_width(w, text, 0.85, FALSE);
        set_color(cr, C_ROOT, 1);
        cairo_move_to(cr, cx - 5, KEYS_STRIP - 10);
        cairo_line_to(cr, cx + 5, KEYS_STRIP - 10);
        cairo_line_to(cr, cx, KEYS_STRIP - 2);
        cairo_close_path(cr);
        cairo_fill(cr);
        gboolean right = cx + 10 + tw < W;
        draw_text(w, cr, text, right ? cx + 10 : cx - 10, KEYS_STRIP / 2.0 - 1, right ? 0 : 1, 0.5,
                  0.85, FALSE);
    }
    return FALSE;
}

/* ---------- pointer and keyboard ---------- */

/* What a press at (x, y) takes hold of: a marker, by its line or its flag,
 * or the whole loop anywhere else between the two markers. */
static int hit_marker(App *a, double x, double y)
{
    if (!a->smp || y < RULER_H)
        return MARK_NONE;
    int W = wave_w(a), H = wave_h(a);
    int front = a->active == MARK_START ? MARK_START : MARK_END;
    int order[2] = {front, MARK_START + MARK_END - front};
    for (int i = 0; i < 2; i++) {
        double rx, ry;
        flag_rect(a, order[i], W, H, &rx, &ry);
        if (x >= rx - 2 && x <= rx + HANDLE_W + 2 && y >= ry - 2 && y <= ry + HANDLE_H + 2)
            return order[i];
    }
    double xs = s2x(a, a->loop_s), xe = s2x(a, a->loop_e);
    double ds = fabs(x - xs), de = fabs(x - xe);
    if (ds > GRAB_TOL && de > GRAB_TOL)
        return x > xs && x < xe ? MARK_LOOP : MARK_NONE;
    if (ds == de)
        return front;
    return ds < de ? MARK_START : MARK_END;
}

static void set_wave_cursor(App *a, const char *name)
{
    GdkWindow *gw = gtk_widget_get_window(a->wave);
    if (!gw)
        return;
    GdkCursor *c = name ? gdk_cursor_new_from_name(gdk_window_get_display(gw), name) : NULL;
    gdk_window_set_cursor(gw, c);
    if (c)
        g_object_unref(c);
}

static const char *hover_cursor(int which)
{
    return which == MARK_NONE ? NULL : which == MARK_LOOP ? "grab" : "ew-resize";
}

static void set_hover(App *a, int which)
{
    if (which == a->hover)
        return;
    a->hover = which;
    set_wave_cursor(a, hover_cursor(which));
    gtk_widget_queue_draw(a->wave);
}

static void begin_drag(App *a, int which, double x, guint state)
{
    hide_nudge_readout(a);
    a->drag = a->active = which;
    a->drag_orig = mark_pos(a, which);
    a->drag_off = x - s2x(a, a->drag_orig);
    a->shift = (state & GDK_SHIFT_MASK) != 0;
    if (which == MARK_LOOP)
        set_wave_cursor(a, "grabbing");
    update_snap_hint(a);
    ensure_tick(a);
    gtk_widget_queue_draw(a->wave);
}

static void end_drag(App *a, gboolean cancel)
{
    if (a->drag == MARK_NONE)
        return;
    int which = a->drag;
    a->drag = MARK_NONE;
    a->snap_hint = -1;
    if (cancel)
        move_marker(a, which, a->drag_orig, FALSE);
    set_wave_cursor(a, hover_cursor(a->hover));
    gtk_widget_queue_draw(a->wave);
}

static gboolean wave_press(GtkWidget *w, GdkEventButton *ev, App *a)
{
    if (!a->smp || ev->button != 1 || ev->type != GDK_BUTTON_PRESS)
        return FALSE;
    boxes_done(a);
    int which = hit_marker(a, ev->x, ev->y);
    a->pointer_x = ev->x;
    if (which == MARK_LOOP) {
        a->press_pending = TRUE;
        a->press_x = ev->x;
        a->press_frame = (int64_t)llround(x2s(a, ev->x));
    } else if (which != MARK_NONE) {
        begin_drag(a, which, ev->x, ev->state);
    } else {
        set_cursor_pos(a, (int64_t)llround(x2s(a, ev->x)));
    }
    return TRUE;
}

static gboolean wave_release(GtkWidget *w, GdkEventButton *ev, App *a)
{
    if (ev->button == 1) {
        if (a->press_pending) {
            a->press_pending = FALSE;
            set_cursor_pos(a, a->press_frame);
        }
        end_drag(a, FALSE);
        set_hover(a, hit_marker(a, ev->x, ev->y));
    }
    return TRUE;
}

static gboolean wave_motion(GtkWidget *w, GdkEventMotion *ev, App *a)
{
    a->pointer_x = ev->x;
    if (a->press_pending && fabs(ev->x - a->press_x) >= DRAG_START_PX) {
        a->press_pending = FALSE;
        begin_drag(a, MARK_LOOP, a->press_x, ev->state);
    }
    if (a->drag != MARK_NONE) {
        a->shift = (ev->state & GDK_SHIFT_MASK) != 0;
        drag_update(a);
    } else {
        set_hover(a, hit_marker(a, ev->x, ev->y));
    }
    return TRUE;
}

static gboolean wave_leave(GtkWidget *w, GdkEventCrossing *ev, App *a)
{
    if (a->drag == MARK_NONE)
        set_hover(a, MARK_NONE);
    return FALSE;
}

static gboolean wave_scroll(GtkWidget *w, GdkEventScroll *ev, App *a)
{
    if (!a->smp)
        return FALSE;
    double dx, dy;
    scroll_deltas(ev, &dx, &dy);
    if ((ev->state & GDK_SHIFT_MASK) && dx == 0) {
        dx = dy;
        dy = 0;
    }
    if (dy != 0)
        view_zoom_at(a, ev->x, pow(1.3, dy));
    if (dx != 0)
        view_pan(a, dx * 60 * a->spp);
    if (a->drag != MARK_NONE)
        drag_update(a);
    else
        set_hover(a, hit_marker(a, ev->x, ev->y));
    return TRUE;
}

static void overview_goto(App *a, double x)
{
    int W = gtk_widget_get_allocated_width(a->overview);
    double centre = x / W * a->smp->frames;
    a->fit_mode = FALSE;
    a->view_start = centre - wave_w(a) * a->spp / 2;
    view_changed(a);
}

static gboolean overview_press(GtkWidget *w, GdkEventButton *ev, App *a)
{
    if (!a->smp || ev->button != 1)
        return FALSE;
    boxes_done(a);
    a->panning = TRUE;
    overview_goto(a, ev->x);
    return TRUE;
}

static gboolean overview_motion(GtkWidget *w, GdkEventMotion *ev, App *a)
{
    if (a->panning && a->smp)
        overview_goto(a, ev->x);
    return TRUE;
}

static gboolean overview_release(GtkWidget *w, GdkEventButton *ev, App *a)
{
    a->panning = FALSE;
    return TRUE;
}

static gboolean seam_scroll(GtkWidget *w, GdkEventScroll *ev, App *a)
{
    double dx, dy;
    scroll_deltas(ev, &dx, &dy);
    if (dy == 0)
        return FALSE;
    int n = (int)lround(a->seam_half * pow(1.3, dy));
    if (n == a->seam_half)
        n += dy > 0 ? 1 : -1;
    a->seam_half = CLAMP(n, SEAM_MIN, SEAM_MAX);
    gtk_widget_queue_draw(w);
    return TRUE;
}

/* ---------- files ---------- */

static void show_error(App *a, const char *title, const char *detail)
{
    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(a->win), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR,
                                          GTK_BUTTONS_CLOSE, "%s", title);
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

static void add_wav_filters(GtkFileChooser *fc)
{
    GtkFileFilter *f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, "WAV audio");
    gtk_file_filter_add_pattern(f, "*.wav");
    gtk_file_filter_add_pattern(f, "*.WAV");
    gtk_file_filter_add_pattern(f, "*.wave");
    gtk_file_chooser_add_filter(fc, f);
    f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, "All files");
    gtk_file_filter_add_pattern(f, "*");
    gtk_file_chooser_add_filter(fc, f);
}

static gboolean save_as(App *a)
{
    if (!a->smp)
        return FALSE;
    GtkFileChooserNative *fc = gtk_file_chooser_native_new(
        "Save Note With Loop", GTK_WINDOW(a->win), GTK_FILE_CHOOSER_ACTION_SAVE, "_Save", "_Cancel");
    GtkFileChooser *ch = GTK_FILE_CHOOSER(fc);
    gtk_file_chooser_set_do_overwrite_confirmation(ch, TRUE);
    add_wav_filters(ch);

    char *dir = g_path_get_dirname(a->smp->path);
    char *base = g_path_get_basename(a->smp->path);
    gtk_file_chooser_set_current_folder(ch, dir);
    if (a->smp->has_loop) {
        gtk_file_chooser_set_current_name(ch, base);
    } else {
        /* The source has no loop of its own: suggest a new file beside it. */
        char *dot = strrchr(base, '.');
        if (dot && dot != base)
            *dot = 0;
        char *name = g_strdup_printf("%s-loop.wav", base);
        gtk_file_chooser_set_current_name(ch, name);
        g_free(name);
    }
    g_free(dir);
    g_free(base);

    gboolean saved = FALSE;
    if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
        char *path = gtk_file_chooser_get_filename(ch);
        char *err = NULL;
        if (path && sample_save(a->smp, path, a->loop_s, a->loop_e, a->root, a->low, a->high,
                                &err)) {
            free(a->smp->path);
            a->smp->path = strdup(path);
            a->smp->has_loop = true;
            a->smp->has_root = true;
            a->smp->root_note = a->root;
            a->smp->has_keys = a->smp->has_keys || a->low > NOTE_MIN || a->high < NOTE_MAX;
            a->smp->key_low = a->low;
            a->smp->key_high = a->high;
            a->modified = FALSE;
            update_title(a);
            saved = TRUE;
        } else {
            show_error(a, "The note could not be saved", err ? err : "No file name was given.");
        }
        free(err);
        g_free(path);
    }
    g_object_unref(fc);
    return saved;
}

/* TRUE when it is fine to drop the current loop points, root note and key
 * range. */
static gboolean confirm_discard(App *a)
{
    if (!a->smp || !a->modified)
        return TRUE;
    char *base = g_path_get_basename(a->smp->path);
    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(a->win), GTK_DIALOG_MODAL,
                                          GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                                          "Save the loop you set for \u201c%s\u201d?", base);
    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(d),
        "The loop start and end, the root note and the key range are lost unless you save "
        "them.");
    gtk_dialog_add_buttons(GTK_DIALOG(d), "_Discard", GTK_RESPONSE_REJECT, "_Cancel",
                           GTK_RESPONSE_CANCEL, "_Save As\u2026", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
    int r = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    g_free(base);
    if (r == GTK_RESPONSE_REJECT)
        return TRUE;
    if (r == GTK_RESPONSE_ACCEPT)
        return save_as(a);
    return FALSE;
}

static void open_path(App *a, const char *path)
{
    char *err = NULL;
    Sample *s = sample_load(path, &err);
    if (!s) {
        char *base = g_path_get_basename(path);
        char *title = g_strdup_printf("\u201c%s\u201d could not be opened", base);
        show_error(a, title, err ? err : "Unknown error.");
        g_free(title);
        g_free(base);
        free(err);
        return;
    }

    audio_close(a);
    typed_lift_all(a);
    a->mouse_down = FALSE;
    a->mouse_note = a->key_note = -1;
    memset(a->held, 0, sizeof a->held);
    sample_free(a->smp);
    drop_masks(a);
    hide_nudge_readout(a);
    a->smp = s;
    a->drag = a->hover = MARK_NONE;
    a->press_pending = FALSE;
    a->snap_hint = -1;
    a->active = MARK_END;
    a->cursor = 0;
    a->modified = FALSE;

    if (s->has_loop) {
        a->loop_s = s->loop_start;
        a->loop_e = s->loop_end;
    } else {
        sample_default_loop(s, &a->loop_s, &a->loop_e);
    }
    engine_init(&a->eng, s->ch[0], s->ch[1], s->channels, s->frames, s->rate);
    engine_set_loop(&a->eng, a->loop_s, a->loop_e);
    engine_set_loop_on(&a->eng, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->loop_btn)));
    engine_set_fade(&a->eng, fade_want(a));
    engine_set_end_fade(&a->eng, end_want(a));
    keys_init(&a->keys, s->rate);
    release_box_sync(a); /* a tail is as long as this note at most */
    keys_set_release(&a->keys, a->release_fades ? KEYS_FADE : KEYS_PLAY_OUT, release_frames(a));
    keys_set_tail(&a->keys, tail_frames(a));
    a->play_fade = 0;

    /* The key the file says the note was recorded at; or the key nearest to
     * the pitch the note is heard to have, so that the keys play the notes
     * they are named for; or middle C. */
    int root = s->has_root ? s->root_note : note_nearest(sample_pitch(s));
    set_root(a, root < 0 ? ROOT_DEFAULT : root, FALSE);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(a->root_spin), a->root);
    /* The keys the file says it is played on, or all of them. */
    set_bounds(a, s->has_keys ? s->key_low : NOTE_MIN, s->has_keys ? s->key_high : NOTE_MAX, FALSE);
    audio_open(a);
    gtk_label_set_text(GTK_LABEL(a->audio_label), a->audio_note ? a->audio_note : "");
    gtk_widget_set_tooltip_text(a->audio_box, a->audio_note);
    gtk_widget_set_visible(a->audio_box, a->audio_note != NULL);

    sync_play_ui(a, FALSE);
    update_sensitivity(a);
    update_title(a);
    update_loop_label(a);
    update_pos_label(a, 0);
    view_fit(a);
    queue_all(a);
}

static void open_dialog(App *a)
{
    if (!confirm_discard(a))
        return;
    GtkFileChooserNative *fc = gtk_file_chooser_native_new(
        "Open Note", GTK_WINDOW(a->win), GTK_FILE_CHOOSER_ACTION_OPEN, "_Open", "_Cancel");
    add_wav_filters(GTK_FILE_CHOOSER(fc));
    if (a->smp) {
        char *dir = g_path_get_dirname(a->smp->path);
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(fc), dir);
        g_free(dir);
    }
    char *path = NULL;
    if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT)
        path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
    g_object_unref(fc);
    if (path)
        open_path(a, path);
    g_free(path);
}

static void on_drop(GtkWidget *w, GdkDragContext *ctx, gint x, gint y, GtkSelectionData *sel,
                    guint info, guint time, App *a)
{
    gchar **uris = gtk_selection_data_get_uris(sel);
    char *path = uris && uris[0] ? g_filename_from_uri(uris[0], NULL, NULL) : NULL;
    gtk_drag_finish(ctx, path != NULL, FALSE, time);
    if (path && confirm_discard(a))
        open_path(a, path);
    g_free(path);
    g_strfreev(uris);
}

/* ---------- toolbar and window ---------- */

static void on_open(GtkButton *b, App *a) { open_dialog(a); }
static void on_save(GtkButton *b, App *a) { save_as(a); }
static void on_play(GtkButton *b, App *a) { set_playing(a, !a->ui_playing); }
static void on_fit(GtkButton *b, App *a) { view_fit(a); }
static void on_zoom_loop(GtkButton *b, App *a) { view_zoom_loop(a); }
static void on_zoom_in(GtkButton *b, App *a) { view_zoom_at(a, wave_w(a) / 2.0, 0.5); }
static void on_zoom_out(GtkButton *b, App *a) { view_zoom_at(a, wave_w(a) / 2.0, 2.0); }

static void on_loop_toggled(GtkToggleButton *b, App *a)
{
    audio_lock(a);
    engine_set_loop_on(&a->eng, gtk_toggle_button_get_active(b));
    keys_set_loop_on(&a->keys, gtk_toggle_button_get_active(b));
    audio_unlock(a);
}

static gboolean on_key(GtkWidget *w, GdkEventKey *ev, App *a)
{
    gboolean ctrl = (ev->state & GDK_CONTROL_MASK) != 0;
    gboolean shift = (ev->state & GDK_SHIFT_MASK) != 0;
    guint key = gdk_keyval_to_lower(ev->keyval);

    /* A playing key that is down goes on repeating whatever is pressed with
     * it. It is holding its note, and is nothing else meanwhile: with Ctrl
     * come to join it, for a marker nudged to a zero crossing, it must not
     * turn into the editor's key of that letter, which for L would turn
     * looping off under the note it holds. */
    for (int i = 0; i < a->typed_n; i++)
        if (a->typed[i].code == ev->hardware_keycode)
            return TRUE;

    if (ctrl && key == GDK_KEY_o) {
        open_dialog(a);
        return TRUE;
    }
    if (ctrl && key == GDK_KEY_q) {
        gtk_window_close(GTK_WINDOW(a->win));
        return TRUE;
    }
    if (!a->smp)
        return FALSE;
    if (ctrl && key == GDK_KEY_s) {
        save_as(a);
        return TRUE;
    }
    /* The letters and signs are the playing keys, so what else they do in
     * the editor they do with Ctrl. Not with Shift: that is held to place a
     * marker freely, while the keys are played. */
    if (ctrl && !(ev->state & GDK_MOD1_MASK)) {
        switch (key) {
        case GDK_KEY_l:
            gtk_toggle_button_set_active(
                GTK_TOGGLE_BUTTON(a->loop_btn),
                !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->loop_btn)));
            return TRUE;
        case GDK_KEY_f:
            view_fit(a);
            return TRUE;
        case GDK_KEY_z:
            view_zoom_loop(a);
            return TRUE;
        case GDK_KEY_plus:
        case GDK_KEY_equal:
        case GDK_KEY_KP_Add:
            on_zoom_in(NULL, a);
            return TRUE;
        case GDK_KEY_minus:
        case GDK_KEY_underscore:
        case GDK_KEY_KP_Subtract:
            on_zoom_out(NULL, a);
            return TRUE;
        }
    }
    gboolean arrow = key == GDK_KEY_Left || key == GDK_KEY_Right;
    if ((ctrl && !arrow) || (ev->state & GDK_MOD1_MASK))
        return FALSE;

    if (fade_typing(a) || end_typing(a) || release_typing(a)) {
        if (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter || key == GDK_KEY_Tab ||
            key == GDK_KEY_ISO_Left_Tab || key == GDK_KEY_Escape) {
            fade_done(a, key != GDK_KEY_Escape);
            end_done(a, key != GDK_KEY_Escape);
            release_done(a, key != GDK_KEY_Escape);
            return TRUE;
        }
        if (fade_edit_key(ev->keyval))
            return FALSE;
    }
    if (note_box_typing(a)) {
        /* Everything else that is typed there is the name of a note. */
        if (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter || key == GDK_KEY_Tab ||
            key == GDK_KEY_ISO_Left_Tab || key == GDK_KEY_Escape) {
            note_box_done(a, key != GDK_KEY_Escape);
            return TRUE;
        }
        return FALSE;
    }

    /* The playing keys. A key that is held down repeats; the note it began
     * goes on, and is not struck again. They are told by what the key gives
     * with nothing held, so that they play the same with Shift down. */
    guint plain = 0;
    gdk_keymap_translate_keyboard_state(gdk_keymap_get_for_display(gtk_widget_get_display(w)),
                                        ev->hardware_keycode, 0, ev->group, &plain, NULL, NULL,
                                        NULL);
    plain = gdk_keyval_to_lower(plain);
    if (plain && plain < 128 && strchr(TYPED_KEYS, (int)plain)) {
        for (int n = NOTE_MIN; n <= NOTE_MAX; n++) {
            if (a->type_key[n] == (char)plain) {
                typed_press(a, ev->hardware_keycode, n);
                break;
            }
        }
        return TRUE;
    }

    switch (key) {
    case GDK_KEY_Up:
    case GDK_KEY_Down:
        return TRUE; /* or GTK moves the keyboard into the fade box */
    case GDK_KEY_Shift_L:
    case GDK_KEY_Shift_R:
        if (a->drag != MARK_NONE) {
            a->shift = TRUE;
            drag_update(a);
        }
        return FALSE;
    case GDK_KEY_space:
        set_playing(a, !a->ui_playing);
        return TRUE;
    case GDK_KEY_Escape:
        if (a->drag == MARK_NONE)
            return FALSE;
        end_drag(a, TRUE);
        return TRUE;
    case GDK_KEY_Left:
    case GDK_KEY_Right:
        /* A sample at a time, ten with Shift; with Ctrl from one zero
         * crossing to the next, ten of those with Shift. */
        if (a->drag == MARK_NONE)
            nudge_marker(a, key == GDK_KEY_Left ? -1 : 1, shift ? NUDGE_COARSE : 1, ctrl);
        return TRUE;
    case GDK_KEY_Tab:
    case GDK_KEY_ISO_Left_Tab:
        if (a->drag == MARK_NONE) {
            /* Start, End, the whole loop, and round again. */
            a->active = (a->active + (key == GDK_KEY_Tab && !shift ? 1 : 2)) % 3;
            hide_nudge_readout(a);
            gtk_widget_queue_draw(a->wave);
        }
        return TRUE;
    case GDK_KEY_Home:
        set_cursor_pos(a, 0);
        return TRUE;
    case GDK_KEY_Page_Up:
    case GDK_KEY_Page_Down:
        /* The playing keys go up or down an octave; what is held holds. */
        set_type_base(a, a->type_base + (key == GDK_KEY_Page_Up ? 12 : -12));
        return TRUE;
    case GDK_KEY_KP_Add:
        on_zoom_in(NULL, a);
        return TRUE;
    case GDK_KEY_KP_Subtract:
        on_zoom_out(NULL, a);
        return TRUE;
    }
    return FALSE;
}

static gboolean on_key_release(GtkWidget *w, GdkEventKey *ev, App *a)
{
    if ((ev->keyval == GDK_KEY_Shift_L || ev->keyval == GDK_KEY_Shift_R) && a->drag != MARK_NONE) {
        a->shift = FALSE;
        drag_update(a);
    }
    return typed_lift(a, ev->hardware_keycode);
}

/* A key that is down when the window loses the keyboard is never seen to
 * come up. */
static gboolean on_focus_out(GtkWidget *w, GdkEventFocus *ev, App *a)
{
    typed_lift_all(a);
    return FALSE;
}

static gboolean on_delete(GtkWidget *w, GdkEvent *ev, App *a)
{
    return !confirm_discard(a);
}

static void on_destroy(GtkWidget *w, App *a)
{
    audio_close(a);
    gtk_main_quit();
}

static void on_wave_resize(GtkWidget *w, GdkRectangle *r, App *a)
{
    view_clamp(a);
}

static GtkWidget *tool_button(const char *icon, const char *label, const char *tip,
                              GCallback cb, App *a)
{
    GtkWidget *b = label ? gtk_button_new_with_label(label)
                         : gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(b, tip);
    gtk_widget_set_can_focus(b, FALSE);
    g_signal_connect(b, "clicked", cb, a);
    return b;
}

static GtkWidget *separator(void)
{
    GtkWidget *s = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_margin_start(s, 4);
    gtk_widget_set_margin_end(s, 4);
    return s;
}

static GtkWidget *canvas(App *a, int height, GCallback draw)
{
    GtkWidget *d = gtk_drawing_area_new();
    gtk_widget_set_size_request(d, -1, height);
    gtk_widget_add_events(d, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                 GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK |
                                 GDK_SMOOTH_SCROLL_MASK | GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect(d, "draw", draw, a);
    return d;
}

static void build_ui(App *a)
{
    a->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(a->win), 1180, 640 + KEYBOARD_H);
    g_signal_connect(a->win, "delete-event", G_CALLBACK(on_delete), a);
    g_signal_connect(a->win, "destroy", G_CALLBACK(on_destroy), a);
    g_signal_connect(a->win, "key-press-event", G_CALLBACK(on_key), a);
    g_signal_connect(a->win, "key-release-event", G_CALLBACK(on_key_release), a);
    g_signal_connect(a->win, "focus-out-event", G_CALLBACK(on_focus_out), a);
    gtk_drag_dest_set(a->win, GTK_DEST_DEFAULT_ALL, NULL, 0, GDK_ACTION_COPY);
    gtk_drag_dest_add_uri_targets(a->win);
    g_signal_connect(a->win, "drag-data-received", G_CALLBACK(on_drop), a);

    /* Make it plain at a glance whether looping is on. */
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css,
        "button.loop-toggle:checked, button.release-toggle:checked { color: #8fd3ff;"
        " border-color: #3f729b; background-image: none; background-color: #1b2c3b; }"
        "button.release-toggle { padding-left: 6px; padding-right: 6px; }", -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(a->win), root);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    g_object_set(bar, "margin", 8, NULL);
    gtk_box_pack_start(GTK_BOX(root), bar, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(bar), tool_button(NULL, "Open\u2026", "Open a WAV file (Ctrl+O)",
                                                 G_CALLBACK(on_open), a), FALSE, FALSE, 0);
    a->save_btn = tool_button(NULL, "Save As\u2026",
                              "Save the note with its loop points to a WAV file (Ctrl+S)",
                              G_CALLBACK(on_save), a);
    gtk_box_pack_start(GTK_BOX(bar), a->save_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), separator(), FALSE, FALSE, 0);

    a->play_btn = gtk_button_new();
    GtkWidget *pb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    a->play_img = gtk_image_new_from_icon_name("media-playback-start-symbolic", GTK_ICON_SIZE_BUTTON);
    a->play_lbl = gtk_label_new("Play");
    gtk_label_set_width_chars(GTK_LABEL(a->play_lbl), 4);
    gtk_box_pack_start(GTK_BOX(pb), a->play_img, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(pb), a->play_lbl, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(a->play_btn), pb);
    gtk_widget_set_tooltip_text(a->play_btn, "Play the note from the playhead, or stop (Space)");
    gtk_widget_set_can_focus(a->play_btn, FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->play_btn), "suggested-action");
    g_signal_connect(a->play_btn, "clicked", G_CALLBACK(on_play), a);
    gtk_box_pack_start(GTK_BOX(bar), a->play_btn, FALSE, FALSE, 0);

    a->loop_btn = gtk_toggle_button_new();
    GtkWidget *lb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(lb), gtk_image_new_from_icon_name("media-playlist-repeat-symbolic",
                                                                 GTK_ICON_SIZE_BUTTON),
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(lb), gtk_label_new("Loop"), FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(a->loop_btn), lb);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->loop_btn), "loop-toggle");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->loop_btn), TRUE);
    gtk_widget_set_tooltip_text(a->loop_btn,
                                "Keep repeating between the loop markers. Turn off to let the "
                                "note play out to its end, where the end fade takes it down "
                                "(Ctrl+L)");
    gtk_widget_set_can_focus(a->loop_btn, FALSE);
    g_signal_connect(a->loop_btn, "toggled", G_CALLBACK(on_loop_toggled), a);
    gtk_box_pack_start(GTK_BOX(bar), a->loop_btn, FALSE, FALSE, 0);

    /* The end fade, beside the switch that lets the note run on to its end. */
    GtkWidget *end_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_start(end_box, 6);
    a->end_spin = gtk_spin_button_new_with_range(0, FADE_MAX_MS, 1);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(a->end_spin), 1);
    gtk_spin_button_set_increments(GTK_SPIN_BUTTON(a->end_spin), 1, 10);
    gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(a->end_spin), TRUE);
    gtk_entry_set_width_chars(GTK_ENTRY(a->end_spin), 5);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(a->end_spin), a->end_ms);
    gtk_widget_set_tooltip_text(end_box,
                                "How long the end of the recording takes to fade out, in "
                                "milliseconds, when the note runs on to its end instead of "
                                "coming round: with Loop off, under Play or a held key, and "
                                "for a key let go to play out, where it ends with the tail if "
                                "one is set. It keeps a recording that stops short, or a tail "
                                "that does, from ending on a click. The lighter stretch at the end "
                                "of the waveform is what it fades. 0 plays the end as "
                                "recorded. It is a length of its own: the loop fade, set under "
                                "the waveform, is not changed by it and does not change it, "
                                "and a loop that comes round is never touched by it. It is "
                                "part of playback here and is not written to saved files");
    g_signal_connect(a->end_spin, "value-changed", G_CALLBACK(on_end_changed), a);
    g_signal_connect(a->end_spin, "button-press-event", G_CALLBACK(box_press), a);
    g_signal_connect(a->end_spin, "button-release-event", G_CALLBACK(box_release), a);
    g_signal_connect(a->end_spin, "scroll-event", G_CALLBACK(end_scroll), a);
    GtkWidget *end_name = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(end_name), "<b>End fade</b>");
    gtk_box_pack_start(GTK_BOX(end_box), end_name, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(end_box), a->end_spin, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(end_box), gtk_label_new("ms"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), end_box, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), separator(), FALSE, FALSE, 0);

    a->snap_btn = gtk_check_button_new_with_label("Snap to zero crossings");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->snap_btn), TRUE);
    gtk_widget_set_tooltip_text(a->snap_btn,
                                "Dragged markers are pulled to nearby points where the wave "
                                "crosses zero going up, which avoids clicks. A faint tick shows "
                                "the point the marker will land on. Hold Shift while dragging "
                                "to place a marker freely. The arrow keys are not pulled: they "
                                "move a marker one sample at a time, ten with Shift, and to the "
                                "next crossing with Ctrl. Tab chooses what they move: the start "
                                "marker, the end marker, or the whole loop at the length it has");
    gtk_widget_set_can_focus(a->snap_btn, FALSE);
    gtk_box_pack_start(GTK_BOX(bar), a->snap_btn, FALSE, FALSE, 0);

    /* Says so when the note cannot be heard, in whatever room the bar has;
     * where that is too little for the words, the sign still shows. */
    a->audio_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    a->audio_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(a->audio_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(a->audio_label), 1);
    gtk_label_set_xalign(GTK_LABEL(a->audio_label), 0.0);
    gtk_box_pack_start(GTK_BOX(a->audio_box),
                       gtk_image_new_from_icon_name("audio-volume-muted-symbolic",
                                                    GTK_ICON_SIZE_BUTTON), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(a->audio_box), a->audio_label, TRUE, TRUE, 0);
    gtk_widget_set_margin_start(a->audio_box, 8);
    gtk_widget_show_all(a->audio_box);
    gtk_widget_set_no_show_all(a->audio_box, TRUE);
    gtk_widget_hide(a->audio_box);
    gtk_box_pack_start(GTK_BOX(bar), a->audio_box, TRUE, TRUE, 0);

    a->zoom_loop_btn = tool_button(NULL, "Zoom to Loop", "Show the loop (Ctrl+Z)",
                                   G_CALLBACK(on_zoom_loop), a);
    a->fit_btn = tool_button(NULL, "Show All", "Show the whole note (Ctrl+F)",
                             G_CALLBACK(on_fit), a);
    a->zoom_in_btn = tool_button("zoom-in-symbolic", NULL, "Zoom in (Ctrl and +, or scroll up)",
                                 G_CALLBACK(on_zoom_in), a);
    a->zoom_out_btn = tool_button("zoom-out-symbolic", NULL, "Zoom out (Ctrl and -, or scroll down)",
                                  G_CALLBACK(on_zoom_out), a);
    gtk_box_pack_end(GTK_BOX(bar), a->zoom_loop_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bar), a->fit_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bar), a->zoom_in_btn, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bar), a->zoom_out_btn, FALSE, FALSE, 0);

    a->overview = canvas(a, 44, G_CALLBACK(overview_draw));
    gtk_widget_set_tooltip_text(a->overview, "The whole note. Click or drag to move the view");
    g_signal_connect(a->overview, "button-press-event", G_CALLBACK(overview_press), a);
    g_signal_connect(a->overview, "motion-notify-event", G_CALLBACK(overview_motion), a);
    g_signal_connect(a->overview, "button-release-event", G_CALLBACK(overview_release), a);
    gtk_box_pack_start(GTK_BOX(root), a->overview, FALSE, FALSE, 0);

    a->wave = canvas(a, 220, G_CALLBACK(wave_draw));
    g_signal_connect(a->wave, "button-press-event", G_CALLBACK(wave_press), a);
    g_signal_connect(a->wave, "button-release-event", G_CALLBACK(wave_release), a);
    g_signal_connect(a->wave, "motion-notify-event", G_CALLBACK(wave_motion), a);
    g_signal_connect(a->wave, "leave-notify-event", G_CALLBACK(wave_leave), a);
    g_signal_connect(a->wave, "scroll-event", G_CALLBACK(wave_scroll), a);
    g_signal_connect(a->wave, "size-allocate", G_CALLBACK(on_wave_resize), a);
    gtk_box_pack_start(GTK_BOX(root), a->wave, TRUE, TRUE, 0);

    GtkWidget *info = a->info = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    g_object_set(info, "margin", 8, "margin-top", 4, "margin-bottom", 4, NULL);
    a->loop_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(a->loop_label), PANGO_ELLIPSIZE_END);

    /* The loop fade, set here beside the other figures of the loop. */
    GtkWidget *fade_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_start(fade_box, 12);
    GtkWidget *fade_name = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(fade_name), "<span foreground='#c799ff'><b>Fade</b></span>");
    a->fade_spin = gtk_spin_button_new_with_range(0, FADE_MAX_MS, 1);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(a->fade_spin), 1);
    gtk_spin_button_set_increments(GTK_SPIN_BUTTON(a->fade_spin), 1, 10);
    gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(a->fade_spin), TRUE);
    gtk_entry_set_width_chars(GTK_ENTRY(a->fade_spin), 6);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(a->fade_spin), a->fade_ms);
    gtk_widget_set_tooltip_text(fade_box,
                                "How long the end of the loop takes to fade into the loop "
                                "start, in milliseconds, so that the note comes back round "
                                "without a click. The shaded part of the waveform is where "
                                "they blend; their levels are set so that the level of the "
                                "note holds through it. 0 turns the fade off. The fade can be "
                                "no longer "
                                "than the loop, nor than the note before the loop start. It is "
                                "part of playback here and is not written to saved files");
    g_signal_connect(a->fade_spin, "value-changed", G_CALLBACK(on_fade_changed), a);
    g_signal_connect(a->fade_spin, "button-press-event", G_CALLBACK(box_press), a);
    g_signal_connect(a->fade_spin, "button-release-event", G_CALLBACK(box_release), a);
    g_signal_connect(a->fade_spin, "scroll-event", G_CALLBACK(fade_scroll), a);
    /* Takes the room left over, so that it never squeezes the loop figures
     * or moves the fade box when it appears. */
    a->fade_note = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(a->fade_note), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(a->fade_note), 1);
    gtk_label_set_xalign(GTK_LABEL(a->fade_note), 0.0);
    PangoAttrList *small = pango_attr_list_new(); /* two lines fit in the row */
    pango_attr_list_insert(small, pango_attr_scale_new(0.85));
    gtk_label_set_attributes(GTK_LABEL(a->fade_note), small);
    pango_attr_list_unref(small);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->fade_note), "dim-label");
    gtk_box_pack_start(GTK_BOX(fade_box), fade_name, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fade_box), a->fade_spin, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fade_box), gtk_label_new("ms"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fade_box), a->fade_note, TRUE, TRUE, 0);
    a->pos_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(a->pos_label), PANGO_ELLIPSIZE_START);
    gtk_label_set_xalign(GTK_LABEL(a->pos_label), 1.0);
    gtk_box_pack_start(GTK_BOX(info), a->loop_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(info), fade_box, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(info), a->pos_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(root), info, FALSE, FALSE, 0);

    a->seam = canvas(a, 150, G_CALLBACK(seam_draw));
    gtk_widget_set_tooltip_text(a->seam,
                                "How the end of the loop runs into its start. The faint lines "
                                "show what the recording did next; when both lines overlap the "
                                "loop repeats cleanly. With a fade, the violet line is what is "
                                "played: the end of the loop giving way to the sound before the "
                                "loop start. Scroll to zoom.\n\n"
                                "Match compares the recording leading up to the loop end with "
                                "the recording leading up to the loop start, sample by sample, "
                                "over the length of the fade (10 ms at least). At 100% they "
                                "are the same wave. It measures the recording, so the fade "
                                "does not hide a poor match.\n\n"
                                "Pitch is how far the held loop is from the pitch of the note "
                                "as recorded, in cents. A loop goes round once in its length, "
                                "so it is flat when it is longer than a whole number of cycles "
                                "of the note and sharp when it is shorter: move the loop end "
                                "earlier, or the loop start later, when it is flat. A dash "
                                "means the two ends of the loop are not the same wave.");
    g_signal_connect(a->seam, "scroll-event", G_CALLBACK(seam_scroll), a);
    gtk_box_pack_start(GTK_BOX(root), a->seam, FALSE, FALSE, 0);

    /* The keyboard along the bottom, with the root note and the keys that
     * play set beside it. */
    a->keys_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *side = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(side), 8);
    gtk_grid_set_row_spacing(GTK_GRID(side), 3);
    g_object_set(side, "margin", 8, "margin-top", 6, "margin-bottom", 6, NULL);
    gtk_widget_set_valign(side, GTK_ALIGN_CENTER);
    const char *root_tip =
        "The key that plays the note as it was recorded. Every other key plays it higher or "
        "lower by as many semitones as it is from this one, the loop and its fade with it. "
        "Use \u2212 and +, scroll, or click the note and type one, such as G3, F#2 or Bb4, "
        "then Enter. A newly opened note has the root its file names, or else the key "
        "nearest to the pitch it is heard to have. The root is saved with the loop, where "
        "samplers read it";
    const char *low_tip =
        "The lowest key that plays. The keys below it are dimmed and silent, to the mouse and "
        "to the computer keyboard. Use \u2212 and +, scroll, or click the note and type one, "
        "then Enter; it goes no higher than the high key. The low and high keys are saved "
        "with the loop, where samplers read them";
    const char *high_tip =
        "The highest key that plays. The keys above it are dimmed and silent, to the mouse "
        "and to the computer keyboard. Use \u2212 and +, scroll, or click the note and type "
        "one, then Enter; it goes no lower than the low key. The low and high keys are saved "
        "with the loop, where samplers read them";
    struct {
        const char *title, *tip;
        GtkWidget **spin;
        int value;
        GCallback changed;
    } boxes[] = {
        {"<span foreground='#8fd3ff'><b>Root note</b></span>", root_tip, &a->root_spin, a->root,
         G_CALLBACK(on_root_changed)},
        {"<b>Low key</b>", low_tip, &a->low_spin, a->low, G_CALLBACK(on_bound_changed)},
        {"<b>High key</b>", high_tip, &a->high_spin, a->high, G_CALLBACK(on_bound_changed)},
    };
    for (int i = 0; i < (int)G_N_ELEMENTS(boxes); i++) {
        GtkWidget *title = gtk_label_new(NULL);
        gtk_label_set_markup(GTK_LABEL(title), boxes[i].title);
        gtk_label_set_xalign(GTK_LABEL(title), 0.0);
        GtkWidget *spin = gtk_spin_button_new_with_range(NOTE_MIN, NOTE_MAX, 1);
        gtk_spin_button_set_increments(GTK_SPIN_BUTTON(spin), 1, 12);
        gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(spin), FALSE); /* it holds a note's name */
        gtk_spin_button_set_update_policy(GTK_SPIN_BUTTON(spin), GTK_UPDATE_IF_VALID);
        gtk_entry_set_width_chars(GTK_ENTRY(spin), 4);
        g_signal_connect(spin, "output", G_CALLBACK(note_box_output), a);
        g_signal_connect(spin, "input", G_CALLBACK(note_box_input), a);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), boxes[i].value);
        g_signal_connect(spin, "value-changed", boxes[i].changed, a);
        g_signal_connect(spin, "button-press-event", G_CALLBACK(box_press), a);
        g_signal_connect(spin, "button-release-event", G_CALLBACK(box_release), a);
        g_signal_connect(spin, "scroll-event", G_CALLBACK(note_box_scroll), a);
        gtk_widget_set_tooltip_text(title, boxes[i].tip);
        gtk_widget_set_tooltip_text(spin, boxes[i].tip);
        gtk_grid_attach(GTK_GRID(side), title, 0, i, 1, 1);
        gtk_grid_attach(GTK_GRID(side), spin, 1, i, 1, 1);
        *boxes[i].spin = spin;
    }
    /* What a note does once its key is let go. */
    int row = G_N_ELEMENTS(boxes);
    const char *release_tip =
        "What a note does once its key is let go.\n\n"
        "Play out: it leaves its loop and plays on from where the playhead is, through the "
        "rest of the note as it was recorded, its release, to the end, or for as much of "
        "it as the tail under this is set to. Let go while the loop is fading, it plays on "
        "from the end of the loop. Press the key again meanwhile and the note starts again "
        "from its attack.\n\n"
        "Fade: it dies away where it is, still going round its loop, over the fade length. "
        "Switching to Fade also fades the notes that are playing out.\n\n"
        "This is part of playing the keys here and is not written to saved files";
    GtkWidget *release_name = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(release_name), "<b>Release</b>");
    gtk_label_set_xalign(GTK_LABEL(release_name), 0.0);
    GtkWidget *release_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(release_box), "linked");
    a->release_out = gtk_radio_button_new_with_label(NULL, "Play out");
    a->release_fade = gtk_radio_button_new_with_label_from_widget(
        GTK_RADIO_BUTTON(a->release_out), "Fade");
    GtkWidget *modes[] = {a->release_out, a->release_fade};
    for (int i = 0; i < 2; i++) {
        gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(modes[i]), FALSE); /* drawn as buttons */
        gtk_widget_set_can_focus(modes[i], FALSE);
        gtk_style_context_add_class(gtk_widget_get_style_context(modes[i]), "release-toggle");
        gtk_widget_set_tooltip_text(modes[i], release_tip);
        gtk_box_pack_start(GTK_BOX(release_box), modes[i], TRUE, TRUE, 0);
    }
    gtk_toggle_button_set_active(
        GTK_TOGGLE_BUTTON(a->release_fades ? a->release_fade : a->release_out), TRUE);
    gtk_widget_set_tooltip_text(release_name, release_tip);
    gtk_grid_attach(GTK_GRID(side), release_name, 0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(side), release_box, 1, row, 1, 1);
    row++;

    a->release_title = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(a->release_title), 0.0);
    a->release_spin = gtk_spin_button_new_with_range(0, RELEASE_MAX_MS, 1);
    gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(a->release_spin), FALSE); /* it can read "all" */
    gtk_spin_button_set_update_policy(GTK_SPIN_BUTTON(a->release_spin), GTK_UPDATE_IF_VALID);
    gtk_entry_set_width_chars(GTK_ENTRY(a->release_spin), 4);
    g_signal_connect(a->release_spin, "output", G_CALLBACK(release_box_output), a);
    g_signal_connect(a->release_spin, "input", G_CALLBACK(release_box_input), a);
    g_signal_connect(a->release_spin, "value-changed", G_CALLBACK(on_release_changed), a);
    g_signal_connect(a->release_spin, "button-press-event", G_CALLBACK(box_press), a);
    g_signal_connect(a->release_spin, "button-release-event", G_CALLBACK(box_release), a);
    g_signal_connect(a->release_spin, "scroll-event", G_CALLBACK(release_scroll), a);
    release_box_sync(a);
    g_signal_connect(a->release_fade, "toggled", G_CALLBACK(on_release_toggled), a);
    gtk_grid_attach(GTK_GRID(side), a->release_title, 0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(side), a->release_spin, 1, row, 1, 1);
    row++;

    a->keys_note = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(a->keys_note), 0.0);
    small = pango_attr_list_new();
    pango_attr_list_insert(small, pango_attr_scale_new(0.85));
    gtk_label_set_attributes(GTK_LABEL(a->keys_note), small);
    pango_attr_list_unref(small);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->keys_note), "dim-label");
    gtk_widget_set_tooltip_text(a->keys_note,
                                "Press a key with the mouse, or with the computer keyboard, "
                                "which reaches from an octave below the root to two octaves "
                                "above it: the row from Z and then the row from Q play the "
                                "white keys, and the row above each plays the black keys "
                                "between them. The root is on the comma, or on K when it is a "
                                "black key. What is shown on a key is the computer key that "
                                "plays it. Page Up and Page Down move them an octave. The note "
                                "sounds from its attack and holds in its loop for as long as "
                                "the key is down, with Shift held or not; let go, it does as "
                                "Release has it. Ctrl+Z, Ctrl+F and "
                                "Ctrl+L zoom to the loop, show the whole note and turn looping "
                                "on or off");
    gtk_grid_attach(GTK_GRID(side), a->keys_note, 0, row, 2, 1);
    gtk_box_pack_start(GTK_BOX(a->keys_box), side, FALSE, FALSE, 0);

    a->keyboard = canvas(a, KEYBOARD_H, G_CALLBACK(keys_draw));
    g_signal_connect(a->keyboard, "button-press-event", G_CALLBACK(keys_press), a);
    g_signal_connect(a->keyboard, "button-release-event", G_CALLBACK(keys_release), a);
    g_signal_connect(a->keyboard, "motion-notify-event", G_CALLBACK(keys_motion), a);
    g_signal_connect(a->keyboard, "size-allocate", G_CALLBACK(on_keys_resize), a);
    gtk_box_pack_start(GTK_BOX(a->keys_box), a->keyboard, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), a->keys_box, FALSE, FALSE, 0);
}

/* Optional snapshot of the editor state for automated tests. */
static gboolean write_state(gpointer ud)
{
    App *a = ud;
    int wx = 0, wy = 0;
    gtk_widget_translate_coordinates(a->wave, a->win, 0, 0, &wx, &wy);
    int64_t pos = 0, wrap_at = 0, blend = 0, blend_into = 0, note_pos = 0;
    gboolean playing = FALSE;
    int voices = 0, key_note = -1;
    GString *notes = g_string_new("[");
    audio_lock(a);
    if (a->smp) {
        pos = a->eng.pos;
        playing = a->eng.playing;
        wrap_at = a->eng.wrap_at;
        read_pass(a);
        blend = a->play_fade;
        blend_into = a->play_into;
        const Voice *key = keys_newest(&a->keys);
        voices = keys_sounding(&a->keys);
        key_note = key ? key->note : -1;
        note_pos = key ? key->eng.pos : 0;
        /* Every note sounding from the keys: its key, what it is doing, and
         * where its playhead is. */
        static const char *const phases[] = {"held", "out", "fade"};
        for (int i = 0; i < KEYS_SLOTS; i++) {
            const Voice *v = &a->keys.v[i];
            if (v->on)
                g_string_append_printf(notes, "%s[%d, \"%s\", %" G_GINT64_FORMAT "]",
                                       notes->len > 1 ? ", " : "", v->note,
                                       v->cut_len ? "cut" : phases[voice_phase(v)], v->eng.pos);
        }
    }
    audio_unlock(a);
    g_string_append(notes, "]");

    /* The keyboard: each key with its name, where it is in the window, and
     * the computer key shown on it. */
    GtkAllocation kb, rb, lb, hb, ob, db, nb, eb;
    gtk_widget_get_allocation(a->end_spin, &eb);
    gtk_widget_translate_coordinates(a->end_spin, a->win, 0, 0, &eb.x, &eb.y);
    char em[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(em, sizeof em, "%.3f", a->end_ms);
    gtk_widget_get_allocation(a->release_out, &ob);
    gtk_widget_translate_coordinates(a->release_out, a->win, 0, 0, &ob.x, &ob.y);
    gtk_widget_get_allocation(a->release_fade, &db);
    gtk_widget_translate_coordinates(a->release_fade, a->win, 0, 0, &db.x, &db.y);
    gtk_widget_get_allocation(a->release_spin, &nb);
    gtk_widget_translate_coordinates(a->release_spin, a->win, 0, 0, &nb.x, &nb.y);
    static const char *const shown[] = {"held", "out", "fade"};
    char *release = g_strdup_printf(
        "\"release\": \"%s\", \"release_ms\": %d, \"release_text\": \"%s\", "
        "\"release_out_box\": [%d, %d, %d, %d], \"release_fade_box\": [%d, %d, %d, %d], "
        "\"release_box\": [%d, %d, %d, %d], \"release_typing\": %s, "
        "\"release_title\": \"%s\", \"tail_ms\": %d, \"shown_phase\": \"%s\", "
        "\"shown_pos\": %" G_GINT64_FORMAT ", \"notes\": %s, "
        "\"end_ms\": %s, \"end_frames\": %" G_GINT64_FORMAT ", "
        "\"end_box\": [%d, %d, %d, %d], \"end_typing\": %s, \"loop_on\": %s",
        a->release_fades ? "fade" : "out", (int)a->release_ms,
        gtk_entry_get_text(GTK_ENTRY(a->release_spin)),
        ob.x, ob.y, ob.width, ob.height, db.x, db.y, db.width, db.height,
        nb.x, nb.y, nb.width, nb.height, release_typing(a) ? "true" : "false",
        gtk_label_get_text(GTK_LABEL(a->release_title)), a->tail_all ? -1 : (int)a->tail_ms,
        a->key_note >= 0 ? shown[a->key_phase] : "", a->play_pos, notes->str,
        em, a->smp ? end_want(a) : 0, eb.x, eb.y, eb.width, eb.height,
        end_typing(a) ? "true" : "false",
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->loop_btn)) ? "true" : "false");
    g_string_free(notes, TRUE);
    gtk_widget_get_allocation(a->keyboard, &kb);
    gtk_widget_translate_coordinates(a->keyboard, a->win, 0, 0, &kb.x, &kb.y);
    gtk_widget_get_allocation(a->root_spin, &rb);
    gtk_widget_translate_coordinates(a->root_spin, a->win, 0, 0, &rb.x, &rb.y);
    gtk_widget_get_allocation(a->low_spin, &lb);
    gtk_widget_translate_coordinates(a->low_spin, a->win, 0, 0, &lb.x, &lb.y);
    gtk_widget_get_allocation(a->high_spin, &hb);
    gtk_widget_translate_coordinates(a->high_spin, a->win, 0, 0, &hb.x, &hb.y);
    GString *keys = g_string_new("["), *held = g_string_new("["), *dim = g_string_new("[");
    int key_lo = 0, key_hi = -1;
    if (a->smp)
        key_range(a, &key_lo, &key_hi);
    for (int n = key_lo; n <= key_hi; n++) {
        double r[4];
        char name[8], hint = key_hint(a, n);
        key_rect(a, n, r);
        note_name(n, name, sizeof name);
        g_string_append_printf(keys, "%s[%d, \"%s\", %d, %d, %d, %d, \"%.1s\"]",
                               n > key_lo ? ", " : "", n, name, kb.x + (int)r[0], kb.y + (int)r[1],
                               (int)r[2], (int)r[3], &hint);
        if (a->held[n])
            g_string_append_printf(held, "%s%d", held->len > 1 ? ", " : "", n);
        if (!note_plays(a, n))
            g_string_append_printf(dim, "%s%d", dim->len > 1 ? ", " : "", n);
    }
    g_string_append(keys, "]");
    g_string_append(held, "]");
    g_string_append(dim, "]");
    char root_name[8], low_name[8], high_name[8], keys_note[96];
    note_name(a->root, root_name, sizeof root_name);
    note_name(a->low, low_name, sizeof low_name);
    note_name(a->high, high_name, sizeof high_name);
    g_strlcpy(keys_note, gtk_label_get_text(GTK_LABEL(a->keys_note)), sizeof keys_note);
    g_strdelimit(keys_note, "\n", ' ');
    GtkAllocation fb;
    gtk_widget_get_allocation(a->fade_spin, &fb);
    gtk_widget_translate_coordinates(a->fade_spin, a->win, 0, 0, &fb.x, &fb.y);
    char fm[G_ASCII_DTOSTR_BUF_SIZE], fl[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(fm, sizeof fm, "%.3f", a->fade_ms);
    g_ascii_formatd(fl, sizeof fl, "%.6f", a->smp ? a->fade_like : 1.0);
    char note[80];
    g_strlcpy(note, gtk_label_get_text(GTK_LABEL(a->fade_note)), sizeof note);
    g_strdelimit(note, "\n", ' ');
    /* JSON needs a decimal point whatever the locale. */
    char vs[G_ASCII_DTOSTR_BUF_SIZE], sp[G_ASCII_DTOSTR_BUF_SIZE], readout[64] = "";
    g_ascii_formatd(vs, sizeof vs, "%.6f", a->view_start);
    g_ascii_formatd(sp, sizeof sp, "%.9f", a->spp);
    double box[4] = {0, 0, 0, 0};
    char shown_match[32] = "", shown_pitch[48] = "", mt[G_ASCII_DTOSTR_BUF_SIZE];
    char pc[G_ASCII_DTOSTR_BUF_SIZE] = "null";
    PangoLayout *layout = drag_readout_layout(a, box);
    if (layout) {
        /* As laid out for drawing: the loop figures, the match, the pitch. */
        char **lines = g_strsplit(pango_layout_get_text(layout), "\n", 3);
        guint n = g_strv_length(lines);
        g_strlcpy(readout, n > 0 ? lines[0] : "", sizeof readout);
        g_strlcpy(shown_match, n > 1 ? lines[1] : "", sizeof shown_match);
        g_strlcpy(shown_pitch, n > 2 ? lines[2] : "", sizeof shown_pitch);
        g_strfreev(lines);
        g_object_unref(layout);
    }
    if (a->smp && a->pitch_known)
        g_ascii_formatd(pc, sizeof pc, "%.6f", a->pitch_cents);
    g_ascii_formatd(mt, sizeof mt, "%.9f", a->smp ? a->match : -1.0);
    char *json = g_strdup_printf(
        "{\"loaded\": %s, \"frames\": %" G_GINT64_FORMAT ", \"rate\": %d, "
        "\"loop_start\": %" G_GINT64_FORMAT ", \"loop_end\": %" G_GINT64_FORMAT ", "
        "\"playing\": %s, \"pos\": %" G_GINT64_FORMAT ", \"wrap_at\": %" G_GINT64_FORMAT ", "
        "\"cursor\": %" G_GINT64_FORMAT ", "
        "\"modified\": %s, \"active\": \"%s\", \"snap_hint\": %" G_GINT64_FORMAT ", "
        "\"readout\": \"%s\", \"readout_box\": [%d, %d, %d, %d], "
        "\"readout_match\": \"%s\", \"readout_pitch\": \"%s\", \"pitch\": %s, "
        "\"match\": %s, \"match_span\": %" G_GINT64_FORMAT ", "
        "\"fade_ms\": %s, \"fade_frames\": %" G_GINT64_FORMAT ", "
        "\"fade_lag\": %" G_GINT64_FORMAT ", \"fade_like\": %s, \"fade_note\": \"%s\", "
        "\"blend\": [%" G_GINT64_FORMAT ", %" G_GINT64_FORMAT "], "
        "\"fade_box\": [%d, %d, %d, %d], \"fade_typing\": %s, "
        "\"view_start\": %s, \"spp\": %s, "
        "\"wave\": [%d, %d, %d, %d], \"audio\": \"%s\", "
        "\"root\": %d, \"root_name\": \"%s\", \"root_box\": [%d, %d, %d, %d], "
        "\"root_typing\": %s, \"type_base\": %d, \"keyboard\": [%d, %d, %d, %d], "
        "\"low\": %d, \"low_name\": \"%s\", \"low_box\": [%d, %d, %d, %d], "
        "\"low_typing\": %s, "
        "\"high\": %d, \"high_name\": \"%s\", \"high_box\": [%d, %d, %d, %d], "
        "\"high_typing\": %s, \"dim\": %s, \"keys_note\": \"%s\", "
        "\"keys\": %s, \"held\": %s, \"voices\": %d, \"note\": %d, "
        "\"note_pos\": %" G_GINT64_FORMAT ", \"shown_note\": %d, \"status\": \"%s\", "
        "%s}\n",
        a->smp ? "true" : "false", a->smp ? a->smp->frames : 0, a->smp ? a->smp->rate : 0,
        a->loop_s, a->loop_e, playing ? "true" : "false", pos, wrap_at, a->cursor,
        a->modified ? "true" : "false",
        a->active == MARK_START ? "start" : a->active == MARK_END ? "end" : "loop",
        a->snap_hint, readout,
        (int)box[0], (int)box[1], (int)box[2], (int)box[3],
        shown_match, shown_pitch, pc, mt, a->smp ? match_span(a) : 0,
        fm, a->smp ? fade_frames(a) : 0, a->smp ? a->fade_lag : 0, fl, note, blend, blend_into,
        fb.x, fb.y, fb.width, fb.height, fade_typing(a) ? "true" : "false",
        vs, sp, wx, wy, wave_w(a), wave_h(a),
        SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "",
        a->root, root_name, rb.x, rb.y, rb.width, rb.height,
        box_typing(a, a->root_spin) ? "true" : "false",
        a->type_base, kb.x, kb.y, kb.width, kb.height,
        a->low, low_name, lb.x, lb.y, lb.width, lb.height,
        box_typing(a, a->low_spin) ? "true" : "false",
        a->high, high_name, hb.x, hb.y, hb.width, hb.height,
        box_typing(a, a->high_spin) ? "true" : "false", dim->str, keys_note,
        keys->str, held->str, voices, key_note,
        note_pos, a->key_note, gtk_label_get_text(GTK_LABEL(a->pos_label)), release);
    g_free(release);
    g_string_free(keys, TRUE);
    g_string_free(held, TRUE);
    g_string_free(dim, TRUE);
    char *tmp = g_strconcat(a->state_file, ".tmp", NULL);
    if (g_file_set_contents(tmp, json, -1, NULL))
        g_rename(tmp, a->state_file);
    g_free(tmp);
    g_free(json);
    return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv)
{
    static App app;
    App *a = &app;
    a->active = MARK_END;
    a->hover = a->drag = MARK_NONE;
    a->snap_hint = -1;
    a->spp = 1;
    a->seam_half = 160;
    a->fade_ms = FADE_DEFAULT_MS;
    a->root = ROOT_DEFAULT;
    a->low = NOTE_MIN;
    a->high = NOTE_MAX;
    a->type_base = ROOT_DEFAULT - 12;
    a->mouse_note = a->key_note = -1;
    a->release_ms = RELEASE_DEFAULT_MS;
    a->tail_all = TRUE;
    a->end_ms = END_DEFAULT_MS;

    gtk_init(&argc, &argv);
    if (argc > 2 || (argc == 2 && argv[1][0] == '-')) {
        g_printerr("Usage: %s [note.wav]\n", argv[0]);
        return argc == 2 && !strcmp(argv[1], "--help") ? 0 : 2;
    }

    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_AUDIO) != 0)
        SDL_AudioInit("dummy");

    /* GTK's built-in dark theme, so the controls match the dark waveform
     * canvases whatever desktop theme is installed. */
    g_object_set(gtk_settings_get_default(), "gtk-theme-name", "Adwaita",
                 "gtk-application-prefer-dark-theme", TRUE, NULL);
    build_ui(a);
    update_title(a);
    gtk_widget_show_all(a->win);
    update_sensitivity(a);
    fade_unfocus(a); /* GTK starts with the keyboard in the fade box */
    note_boxes_unfocus(a);

    a->state_file = g_getenv("LOOPBENCH_STATE_FILE");
    if (a->state_file)
        g_timeout_add(50, write_state, a);

    if (argc == 2)
        open_path(a, argv[1]);
    gtk_main();

    sample_free(a->smp);
    SDL_Quit();
    return 0;
}
