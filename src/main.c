#include <glib/gstdio.h>
#include <gtk/gtk.h>
#include <SDL.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "engine.h"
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

enum { MARK_NONE = -1, MARK_START = 0, MARK_END = 1 };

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

typedef struct {
    GtkWidget *win, *wave, *overview, *seam;
    GtkWidget *save_btn, *play_btn, *play_img, *play_lbl, *loop_btn, *snap_btn;
    GtkWidget *zoom_in_btn, *zoom_out_btn, *fit_btn, *zoom_loop_btn;
    GtkWidget *info, *loop_label, *pos_label;

    Sample *smp;
    Engine eng;
    SDL_AudioDeviceID dev;
    const char *audio_note; /* set when the note cannot be heard */

    int64_t loop_s, loop_e; /* loop plays frames [loop_s, loop_e) */
    int64_t cursor;         /* where Play starts from */
    gboolean modified;
    gboolean ui_playing;
    int64_t play_pos;  /* playhead as last read from the engine */
    int64_t play_wrap; /* where the pass being played jumps back to the loop start */
    int64_t shown_pos;

    double view_start; /* frame at the left edge of the waveform */
    double spp;        /* frames per pixel */
    gboolean fit_mode;

    int active, hover, drag;
    double drag_off;
    int64_t drag_orig;
    int64_t snap_hint; /* crossing the dragged marker snaps to, or -1 */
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

/* ---------- audio ---------- */

static void audio_cb(void *ud, Uint8 *stream, int len)
{
    App *a = ud;
    engine_render(&a->eng, (float *)stream, len / (int)(sizeof(float) * a->eng.channels));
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
}

static void update_pos_label(App *a, int64_t pos)
{
    if (!a->smp) {
        gtk_label_set_text(GTK_LABEL(a->pos_label), "");
        return;
    }
    char *m = g_markup_printf_escaped(
        "<span font_features='tnum=1'>%s%s<b>%s</b>  %.3f s</span>",
        a->audio_note ? a->audio_note : "", a->audio_note ? "        " : "",
        a->ui_playing ? "Playing" : "Stopped", pos / (double)a->smp->rate);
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
    engine_set_loop(&a->eng, s, e, a->drag != MARK_NONE);
    a->play_wrap = a->eng.wrap_at;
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

static void marker_range(App *a, int which, int64_t *lo, int64_t *hi)
{
    if (which == MARK_START) {
        *lo = 0;
        *hi = a->loop_e - MIN_LOOP;
    } else {
        *lo = a->loop_s + MIN_LOOP;
        *hi = a->smp->frames;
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
    else
        set_loop(a, a->loop_s, pos, TRUE);
}

static void nudge_marker(App *a, int dir, int steps)
{
    int64_t lo, hi;
    marker_range(a, a->active, &lo, &hi);
    int64_t pos = a->active == MARK_START ? a->loop_s : a->loop_e;
    for (int i = 0; i < steps; i++) {
        int64_t next = pos + dir;
        if (snap_on(a))
            next = sample_zero_step(a->smp, pos, dir, lo, hi);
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
    a->play_pos = a->cursor;
    a->play_wrap = a->loop_e;
    sync_play_ui(a, on);
    update_pos_label(a, a->cursor);
    ensure_tick(a);
    queue_all(a);
}

static void set_cursor_pos(App *a, int64_t pos)
{
    a->cursor = CLAMP(pos, 0, a->smp->frames - 1);
    audio_lock(a);
    engine_seek(&a->eng, a->cursor);
    audio_unlock(a);
    a->play_pos = a->cursor;
    a->play_wrap = a->loop_e;
    if (!a->ui_playing)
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
    int64_t pos = a->eng.pos;
    a->play_wrap = a->eng.wrap_at;
    audio_unlock(a);
    a->play_pos = pos;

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

    if (playing != a->ui_playing) {
        sync_play_ui(a, playing);
        update_pos_label(a, playing ? pos : a->cursor);
        queue_all(a);
    }
    if (playing) {
        if (llabs(pos - a->shown_pos) >= a->smp->rate / 20)
            update_pos_label(a, pos);
        gtk_widget_queue_draw(a->wave);
        gtk_widget_queue_draw(a->overview);
    }

    if (!playing && a->drag == MARK_NONE) {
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
    double x = floor(s2x(a, which == MARK_START ? a->loop_s : a->loop_e));
    if (which == MARK_START) {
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
    gboolean hot = a->hover == which || a->drag == which;
    if (x < -HANDLE_W - 2 || x > W + HANDLE_W + 2)
        return;

    set_color(cr, c, 1);
    cairo_set_line_width(cr, a->active == which ? 2 : 1);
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
    gboolean landed = a->snap_hint == (a->drag == MARK_START ? a->loop_s : a->loop_e);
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
        set_color(cr, a->drag == MARK_START ? C_START : C_END, 0.6);
    cairo_set_line_width(cr, 2);
    cairo_stroke(cr);
}

/* TRUE while the pass being played is heading for a wrap somewhere other than
 * the end marker, because the marker was pulled back during the pass. */
static gboolean pass_finishing(const App *a)
{
    return a->ui_playing && a->play_wrap != a->loop_e && a->play_pos < a->play_wrap &&
           gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->loop_btn));
}

/* A dashed line where that pass will jump back to the loop start. */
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

/* The loop length shown beside a marker for as long as it is dragged. */
static gboolean drag_readout(const App *a, char *buf, size_t n)
{
    if (!a->smp || a->drag == MARK_NONE)
        return FALSE;
    g_snprintf(buf, n, "Loop %.2f ms", (a->loop_e - a->loop_s) * 1000.0 / a->smp->rate);
    return TRUE;
}

/* Lays the readout out inside the loop, against the marker line and next to
 * the marker's flag. Returns its text layout, or NULL when nothing is dragged. */
static PangoLayout *drag_readout_layout(const App *a, double box[4])
{
    char buf[48];
    if (!drag_readout(a, buf, sizeof buf))
        return NULL;
    int W = wave_w(a), H = wave_h(a);
    PangoLayout *l = text_layout(a->wave, buf, 0.9, TRUE);
    int tw, th;
    pango_layout_get_pixel_size(l, &tw, &th);

    double x = floor(s2x(a, a->drag == MARK_START ? a->loop_s : a->loop_e));
    double rx, ry, bw = tw + 14, bh = th + 6;
    flag_rect(a, a->drag, W, H, &rx, &ry);
    double bx = rx >= x ? x + 6 : x - 6 - bw;
    double by = a->drag == MARK_START ? ry + HANDLE_H + 5 : ry - 5 - bh;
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
    set_color(cr, a->drag == MARK_START ? C_START : C_END, 0.75);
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

    set_color(cr, C_WAVE_LOOP, 0.075);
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

    draw_snap_hint(a, cr, top, h, FALSE);
    draw_pass_end(a, cr, top, H);
    draw_marker(a, cr, a->active == MARK_START ? MARK_END : MARK_START, W, H);
    draw_marker(a, cr, a->active, W, H);
    draw_snap_hint(a, cr, top, h, TRUE);

    /* Where Play starts from, and the moving playhead. */
    double xc = floor(s2x(a, a->cursor)) + 0.5;
    double xp = a->ui_playing ? floor(s2x(a, a->play_pos)) + 0.5 : xc;
    set_color(cr, C_PLAY, a->ui_playing ? 0.55 : 1);
    cairo_move_to(cr, xc - 5, RULER_H - 9);
    cairo_line_to(cr, xc + 5, RULER_H - 9);
    cairo_line_to(cr, xc, RULER_H - 1);
    cairo_close_path(cr);
    cairo_fill(cr);
    set_color(cr, C_PLAY, a->ui_playing ? 1 : 0.6);
    cairo_set_line_width(cr, 1);
    cairo_move_to(cr, xp, a->ui_playing ? 0 : RULER_H);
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

    double xp = floor((a->ui_playing ? a->play_pos : a->cursor) * k) + 0.5;
    set_color(cr, C_PLAY, a->ui_playing ? 1 : 0.6);
    cairo_move_to(cr, xp, 0);
    cairo_line_to(cr, xp, H);
    cairo_stroke(cr);
    return FALSE;
}

/* The seam: the samples played just before the loop end, followed by the
 * samples played just after the jump back to the loop start. Each side also
 * shows, dimmed, what the recording did next (or before), so a loop that
 * repeats cleanly shows the two curves lying on top of each other. */
static void seam_curve(cairo_t *cr, const Sample *s, int64_t origin, int k0, int k1, double cx,
                       double pps, double mid, double amp, gboolean dots)
{
    gboolean open = FALSE;
    for (int k = k0; k <= k1; k++) {
        int64_t f = origin + k;
        if (f < 0 || f >= s->frames)
            continue;
        double x = cx + (k + 0.5) * pps, y = mid - s->mix[f] * amp;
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
        int64_t f = origin + k;
        if (f < 0 || f >= s->frames)
            continue;
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx + (k + 0.5) * pps, mid - s->mix[f] * amp, 2.2, 0, 2 * G_PI);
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
    double cx = floor(W / 2.0) + 0.5, pps = (W / 2.0) / N;
    double top = 26, bottom = H - 8, mid = floor((top + bottom) / 2) + 0.5;

    float peak = 1e-4f;
    for (int k = -N; k < N; k++) {
        int64_t fe = a->loop_e + k, fs = a->loop_s + k;
        if (fe >= 0 && fe < s->frames) peak = MAX(peak, fabsf(s->mix[fe]));
        if (fs >= 0 && fs < s->frames) peak = MAX(peak, fabsf(s->mix[fs]));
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
    seam_curve(cr, s, a->loop_e, -1, N, cx, pps, mid, amp, FALSE);
    set_color(cr, C_START, 0.38);
    seam_curve(cr, s, a->loop_s, -N - 1, 0, cx, pps, mid, amp, FALSE);

    gboolean dots = pps >= 6;
    cairo_set_line_width(cr, 2);
    set_color(cr, C_END, 1);
    seam_curve(cr, s, a->loop_e, -N - 1, -1, cx, pps, mid, amp, dots);
    set_color(cr, C_START, 1);
    seam_curve(cr, s, a->loop_s, 0, N, cx, pps, mid, amp, dots);

    /* The jump itself, from the last sample of the loop to its first. */
    double y_last = mid - s->mix[a->loop_e - 1] * amp, y_first = mid - s->mix[a->loop_s] * amp;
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
    set_color(cr, C_END, 1);
    draw_text(w, cr, "end of loop \u2192", cx - 10, 5, 1, 0, 0.82, FALSE);
    set_color(cr, C_START, 1);
    draw_text(w, cr, "\u2192 back at loop start", cx + 10, 5, 0, 0, 0.82, FALSE);

    /* How far the first loop sample is from where the recording was heading. */
    float expect = a->loop_e < s->frames ? s->mix[a->loop_e] : s->mix[a->loop_e - 1];
    char buf[96];
    g_snprintf(buf, sizeof buf, "Step at seam  %.1f%% of peak   \u00b7   %d samples each side",
               100.0 * fabsf(s->mix[a->loop_s] - expect) / peak, N);
    set_color(cr, C_TEXT, 1);
    draw_text(w, cr, buf, W - 10, 5, 1, 0, 0.82, FALSE);
    return FALSE;
}

/* ---------- pointer and keyboard ---------- */

static int hit_marker(App *a, double x, double y)
{
    if (!a->smp || y < RULER_H)
        return MARK_NONE;
    int W = wave_w(a), H = wave_h(a);
    int order[2] = {a->active, a->active == MARK_START ? MARK_END : MARK_START};
    for (int i = 0; i < 2; i++) {
        double rx, ry;
        flag_rect(a, order[i], W, H, &rx, &ry);
        if (x >= rx - 2 && x <= rx + HANDLE_W + 2 && y >= ry - 2 && y <= ry + HANDLE_H + 2)
            return order[i];
    }
    double ds = fabs(x - s2x(a, a->loop_s)), de = fabs(x - s2x(a, a->loop_e));
    if (ds > GRAB_TOL && de > GRAB_TOL)
        return MARK_NONE;
    if (ds == de)
        return a->active;
    return ds < de ? MARK_START : MARK_END;
}

static void set_hover(App *a, int which)
{
    if (which == a->hover)
        return;
    a->hover = which;
    GdkWindow *gw = gtk_widget_get_window(a->wave);
    if (gw) {
        GdkCursor *c = which == MARK_NONE ? NULL
            : gdk_cursor_new_from_name(gdk_window_get_display(gw), "ew-resize");
        gdk_window_set_cursor(gw, c);
        if (c)
            g_object_unref(c);
    }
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
    /* The marker has come to rest: the pass being played may now end at it. */
    audio_lock(a);
    engine_set_loop(&a->eng, a->loop_s, a->loop_e, FALSE);
    a->play_wrap = a->eng.wrap_at;
    audio_unlock(a);
    gtk_widget_queue_draw(a->wave);
}

static gboolean wave_press(GtkWidget *w, GdkEventButton *ev, App *a)
{
    if (!a->smp || ev->button != 1 || ev->type != GDK_BUTTON_PRESS)
        return FALSE;
    int which = hit_marker(a, ev->x, ev->y);
    if (which != MARK_NONE) {
        a->drag = a->active = which;
        a->drag_orig = which == MARK_START ? a->loop_s : a->loop_e;
        a->drag_off = ev->x - s2x(a, a->drag_orig);
        a->pointer_x = ev->x;
        a->shift = (ev->state & GDK_SHIFT_MASK) != 0;
        update_snap_hint(a);
        ensure_tick(a);
        gtk_widget_queue_draw(a->wave);
    } else {
        set_cursor_pos(a, (int64_t)llround(x2s(a, ev->x)));
    }
    return TRUE;
}

static gboolean wave_release(GtkWidget *w, GdkEventButton *ev, App *a)
{
    if (ev->button == 1) {
        end_drag(a, FALSE);
        set_hover(a, hit_marker(a, ev->x, ev->y));
    }
    return TRUE;
}

static gboolean wave_motion(GtkWidget *w, GdkEventMotion *ev, App *a)
{
    a->pointer_x = ev->x;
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
        if (path && sample_save(a->smp, path, a->loop_s, a->loop_e, &err)) {
            free(a->smp->path);
            a->smp->path = strdup(path);
            a->smp->has_loop = true;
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

/* TRUE when it is fine to drop the current loop points. */
static gboolean confirm_discard(App *a)
{
    if (!a->smp || !a->modified)
        return TRUE;
    char *base = g_path_get_basename(a->smp->path);
    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(a->win), GTK_DIALOG_MODAL,
                                          GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                                          "Save the loop you set for \u201c%s\u201d?", base);
    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(d), "The loop start and end are lost unless you save them.");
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
    sample_free(a->smp);
    drop_masks(a);
    a->smp = s;
    a->drag = a->hover = MARK_NONE;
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
    engine_set_loop(&a->eng, a->loop_s, a->loop_e, FALSE);
    engine_set_loop_on(&a->eng, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(a->loop_btn)));
    audio_open(a);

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
    audio_unlock(a);
}

static gboolean on_key(GtkWidget *w, GdkEventKey *ev, App *a)
{
    gboolean ctrl = (ev->state & GDK_CONTROL_MASK) != 0;
    gboolean shift = (ev->state & GDK_SHIFT_MASK) != 0;
    guint key = gdk_keyval_to_lower(ev->keyval);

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
    if (ctrl || (ev->state & GDK_MOD1_MASK))
        return FALSE;

    switch (key) {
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
        if (a->drag == MARK_NONE)
            nudge_marker(a, key == GDK_KEY_Left ? -1 : 1, shift ? 10 : 1);
        return TRUE;
    case GDK_KEY_Tab:
    case GDK_KEY_ISO_Left_Tab:
        if (a->drag == MARK_NONE) {
            a->active = a->active == MARK_START ? MARK_END : MARK_START;
            gtk_widget_queue_draw(a->wave);
        }
        return TRUE;
    case GDK_KEY_Home:
        set_cursor_pos(a, 0);
        return TRUE;
    case GDK_KEY_l:
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->loop_btn),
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
    gtk_window_set_default_size(GTK_WINDOW(a->win), 1180, 640);
    g_signal_connect(a->win, "delete-event", G_CALLBACK(on_delete), a);
    g_signal_connect(a->win, "destroy", G_CALLBACK(on_destroy), a);
    g_signal_connect(a->win, "key-press-event", G_CALLBACK(on_key), a);
    g_signal_connect(a->win, "key-release-event", G_CALLBACK(on_key_release), a);
    gtk_drag_dest_set(a->win, GTK_DEST_DEFAULT_ALL, NULL, 0, GDK_ACTION_COPY);
    gtk_drag_dest_add_uri_targets(a->win);
    g_signal_connect(a->win, "drag-data-received", G_CALLBACK(on_drop), a);

    /* Make it plain at a glance whether looping is on. */
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css,
        "button.loop-toggle:checked { color: #8fd3ff; border-color: #3f729b;"
        " background-image: none; background-color: #1b2c3b; }", -1, NULL);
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
                                "note play out to its end (L)");
    gtk_widget_set_can_focus(a->loop_btn, FALSE);
    g_signal_connect(a->loop_btn, "toggled", G_CALLBACK(on_loop_toggled), a);
    gtk_box_pack_start(GTK_BOX(bar), a->loop_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), separator(), FALSE, FALSE, 0);

    a->snap_btn = gtk_check_button_new_with_label("Snap to zero crossings");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->snap_btn), TRUE);
    gtk_widget_set_tooltip_text(a->snap_btn,
                                "Dragged markers are pulled to nearby points where the wave "
                                "crosses zero going up, which avoids clicks. A faint tick shows "
                                "the point the marker will land on. Hold Shift while dragging "
                                "to place a marker freely");
    gtk_widget_set_can_focus(a->snap_btn, FALSE);
    gtk_box_pack_start(GTK_BOX(bar), a->snap_btn, FALSE, FALSE, 0);

    a->zoom_loop_btn = tool_button(NULL, "Zoom to Loop", "Show the loop (Z)",
                                   G_CALLBACK(on_zoom_loop), a);
    a->fit_btn = tool_button(NULL, "Show All", "Show the whole note (F)", G_CALLBACK(on_fit), a);
    a->zoom_in_btn = tool_button("zoom-in-symbolic", NULL, "Zoom in (+ or scroll up)",
                                 G_CALLBACK(on_zoom_in), a);
    a->zoom_out_btn = tool_button("zoom-out-symbolic", NULL, "Zoom out (- or scroll down)",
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
    g_object_set(info, "margin", 8, NULL);
    a->loop_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(a->loop_label), PANGO_ELLIPSIZE_END);
    a->pos_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(a->pos_label), PANGO_ELLIPSIZE_START);
    gtk_label_set_xalign(GTK_LABEL(a->pos_label), 1.0);
    gtk_box_pack_start(GTK_BOX(info), a->loop_label, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(info), a->pos_label, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(root), info, FALSE, FALSE, 0);

    a->seam = canvas(a, 150, G_CALLBACK(seam_draw));
    gtk_widget_set_tooltip_text(a->seam,
                                "How the end of the loop runs into its start. The faint lines "
                                "show what the recording did next; when both lines overlap the "
                                "loop repeats cleanly. Scroll to zoom");
    g_signal_connect(a->seam, "scroll-event", G_CALLBACK(seam_scroll), a);
    gtk_box_pack_start(GTK_BOX(root), a->seam, FALSE, FALSE, 0);
}

/* Optional snapshot of the editor state for automated tests. */
static gboolean write_state(gpointer ud)
{
    App *a = ud;
    int wx = 0, wy = 0;
    gtk_widget_translate_coordinates(a->wave, a->win, 0, 0, &wx, &wy);
    int64_t pos = 0, wrap_at = 0;
    gboolean playing = FALSE;
    audio_lock(a);
    if (a->smp) {
        pos = a->eng.pos;
        playing = a->eng.playing;
        wrap_at = a->eng.wrap_at;
    }
    audio_unlock(a);
    /* JSON needs a decimal point whatever the locale. */
    char vs[G_ASCII_DTOSTR_BUF_SIZE], sp[G_ASCII_DTOSTR_BUF_SIZE], readout[48] = "";
    g_ascii_formatd(vs, sizeof vs, "%.6f", a->view_start);
    g_ascii_formatd(sp, sizeof sp, "%.9f", a->spp);
    double box[4] = {0, 0, 0, 0};
    PangoLayout *layout = drag_readout_layout(a, box);
    if (layout) {
        drag_readout(a, readout, sizeof readout);
        g_object_unref(layout);
    }
    char *json = g_strdup_printf(
        "{\"loaded\": %s, \"frames\": %" G_GINT64_FORMAT ", \"rate\": %d, "
        "\"loop_start\": %" G_GINT64_FORMAT ", \"loop_end\": %" G_GINT64_FORMAT ", "
        "\"playing\": %s, \"pos\": %" G_GINT64_FORMAT ", \"wrap_at\": %" G_GINT64_FORMAT ", "
        "\"cursor\": %" G_GINT64_FORMAT ", "
        "\"modified\": %s, \"snap_hint\": %" G_GINT64_FORMAT ", "
        "\"readout\": \"%s\", \"readout_box\": [%d, %d, %d, %d], "
        "\"view_start\": %s, \"spp\": %s, "
        "\"wave\": [%d, %d, %d, %d], \"audio\": \"%s\"}\n",
        a->smp ? "true" : "false", a->smp ? a->smp->frames : 0, a->smp ? a->smp->rate : 0,
        a->loop_s, a->loop_e, playing ? "true" : "false", pos, wrap_at, a->cursor,
        a->modified ? "true" : "false", a->snap_hint, readout,
        (int)box[0], (int)box[1], (int)box[2], (int)box[3], vs, sp, wx, wy, wave_w(a), wave_h(a),
        SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "");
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
