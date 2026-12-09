#!/usr/bin/env python3
"""Drives the real editor in a private headless display: plays the fixture,
drags both loop markers and changes the loop fade while it plays, and checks
that the loop follows. Slides the whole loop along the note and checks the
match figure shown beside it. Holds the note and nudges its loop with the
arrow keys, and checks what was heard meanwhile. Plays the note from the
keyboard along the bottom, with the computer keyboard and the mouse, and
checks the pitch of what was heard and how its loop came round. Lets go of
held keys with the release set to play out and set to fade, and checks where
the playhead went and what was heard of the rest of the note. Plays a note
that stops short to its end with looping off, and checks the end fade."""

import json
import math
import os
import random
import signal
import struct
import subprocess
import sys
import tempfile
import time
import wave

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APP = os.path.join(ROOT, "build", "loopbench")
FIXTURE = os.path.join(ROOT, "fixtures", "reed.wav")
TIME_LIMIT = 300


class Editor:
    """The editor running under its own Xvfb, driven with xdotool."""

    def __init__(self, path=FIXTURE, size="1280x760", capture_audio=False):
        self.tmp = tempfile.mkdtemp(prefix="loopbench-test-")
        self.state_path = os.path.join(self.tmp, "state.json")
        self.audio_path = os.path.join(self.tmp, "audio.raw")
        self.xvfb = self.app = None
        display = self.start_display(size)
        # No sound is played: SDL either discards the audio or, when it is to
        # be checked, writes exactly what a sound card would get to a file.
        self.env = dict(os.environ, DISPLAY=":%d" % display,
                        LOOPBENCH_STATE_FILE=self.state_path,
                        SDL_AUDIODRIVER="disk" if capture_audio else "dummy",
                        SDL_DISKAUDIOFILE=self.audio_path)
        args = [APP] + ([path] if path else [])
        self.log = open(os.path.join(self.tmp, "editor.log"), "w+")
        self.app = subprocess.Popen(args, env=self.env, stdout=self.log, stderr=self.log)
        try:
            self.wait(lambda s: s["wave"][2] > 100 and (s["loaded"] or not path),
                      "the window to appear")
        except Exception:
            self.log.seek(0)
            sys.stderr.write(self.log.read())
            self.close()
            raise

    def start_display(self, size):
        # A random display number of our own: other headless sessions on the
        # machine tend to compete for the lowest free ones.
        for _ in range(10):
            display = random.randint(1000, 30000)
            if os.path.exists("/tmp/.X11-unix/X%d" % display):
                continue
            self.xvfb = subprocess.Popen(
                ["Xvfb", ":%d" % display, "-screen", "0", size + "x24", "-nolisten", "tcp"],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            deadline = time.time() + 5
            while time.time() < deadline and self.xvfb.poll() is None:
                if os.path.exists("/tmp/.X11-unix/X%d" % display):
                    return display
                time.sleep(0.05)
            if self.xvfb.poll() is None:
                self.xvfb.kill()
            self.xvfb.wait()
        raise RuntimeError("could not start Xvfb")

    def close(self):
        for p in (self.app, self.xvfb):
            if p and p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    p.kill()
        self.log.close()
        for name in os.listdir(self.tmp):
            os.unlink(os.path.join(self.tmp, name))
        os.rmdir(self.tmp)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def state(self):
        with open(self.state_path) as f:
            return json.load(f)

    def wait(self, cond, what, timeout=8.0):
        deadline = time.time() + timeout
        last = None
        while time.time() < deadline:
            if self.app.poll() is not None:
                raise RuntimeError("the editor exited while waiting for " + what)
            try:
                last = self.state()
                if cond(last):
                    return last
            except (OSError, ValueError):
                pass
            time.sleep(0.05)
        raise AssertionError("timed out waiting for %s; last state %r" % (what, last))

    def xdo(self, *args):
        subprocess.run(["xdotool"] + [str(a) for a in args], env=self.env, check=True,
                       stdout=subprocess.DEVNULL)

    def key(self, name):
        self.xdo("key", name)
        time.sleep(0.15)

    def frame_x(self, frame):
        s = self.state()
        return s["wave"][0] + (frame - s["view_start"]) / s["spp"]

    def wave_y(self, frac=0.5):
        s = self.state()
        return s["wave"][1] + s["wave"][3] * frac

    def drag(self, x0, x1, y, steps=12, shift=False):
        self.xdo("mousemove", round(x0), round(y))
        if shift:
            self.xdo("keydown", "shift")
        self.xdo("mousedown", 1)
        for i in range(1, steps + 1):
            self.xdo("mousemove", round(x0 + (x1 - x0) * i / steps), round(y))
            time.sleep(0.02)
        time.sleep(0.1)
        self.xdo("mouseup", 1)
        if shift:
            self.xdo("keyup", "shift")
        time.sleep(0.15)

    def drag_marker(self, which, to_frame, **kw):
        s = self.state()
        self.drag(self.frame_x(s["loop_" + which]), self.frame_x(to_frame), self.wave_y(), **kw)
        return self.state()

    def set_fade(self, ms):
        """Types a loop fade into the fade box, as a user would."""
        x, y, w, h = self.state()["fade_box"]
        self.xdo("mousemove", x + 16, y + h // 2)
        self.xdo("click", 1)
        self.wait(lambda s: s["fade_typing"], "the fade box to take the keyboard")
        self.xdo("key", "ctrl+a")
        self.xdo("type", "%g" % ms)
        self.xdo("key", "Return")
        return self.wait(lambda s: abs(s["fade_ms"] - ms) < 1e-6 and not s["fade_typing"],
                         "the fade to be set to %g ms" % ms)

    def set_root(self, name):
        """Types a note into the root note box, as a user would."""
        x, y, w, h = self.state()["root_box"]
        self.xdo("mousemove", x + 16, y + h // 2)
        self.xdo("click", 1)
        self.wait(lambda s: s["root_typing"], "the root box to take the keyboard")
        self.xdo("key", "ctrl+a")
        self.xdo("type", name)
        self.xdo("key", "Return")
        return self.wait(lambda s: s["root_name"].lower() == name.lower() and not s["root_typing"],
                         "the root note to be set to %s" % name)

    def set_key(self, which, name, becomes=None):
        """Types a note into the low or high key box, as a user would."""
        x, y, w, h = self.state()[which + "_box"]
        self.xdo("mousemove", x + 16, y + h // 2)
        self.xdo("click", 1)
        self.wait(lambda s: s[which + "_typing"], "the %s key box to take the keyboard" % which)
        self.xdo("key", "ctrl+a")
        self.xdo("type", name)
        self.xdo("key", "Return")
        want = (becomes or name).lower()
        return self.wait(lambda s: s[which + "_name"].lower() == want
                         and not s[which + "_typing"],
                         "the %s key to be set to %s" % (which, want))

    def set_release(self, mode):
        """Clicks Play out ("out") or Fade ("fade") beside the keyboard, then
        takes the pointer back off it."""
        x, y, w, h = self.state()["release_%s_box" % mode]
        self.xdo("mousemove", x + w // 2, y + h // 2)
        self.xdo("click", 1)
        st = self.wait(lambda s: s["release"] == mode, "the release to be set to " + mode)
        self.xdo("mousemove", round(self.frame_x(1000)), round(self.wave_y(0.3)))
        return st

    def set_release_fade(self, ms):
        """Types a fade length into its box beside the keyboard."""
        x, y, w, h = self.state()["release_box"]
        self.xdo("mousemove", x + 16, y + h // 2)
        self.xdo("click", 1)
        self.wait(lambda s: s["release_typing"], "the fade length box to take the keyboard")
        self.xdo("key", "ctrl+a")
        self.xdo("type", "%d" % ms)
        self.xdo("key", "Return")
        return self.wait(lambda s: s["release_ms"] == ms and not s["release_typing"],
                         "the fade length to be set to %d ms" % ms)

    def set_end_fade(self, ms):
        """Types an end fade into its box beside the Loop switch."""
        x, y, w, h = self.state()["end_box"]
        self.xdo("mousemove", x + 16, y + h // 2)
        self.xdo("click", 1)
        self.wait(lambda s: s["end_typing"], "the end fade box to take the keyboard")
        self.xdo("key", "ctrl+a")
        self.xdo("type", "%g" % ms)
        self.xdo("key", "Return")
        st = self.wait(lambda s: abs(s["end_ms"] - ms) < 1e-6 and not s["end_typing"],
                       "the end fade to be set to %g ms" % ms)
        self.xdo("mousemove", round(self.frame_x(1000)), round(self.wave_y(0.3)))
        return st

    def set_tail(self, ms):
        """Types a tail into the box beside the keyboard, which holds it
        while the release is set to play out; a number as long as the note
        or longer is all of it."""
        x, y, w, h = self.state()["release_box"]
        self.xdo("mousemove", x + 16, y + h // 2)
        self.xdo("click", 1)
        self.wait(lambda s: s["release_typing"], "the tail box to take the keyboard")
        self.xdo("key", "ctrl+a")
        self.xdo("type", "%d" % ms)
        self.xdo("key", "Return")
        whole = self.state()["frames"] * 1000 / self.state()["rate"]
        want = -1 if ms >= whole else ms
        st = self.wait(lambda s: s["tail_ms"] == want and not s["release_typing"],
                       "the tail to be set to %d ms" % ms)
        self.xdo("mousemove", round(self.frame_x(1000)), round(self.wave_y(0.3)))
        return st

    def place_marker(self, which, frame):
        """Puts a marker on an exact frame, off the zero crossings: a rough
        drag, then a fine one with the view zoomed in on the marker."""
        self.drag_marker(which, frame, shift=True)
        y = round(self.wave_y())
        for _ in range(14):
            self.xdo("mousemove", round(self.frame_x(self.state()["loop_" + which])), y)
            self.xdo("click", 4)
            time.sleep(0.04)
        self.wait(lambda s: s["spp"] < 1.2, "the view to zoom in")
        self.drag_marker(which, frame, shift=True)
        self.key("ctrl+f")
        return self.wait(lambda s: s["spp"] > 3, "the view to show all again")

    def shot(self, path):
        subprocess.run(["scrot", "-o", path], env=self.env, check=True)

    def pixels(self):
        """A function giving the colour on screen at (x, y), or None when
        this machine cannot take or read a screenshot."""
        path = os.path.join(self.tmp, "shot.png")
        try:
            import gi
            gi.require_version("GdkPixbuf", "2.0")
            from gi.repository import GdkPixbuf
            self.shot(path)
            pb = GdkPixbuf.Pixbuf.new_from_file(path)
        except Exception:
            return None
        raw, stride, nch = pb.get_pixels(), pb.get_rowstride(), pb.get_n_channels()
        return lambda x, y: tuple(raw[round(y) * stride + round(x) * nch + k] for k in range(3))

    def captured_audio(self):
        with open(self.audio_path, "rb") as f:
            raw = f.read()
        return struct.unpack("<%df" % (len(raw) // 4), raw)


def read_mono(path):
    with wave.open(path) as w:
        n = w.getnframes()
        return struct.unpack("<%dh" % n, w.readframes(n))


def is_rising_zero(data, i):
    return 0 < i < len(data) and data[i - 1] < 0 <= data[i]


def check(cond, message):
    if not cond:
        raise AssertionError(message)
    print("ok   " + message)


def alike(src, rate, end, into, n):
    """How alike the n samples before `end` and the n before `into` are, from
    0 to 1: their correlation over the fade, or over 50 ms if it is shorter."""
    m = min(max(n, rate // 20), into)
    a, b = src[end - m:end], src[into - m:into]
    aa, bb = sum(x * x for x in a), sum(x * x for x in b)
    if aa == 0 or bb == 0:
        return 1.0
    return min(max(sum(x * y for x, y in zip(a, b)) / math.sqrt(aa * bb), 0.0), 1.0)


def between(src, pos):
    """The note at a place between two of its samples, as a glide reads it:
    on the curve through the four samples around, kept within their range."""
    i = math.floor(pos)
    t = pos - i
    if t == 0:
        return src[i]
    p0, p1, p2, p3 = src[i - 1:i + 3]
    v = p1 + 0.5 * t * (p2 - p0 + t * (2 * p0 - 5 * p1 + 4 * p2 - p3
                                       + t * (3 * (p1 - p2) + p3 - p0)))
    return min(max(v, min(p0, p1, p2, p3)), max(p0, p1, p2, p3))


def fade_of(src, rate, loop_start, loop_end, n, lag=0, straight=False, like=None):
    """What a pass plays over a fade of n samples, one sample after another:
    the end of the loop going down as the samples before the loop start come
    up, both raised by what holds the level when the two are not alike. When
    the two are `lag` samples out of step the fade glides: it starts with
    what comes up taken that much later, where it is in step with the loop
    end, and slides both until what comes up is back in its place as the
    fade ends. With `straight` the two are simply added as they lie, as one
    goes down and the other comes up."""
    if like is None:
        like = 1.0 if straight else alike(src, rate, loop_end, loop_start + lag, n)
    for j in range(n):
        x = (j + 1) / (n + 1)
        lift = 1 / math.sqrt(1 - 2 * (1 - like) * x * (1 - x))
        g = x * x * (3 - 2 * x)
        a = between(src, loop_end - n + j - lag * g)
        b = between(src, loop_start - n + j + lag * (1 - g))
        yield ((1 - x) * a + x * b) * lift


def follow_faded(out, src, rate, loop_start, loop_end, lag=0):
    """Follows captured output of a loop that is faded: it must be the note
    from its first sample, exactly, up to where a pass starts to fade; from
    there to the loop end it must be the fade of that length; then it carries
    on from the loop start. `lag` is how far the editor says the loop end is
    out of step: a fade glides by that much, give or take a sample, or by
    less when it is too short to (a fade glides no further than half its
    length). Returns the output frame where the note starts, the frame where
    the output stops being that, for each pass the length of its fade, the
    step in the output where it comes round and the output frame where its
    fade starts, and for each length of fade the glide that was heard."""
    likes, fades, glided = {}, {}, {}

    def glides(n):
        reach = (n + 1) // 2
        tried = []
        for g in (lag, max(-reach, min(reach, lag)), lag - 1, lag + 1, lag - 2, lag + 2, 0):
            if abs(g) <= reach and g not in tried:
                tried.append(g)
        return tried

    def matching(n, i0):
        """How many samples of a fade of n samples the output from i0 on is."""
        def same(fade):
            return next((j for j, v in enumerate(fade)
                         if i0 + j >= len(out) or abs(out[i0 + j] - v) >= 1e-5), n)

        if n in fades:
            return same(fades[n])
        best = 0
        for g in glides(n):  # the glide that was heard is the one the fade matches with
            if (n, g) not in likes:
                likes[n, g] = alike(src, rate, loop_end, loop_start + g, n)
            got = same(fade_of(src, rate, loop_start, loop_end, n, g, like=likes[n, g]))
            best = max(best, got)
            if got == n:
                fades[n] = list(fade_of(src, rate, loop_start, loop_end, n, g, like=likes[n, g]))
                glided[n] = g
                break
        return best

    start = next(i for i, v in enumerate(out) if v != 0) - 1
    i, pos, passes = start, 0, []
    while i < len(out) - 16:
        if pos == loop_end:
            passes.append((0, abs(out[i] - out[i - 1]), i))
            pos = loop_start
        if abs(out[i] - src[pos]) < 1e-6:
            i += 1
            pos += 1
            continue
        # A fade can hide for a few samples where both sides are nearly equal.
        # One that playback was stopped in is followed as far as it got.
        best = (i, 0, 0)
        for back in range(8):
            n, i0 = loop_end - pos + back, i - back
            if n > loop_start:
                continue
            same = matching(n, i0)
            best = max(best, (i0 + same, same == n, i0))
        i, whole, i0 = best
        if not whole:
            break
        n, pos = i - i0, loop_start
        passes.append((n, abs(out[i] - out[i - 1]), i0))
    return start, i, passes, glided


def level_range(v, start, end, period):
    """The lowest and highest level of v between two frames, in dB against
    the level on either side, taking the level over one period at a time."""
    def power(i):
        return sum(x * x for x in v[i - period:i])

    ref = math.sqrt(power(start - period) * power(end + 2 * period))
    levels = [10 * math.log10(power(i) / ref) for i in range(start, end + period)]
    return min(levels), max(levels)


def stop_and_capture(ed):
    """Stops playback, closes the editor and returns everything it played."""
    ed.key("space")
    ed.wait(lambda st: not st["playing"], "playback to stop")
    time.sleep(0.3)
    ed.app.terminate()
    ed.app.wait(timeout=5)
    return ed.captured_audio()


def test_audio_stream(data):
    """Checks the samples sent to the audio device while the loop end is moved."""
    src = [x / 32768.0 for x in data]
    with Editor(capture_audio=True) as ed:
        s = ed.state()
        if s["audio"] != "disk":
            print("skip audio stream check: this SDL build cannot capture audio to a file")
            return
        rate = s["rate"]
        ed.set_fade(0)  # the loop is to jump back as it is, so every wrap can be found
        ed.xdo("mousemove", round(ed.frame_x(s["frames"] // 2)), round(ed.wave_y(0.3)))
        ed.drag_marker("end", int(0.8 * rate))
        s = ed.drag_marker("start", int(0.6 * rate))
        ls, le = s["loop_start"], s["loop_end"]
        ed.key("space")
        time.sleep(1.6)
        le2 = ed.drag_marker("end", int(0.9 * rate))["loop_end"]
        time.sleep(0.8)
        le3 = ed.drag_marker("end", int(0.7 * rate))["loop_end"]
        time.sleep(0.8)
        fade = int(rate * 0.005)
        out = stop_and_capture(ed)

    start, i, jumps = follow_note(out, src, ls)
    last = max(k for k, v in enumerate(out) if v != 0)
    check(i - start > 3.0 * rate and last - i < fade,
          "the audio output is the note and its loop, sample for sample, with no cut "
          "when the end is pulled back (%.1f s)" % ((i - start) / rate))
    ends = [left for left, to in jumps if to == ls]
    check(len(ends) >= 8 and ends[0] == le and le2 in ends and ends[-1] == le3
          and ends.index(le2) < ends.index(le3) and all(le3 <= e <= le2 for e in ends),
          "the output loops at the end marker and follows it out and back (%d, %d, %d)"
          % (le, le2, le3))
    brought = [(left, to) for left, to in jumps if to != ls]
    check(all(ls < to < left <= le2 and whole_loops(data, ls, left, to) for left, to in brought),
          "pulled back past the playhead, the end brings the playhead round by the length "
          "the loop then has, so that the loop still comes round in step (%d times)"
          % len(brought))


def test_loop_fade(data):
    """The loop fade: on by default, shaded on the waveform, set in ms while
    the loop plays. Checked on screen, in the editor's state and in the audio
    sent out, on a loop that clicks badly without it."""
    src = [x / 32768.0 for x in data]
    natural = max(abs(src[i] - src[i - 1]) for i in range(1, len(src)))
    with Editor(capture_audio=True) as ed:
        s = ed.state()
        rate = s["rate"]
        captured = s["audio"] == "disk"

        def frames(ms):
            return round(ms * rate / 1000.0)

        check(s["fade_ms"] == 20 and s["fade_frames"] == frames(20) and not s["fade_typing"],
              "a note opens with a 20 ms loop fade, and the keyboard stays with the editor")

        check(s["fade_like"] > 0.99 and s["fade_lag"] == 0 and s["fade_note"] == "",
              "the loop it opens with, on zero crossings, has both sides of its fade in step "
              "(%.3f alike), so the fade neither glides nor is raised" % s["fade_like"])

        # A loop that starts on a zero crossing and ends a quarter of a cycle
        # past one: it jumps at its seam, and its two sides are out of step,
        # so that added as they lie they would sag in the middle of the fade.
        period = 113
        want_start = next(i for i in range(int(0.60 * rate), len(src)) if is_rising_zero(data, i))
        want_end = next(i for i in range(int(0.95 * rate), len(src))
                        if is_rising_zero(data, i)) + period // 4
        ed.xdo("mousemove", round(ed.frame_x(s["frames"] // 2)), round(ed.wave_y(0.3)))
        ed.drag_marker("start", want_start)
        s = ed.place_marker("end", want_end)
        ls, le = s["loop_start"], s["loop_end"]
        jump = abs(src[ls] - src[le - 1])
        check(ls == want_start and abs(le - want_end) <= 2 and jump > 3 * natural,
              "the test loop jumps hard at its seam (%.2f, %.0f times the steepest step in the "
              "note)" % (jump, jump / natural))
        lag = s["fade_lag"]
        crossing = max(i for i in range(le) if is_rising_zero(data, i))
        check(alike(src, rate, le, ls, frames(20)) < 0.25 and abs(lag - (le - crossing)) <= 1
              and s["fade_like"] > 0.99
              and abs(s["fade_like"] - alike(src, rate, le, ls + lag, frames(20))) < 1e-4
              and s["fade_note"] == "glide %d samples" % lag,
              "its two sides are out of step as they lie (%.2f alike): the editor says how far "
              "the fade glides to bring them into step (%s), where they are %.3f alike"
              % (alike(src, rate, le, ls, frames(20)), s["fade_note"], s["fade_like"]))

        ed.key("space")
        s = ed.wait(lambda st: st["blend"][0] > 0, "a pass to start fading")
        check(s["playing"] and s["blend"] == [frames(20), ls] and s["wrap_at"] == le
              and le - frames(20) <= s["pos"] < le,
              "the pass fades over its last 20 ms, into the loop start")
        time.sleep(0.8)

        # Change the fade while the loop plays: typed, stepped, scrolled.
        watch = {"stopped": False, "low": s["pos"]}

        def still_looping():
            st = ed.state()
            watch["stopped"] |= not st["playing"]
            watch["low"] = min(watch["low"], st["pos"])
            return st

        def listen():
            # Long enough for the pass being played to end and two more to follow.
            deadline = time.time() + 3.2 * (le - ls) / rate
            while time.time() < deadline:
                still_looping()
                time.sleep(0.05)

        stages = [20]
        s = ed.set_fade(60)
        stages.append(60)
        check(s["fade_frames"] == frames(60) and s["playing"],
              "typing 60 into the fade box sets a 60 ms fade while the loop plays")
        listen()

        x, y, w, h = s["fade_box"]
        ed.xdo("mousemove", x + w - 15, y + h // 2)
        for _ in range(3):
            ed.xdo("click", 1)
            time.sleep(0.25)
        s = ed.wait(lambda st: st["fade_ms"] == 63, "the + button to lengthen the fade")
        stages.append(63)
        check(s["playing"] and not s["fade_typing"],
              "the + button lengthens the fade and leaves the keyboard with the editor")
        listen()
        ed.xdo("mousemove", x + 16, y + h // 2)
        for _ in range(2):
            ed.xdo("click", 5)
            time.sleep(0.25)
        s = ed.wait(lambda st: st["fade_ms"] == 61, "the scroll wheel to shorten the fade")
        stages.append(61)
        check(s["playing"] and not s["fade_typing"], "scrolling over the fade box changes it too")
        listen()

        # The shaded part of the waveform is the part that fades.
        ed.xdo("mousemove", round(ed.frame_x(1000)), round(ed.wave_y(0.3)))
        time.sleep(0.2)
        s = still_looping()
        n = s["fade_frames"]
        yy = s["wave"][1] + s["wave"][3] - 48  # below the waveform, above the End flag
        ybar = s["wave"][1] + 24 + 2           # just under the ruler
        spots = {"fade": (ed.frame_x(le - n / 2), yy), "loop": (ed.frame_x(le - n) - 8, yy),
                 "after": (ed.frame_x(le) + 8, yy), "source": (ed.frame_x(ls - n / 2), ybar),
                 "before": (ed.frame_x(ls - n) - 8, ybar)}

        def violet(c, ref):
            return c[0] - ref[0] > 20 and c[2] - ref[2] > 20

        px = ed.pixels()
        shaded = px and {k: px(*v) for k, v in spots.items()}
        if shaded:
            check(violet(shaded["fade"], shaded["loop"]) and violet(shaded["fade"], shaded["after"]),
                  "the last %d ms of the loop are shaded on the waveform %r, the loop before them "
                  "%r and the note after them %r are not"
                  % (s["fade_ms"], shaded["fade"], shaded["loop"], shaded["after"]))
            check(violet(shaded["source"], shaded["before"]),
                  "a bar marks the %d ms before the loop start that fade in there" % s["fade_ms"])
        else:
            print("skip shading check: no screenshots on this machine")

        s = ed.set_fade(0)
        stages.append(0)
        check(s["fade_frames"] == 0 and s["playing"], "0 turns the fade off")
        listen()
        px = ed.pixels()
        if shaded and px:
            check(all(px(*spots[k]) == px(*spots[r])
                      for k, r in (("fade", "loop"), ("source", "before"))),
                  "with the fade off nothing is shaded")

        s = ed.set_fade(5000)
        check(s["fade_frames"] == min(ls, le - ls) and s["playing"],
              "a fade longer than the loop allows is cut to the loop length (%d ms)"
              % (s["fade_frames"] * 1000 // rate))
        s = ed.set_fade(20)
        stages.append(20)
        listen()
        s = still_looping()
        check(not watch["stopped"] and watch["low"] >= ls and (s["loop_start"], s["loop_end"]) == (ls, le),
              "the loop kept playing through every change, between markers that stayed put")
        out = stop_and_capture(ed) if captured else None

    if out is None:
        print("skip faded audio check: this SDL build cannot capture audio to a file")
        return
    start, i, passes, glided = follow_faded(out, src, rate, ls, le, lag)
    last = max(k for k, v in enumerate(out) if v != 0)
    lens = [n for n, step, at in passes]
    check(lens[:1] == [frames(20)],
          "the attack and the note up to the fade come out sample for sample; the fade then "
          "covers the last 20 ms before the loop end")
    check(glided[frames(20)] == lag and len(glided) >= 5
          and all(abs(g - lag) <= 1 for n, g in glided.items() if n >= 2 * lag),
          "every fade glides the %d samples the loop end is out of step by, give or take one "
          "(fades of %s samples)"
          % (lag, ", ".join("%d: %d" % (n, glided[n]) for n in sorted(glided))))
    check(i - start > 4.0 * rate and last - i < int(rate * 0.005),
          "all that was played is the note, its loop and the fade across the loop point, "
          "without a gap (%.1f s, %d passes)" % ((i - start) / rate, len(passes)))
    # Every fade is one that was set (the + button and the wheel go through
    # 62 ms), and they come in the order they were set. The exception is a
    # pass that a longer fade catches part way: it fades over what it has
    # left. The fade was made longer five times.
    odd = [n for n in lens if n not in map(frames, stages + [62])]
    order = iter(lens)
    check(len(odd) <= 5 and all(frames(ms) in order for ms in stages),
          "each fade set while the loop played was used from then on (%s ms; passes faded "
          "over %s samples)" % (", ".join("%d" % ms for ms in stages),
                                " ".join("%d" % n for k, n in enumerate(lens) if lens[k - 1:k] != [n])))
    faded = [step for n, step, at in passes if n >= frames(20)]
    hard = [step for n, step, at in passes if n == 0]
    check(len(faded) >= 8 and max(faded) <= natural + 2.0 / frames(20),
          "with a fade the note comes back round without a click (steepest step %.3f, in the "
          "note %.3f)" % (max(faded), natural))
    check(len(hard) >= 1 and min(hard) == jump,
          "with the fade off the same loop clicks (step %.2f)" % jump)

    # The level of the note through a 60 ms fade, as it was played, and as it
    # would be had the two sides simply been added.
    n = frames(60)
    at = next(at for k, step, at in passes if k == n)
    lo, hi = level_range(out, at, at + n, period)
    straight = (src[:le - n] + list(fade_of(src, rate, ls, le, n, straight=True))
                + src[ls:ls + 3 * period])
    dip, _ = level_range(straight, le - n, le, period)
    check(dip < -2.5 and lo > dip + 1.5 and lo > -1.25 and hi < 1.5,
          "the level of the note holds through the fade (%+.2f to %+.2f dB of the level either "
          "side; with the two sides added as they lie it would dip to %+.2f dB)"
          % (lo, hi, dip))


def test_shift_loop(data):
    """The whole loop is moved along the note at the length it has, by a drag
    inside it and by the arrow keys, also while it plays."""
    with Editor() as ed:
        s = ed.state()
        rate, total = s["rate"], s["frames"]
        ls, le = s["loop_start"], s["loop_end"]
        length = le - ls
        y = round(ed.wave_y(0.4))

        def loop(st):
            return st["loop_start"], st["loop_end"]

        def readout(st):
            return "Loop %.2f ms from %.4f s" % (length * 1000.0 / rate, st["loop_start"] / rate)

        # A click inside the loop is still a click: it moves the playhead.
        x = round(ed.frame_x(ls + length // 3))
        ed.xdo("mousemove", x, y)
        ed.xdo("click", 1)
        s = ed.wait(lambda st: abs(st["cursor"] - (ls + length // 3)) <= st["spp"],
                    "the playhead to go where the loop was clicked")
        check(loop(s) == (ls, le) and s["active"] == "end" and not s["modified"],
              "a click inside the loop moves the playhead and leaves the loop where it is")
        cursor = s["cursor"]

        # A drag inside the loop takes the whole loop along.
        ed.xdo("mousedown", 1)
        lengths, seen = set(), set()
        try:
            for step in range(1, 13):
                ed.xdo("mousemove", x - 10 * step, y)
                time.sleep(0.04)
                st = ed.state()
                lengths.add(st["loop_end"] - st["loop_start"])
                seen.add(st["loop_start"])
            s = ed.wait(lambda st: st["readout"] == readout(st)
                        and abs((ls - st["loop_start"]) / st["spp"] - 120) <= 3,
                        "the loop to follow the pointer")
            moved = (ls - s["loop_start"]) / s["spp"]
            check(lengths == {length} and len(seen) >= 6,
                  "dragging inside the loop moves both markers together, %d px for 120 px of "
                  "pointer, and the length never changes (%d samples)" % (moved, length))
            bx, by, bw, bh = s["readout_box"]
            gap = bx - (s["loop_start"] - s["view_start"]) / s["spp"]
            check(0 <= gap <= 12 and s["active"] == "loop" and s["cursor"] == cursor,
                  "while it is dragged the loop's length and start are shown beside it (%s), "
                  "and the playhead stays put" % s["readout"])
            check(is_rising_zero(data, s["loop_start"]) and s["snap_hint"] == s["loop_start"],
                  "with snap on, the loop start lands on a zero crossing")
            dragged = loop(s)

            # Esc puts the loop back where the drag began.
            ed.key("Escape")
            s = ed.wait(lambda st: st["readout"] == "", "the drag to be cancelled")
            check(loop(s) == (ls, le), "Esc cancels the drag and puts the loop back")
        finally:
            ed.xdo("mouseup", 1)
        time.sleep(0.2)
        s = ed.state()
        check(loop(s) == (ls, le) and s["cursor"] == cursor,
              "letting go after Esc changes nothing")

        s = ed.drag(x, x - 120, y) or ed.state()
        check(loop(s) == dragged and s["readout"] == "" and s["modified"],
              "the same drag, let go, leaves the loop there")

        # The arrow keys now move the loop that was dragged.
        at = s["loop_start"]
        ed.key("Right")
        s = ed.state()
        check(loop(s) == (at + 1, at + 1 + length),
              "Right moves the whole loop one sample on, length unchanged, snap or no snap")
        ed.key("shift+Left")
        s = ed.state()
        check(loop(s) == (at - 9, at - 9 + length),
              "Shift+Left moves it ten samples back, length unchanged")
        ed.key("ctrl+Right")
        s = ed.state()
        nxt = next(i for i in range(at - 8, total) if is_rising_zero(data, i))
        check(loop(s) == (nxt, nxt + length),
              "Ctrl+Right moves it to the next zero crossing, length unchanged")
        ed.key("ctrl+shift+Left")
        s = ed.state()
        back = [i for i in range(nxt - 1, 0, -1) if is_rising_zero(data, i)][9]
        check(loop(s) == (back, back + length),
              "Ctrl+Shift+Left moves it ten crossings back, length unchanged")

        # Held with Shift, the drag is free of the zero crossings.
        target = s["loop_start"] + 3000
        while is_rising_zero(data, target):
            target += 1
        x0 = ed.frame_x(s["loop_start"] + length // 2)
        ed.drag(x0, x0 + 3000 / s["spp"], y, shift=True)
        s = ed.state()
        check(s["loop_end"] - s["loop_start"] == length and not is_rising_zero(data, s["loop_start"])
              and abs(s["loop_start"] - target) < 0.03 * rate,
              "Shift-drag moves the loop without snapping")

        # The loop stops at either end of the note and is not squeezed.
        x0 = ed.frame_x(s["loop_start"]) + 20
        ed.drag(x0, s["wave"][0] + 2, y)
        s = ed.state()
        first = next(i for i in range(total) if is_rising_zero(data, i))
        check(loop(s) == (first, first + length), "dragged past the start of the note, the loop "
              "stops on the first zero crossing with its length intact")
        ed.key("ctrl+Left")
        check(loop(ed.state()) == (first, first + length),
              "and Ctrl+Left, with no crossing before it, does not push it further")
        ed.drag(ed.frame_x(first) + 20, s["wave"][0] + 2, y, shift=True)
        s = ed.state()
        check(loop(s) == (0, length), "with Shift it goes right up to the start of the note")
        ed.key("Left")
        ed.key("shift+Left")
        check(loop(ed.state()) == (0, length), "where the arrow keys do not push it further")
        x0 = ed.frame_x(s["loop_end"]) - 20
        ed.drag(x0, s["wave"][0] + s["wave"][2] - 2, y, shift=True)
        s = ed.state()
        check(loop(s) == (total - length, total),
              "dragged past the end of the note, it stops there with its length intact")

        # While it plays: the loop moves, playback carries on and settles
        # into the loop where it now is.
        ed.drag(ed.frame_x(s["loop_start"]) + 20, ed.frame_x(int(0.5 * rate)) + 20, y)
        ed.set_fade(0)
        ed.key("Home")
        ed.key("space")
        s = ed.wait(lambda st: st["playing"] and st["loop_start"] < st["pos"], "the loop to play")
        x0 = ed.frame_x(s["loop_start"] + length // 2)
        stopped = False
        ed.xdo("mousemove", round(x0), y)
        ed.xdo("mousedown", 1)
        try:
            for step in range(1, 21):
                ed.xdo("mousemove", round(x0 - 6 * step), y)
                time.sleep(0.05)
                st = ed.state()
                stopped |= not st["playing"] or st["loop_end"] - st["loop_start"] != length
        finally:
            ed.xdo("mouseup", 1)
        s = ed.wait(lambda st: st["wrap_at"] == st["loop_end"]
                    and st["loop_start"] <= st["pos"] < st["loop_end"],
                    "playback to settle into the moved loop")
        new = loop(s)
        wraps, prev, deadline = 0, s["pos"], time.time() + 2.6 * length / rate
        while time.time() < deadline:
            st = ed.state()
            stopped |= not (st["playing"] and new[0] <= st["pos"] < new[1])
            wraps += st["pos"] < prev
            prev = st["pos"]
            time.sleep(0.02)
        check(not stopped and new[1] - new[0] == length and wraps >= 2,
              "dragged while it plays, the loop keeps playing and repeats where it was put "
              "(%d wraps)" % wraps)
        at = s["loop_start"]
        ed.key("Right")
        s = ed.state()
        check(s["playing"] and s["loop_start"] > at and s["loop_end"] - s["loop_start"] == length,
              "the arrow keys move it while it plays, too")
        ed.key("space")

        # Tab goes round the start marker, the end marker and the whole loop.
        order = []
        for _ in range(3):
            ed.key("Tab")
            order.append(ed.state()["active"])
        check(order == ["start", "end", "loop"], "Tab goes from the loop to the start marker, "
              "the end marker and back to the loop")
        ed.key("Tab")
        before = loop(ed.state())
        ed.key("Right")
        s = ed.state()
        check(s["loop_start"] > before[0] and s["loop_end"] == before[1],
              "with the start marker chosen, Right moves that marker alone")

        # The markers themselves are still taken hold of at their lines.
        s = ed.drag_marker("end", s["loop_end"] - 2000)
        check(s["loop_start"] > before[0] and s["loop_end"] < before[1] - 1000
              and s["active"] == "end", "a drag on a marker's line still moves that marker alone")


def match_of(src, loop_start, loop_end, span):
    """How well the loop end lines up with the loop start, 0 to 1: the `span`
    samples before the end against the `span` before the start, as one minus
    the size of their difference next to the size of the two together."""
    a, b = src[loop_end - span:loop_end], src[loop_start - span:loop_start]
    both = sum(x * x + y * y for x, y in zip(a, b))
    apart = sum((x - y) ** 2 for x, y in zip(a, b))
    return max(1 - math.sqrt(apart / both), 0.0) if both else 1.0


def match_text(m):
    return "Match 100%" if m >= 1 else "Match %.1f%%" % (math.floor(m * 1000) / 10)


def test_match_readout(data):
    """While the loop is slid along the note, by a drag or by the arrow keys,
    a figure beside it tells how well its end matches its start there, taken
    from the recording so that the fade does not hide it."""
    with Editor() as ed:
        s = ed.state()
        rate, length = s["rate"], s["loop_end"] - s["loop_start"]
        fade = s["fade_frames"]
        y = round(ed.wave_y(0.4))

        def right(st, span=None):
            """The figure in this state is that of the loop in this state."""
            span = span or max(st["fade_frames"], rate // 100)
            want = match_of(data, st["loop_start"], st["loop_end"], span)
            return st["match_span"] == span and abs(st["match"] - want) < 1e-6

        def shown(st):
            """Beside the loop: its length and start, and its match under them."""
            bx, by, bw, bh = st["readout_box"]
            gap = bx - (st["loop_start"] - st["view_start"]) / st["spp"]
            return (st["readout"] == "Loop %.2f ms from %.4f s"
                    % (length * 1000.0 / rate, st["loop_start"] / rate)
                    and st["readout_match"] == match_text(st["match"]) and right(st)
                    and 0 <= gap <= 12 and by >= 0 and by + bh <= st["wave"][3])

        check(fade == round(0.02 * rate) and right(s) and s["match"] > 0.9
              and s["readout"] == "" and s["readout_match"] == "",
              "the starting loop, with its 20 ms fade, matches %.1f%%; nothing is shown beside "
              "it at rest" % (100 * s["match"]))

        # Slide the loop towards the release: the figure follows it.
        x = round(ed.frame_x(s["loop_start"] + length // 2))
        ed.xdo("mousemove", x, y)
        ed.xdo("mousedown", 1)
        figures, starts = [], set()
        try:
            for step in range(1, 13):
                ed.xdo("mousemove", x + 25 * step, y)
                st = ed.wait(lambda st: st["loop_start"] > s["loop_start"] and shown(st)
                             and st["loop_start"] not in starts,
                             "the match to be shown beside the loop as it moves", timeout=3.0)
                if st["loop_end"] - st["loop_start"] != length or st["fade_frames"] != fade:
                    raise AssertionError("the loop or its fade changed: %r" % st)
                starts.add(st["loop_start"])
                figures.append(st["readout_match"])
            last = st
        finally:
            ed.xdo("mouseup", 1)
        check(len(set(figures)) >= 6 and last["match"] < 0.6 and last["fade_ms"] == 20,
              "dragged along the note with the fade on, the loop shows its match beside it at "
              "each place: %s" % ", ".join(f[6:] for f in figures))
        s = ed.wait(lambda st: st["readout"] == "" and st["readout_match"] == "",
                    "the figure to go when the loop is let go")
        check(right(s) and s["loop_start"] == last["loop_start"],
              "let go, the loop stays where it was put and the figure beside it goes")

        # The arrow keys show it too, for a moment after each press.
        ed.key("Left")
        pressed = time.time()
        s = ed.wait(lambda st: st["loop_start"] < last["loop_start"] and shown(st),
                    "the match to be shown after an arrow key")
        first = s["readout_match"]
        ed.key("shift+Left")
        s = ed.wait(lambda st: st["loop_start"] < s["loop_start"] and shown(st),
                    "the match to follow the next arrow key")
        check(s["active"] == "loop" and s["loop_end"] - s["loop_start"] == length,
              "the arrow keys move the loop and show its match beside it: %s, then %s"
              % (first[6:], s["readout_match"][6:]))
        time.sleep(max(pressed + 1.5 - time.time(), 0))
        check(shown(ed.state()), "it stays up for a while after the key is let go")
        ed.wait(lambda st: st["readout"] == "" and st["readout_match"] == "",
                "the figure to go a moment after the last arrow key", timeout=5.0)
        check(True, "and then goes")

        # The figure is that of the two stretches the fade blends, so it is
        # taken over the length of the fade, and over 10 ms without one.
        with_fade = ed.state()["match"]
        s = ed.set_fade(60)
        long = s["match"]
        check(s["fade_frames"] == round(0.06 * rate) and right(s, s["fade_frames"]),
              "with a 60 ms fade the match is taken over those 60 ms (%.1f%%; over 20 ms, "
              "%.1f%%)" % (100 * long, 100 * with_fade))
        s = ed.set_fade(0)
        check(s["fade_frames"] == 0 and right(s, rate // 100),
              "with the fade off it is taken over 10 ms (%.1f%%)" % (100 * s["match"]))

        # A marker moved on its own shows the match of the loop it makes.
        ed.xdo("mousemove", round(ed.frame_x(s["loop_end"])), y)
        ed.xdo("mousedown", 1)
        try:
            ed.xdo("mousemove", round(ed.frame_x(s["loop_end"])) - 40, y)
            st = ed.wait(lambda st: st["loop_end"] < s["loop_end"] and st["readout"] != "",
                         "the end marker to move")
            check(st["readout"] == "Loop %.2f ms" % ((st["loop_end"] - st["loop_start"]) * 1000.0
                                                    / rate)
                  and st["readout_match"] == match_text(st["match"]) and right(st),
                  "dragging the end marker shows the match of the loop it makes (%s)"
                  % st["readout_match"][6:])
        finally:
            ed.xdo("mouseup", 1)


def test_snap_tick(data):
    """While a marker is dragged, the editor marks the crossing it will snap to."""
    with Editor() as ed:
        y = round(ed.wave_y())
        for _ in range(11):  # zoom in until crossings are far apart on screen
            ed.xdo("mousemove", round(ed.frame_x(ed.state()["loop_end"])), y)
            ed.xdo("click", 4)
            time.sleep(0.04)
        s = ed.wait(lambda st: st["spp"] < 3, "the view to zoom in")
        check(s["snap_hint"] == -1, "no snap tick is shown when nothing is dragged")

        end, px = s["loop_end"], 1 / s["spp"]
        prev = next(i for i in range(end - 1, 0, -1) if is_rising_zero(data, i))
        x = round(ed.frame_x(end))

        def move_to(frame):
            ed.xdo("mousemove", round(x - (end - frame) * px), y)

        ed.xdo("mousemove", x, y)
        ed.xdo("mousedown", 1)
        try:
            s = ed.wait(lambda st: st["snap_hint"] != -1, "a snap tick on press")
            check(s["snap_hint"] == end and s["loop_end"] == end,
                  "pressing a marker shows the tick at the crossing it sits on")

            # Beyond snapping distance the marker follows the pointer, and the
            # tick already shows the crossing ahead.
            for frame in (end - 10, end - 30, prev + 45, prev + 30):
                move_to(frame)
                time.sleep(0.03)
            s = ed.wait(lambda st: abs(st["loop_end"] - (prev + 30)) <= 3, "the marker to follow")
            check(not is_rising_zero(data, s["loop_end"]) and s["snap_hint"] == prev,
                  "between crossings the tick marks where the marker will land (%d, marker at %d)"
                  % (s["snap_hint"], s["loop_end"]))

            move_to(prev + 4)
            s = ed.wait(lambda st: st["loop_end"] == prev, "the marker to snap")
            check(s["snap_hint"] == prev, "the marker then lands exactly on the tick")

            ed.xdo("keydown", "shift")
            s = ed.wait(lambda st: st["snap_hint"] == -1, "the tick to hide with Shift")
            check(s["loop_end"] != prev, "with Shift held there is no tick and no snapping")
            ed.xdo("keyup", "shift")
            ed.wait(lambda st: st["snap_hint"] == prev and st["loop_end"] == prev,
                    "snapping to resume")
        finally:
            ed.xdo("mouseup", 1)
        s = ed.wait(lambda st: st["snap_hint"] == -1, "the tick to go away on release")
        check(s["loop_end"] == prev, "the tick disappears on release and the marker stays put")


def follow_note(out, src, lowest):
    """Follows captured output against the note: it must be the note from its
    first sample, sample for sample, going back now and then to an earlier
    place in the note, none before `lowest`. Returns the output frame where
    the note starts, the frame where the output stops being that, and for
    each time it went back the place it left and the place it went to."""
    def same(i, pos, n=1):
        return all(abs(out[i + k] - src[pos + k]) < 1e-6 for k in range(n))

    start = next(i for i, v in enumerate(out) if v != 0) - 1
    i, pos, jumps = start, 0, []
    while i < len(out) - 64:
        if not same(i, pos):
            # A jump can hide for a sample or two where both sides are equal:
            # it is taken to be as early as what was heard allows.
            found = [(back, to) for back in (3, 2, 1, 0) for to in range(lowest, pos - back)
                     if same(i - back, to) and same(i - back, to, back + 48)]
            if not found:
                break
            back, to = found[0]
            jumps.append((pos - back, to))
            pos = to + back
        i += 1
        pos += 1
    return start, i, jumps


def whole_loops(data, loop_start, left, to):
    """Whether going back from `left` to `to` is going back by a whole number
    of lengths of a loop from loop_start to a zero crossing, which is where a
    dragged end marker snaps to."""
    return any((left - to) % k == 0 and is_rising_zero(data, loop_start + (left - to) // k)
               for k in range(1, 40))


def test_shorten_held(data):
    """Shortening the loop under a held note: the note does not run on to
    where the loop ended. A playhead the end is taken back from under comes
    round into the loop as it now is, in step, and what is heard from then
    on is the note and its loop. Checked in the editor's state and in the
    audio it sends out, for an end dragged back with no fade, where every
    sample heard can be told, and for one stepped back with the keys through
    the fade the editor opens with."""
    src = [x / 32768.0 for x in data]
    natural = max(abs(src[i] - src[i - 1]) for i in range(1, len(src)))
    with Editor(capture_audio=True) as ed:
        rate = ed.state()["rate"]
        captured = ed.state()["audio"] == "disk"
        ed.set_fade(0)
        ed.xdo("mousemove", round(ed.frame_x(1000)), round(ed.wave_y(0.3)))
        ed.drag_marker("start", int(0.2 * rate))
        s = ed.drag_marker("end", int(1.8 * rate))
        ls, old_end = s["loop_start"], s["loop_end"]

        # The marker is dragged in many small steps, sweeping down to the
        # playhead and past it, as a hand on a mouse does.
        ed.key("space")
        ed.wait(lambda st: st["playing"] and 0.5 * rate < st["pos"] < 0.65 * rate,
                "the playhead to get well into the loop")
        new_end = ed.drag_marker("end", int(0.4 * rate), steps=14)["loop_end"]
        s = ed.state()
        check(s["playing"] and ls <= s["pos"] < new_end < 0.45 * rate
              and s["wrap_at"] == new_end,
              "with the end dragged back past the playhead, the note plays on inside the "
              "loop as it now is (playhead %.2f s, end marker %.2f s)"
              % (s["pos"] / rate, new_end / rate))
        wraps, prev, deadline = 0, s["pos"], time.time() + 1.2
        while time.time() < deadline:
            st = ed.state()
            if not (st["playing"] and ls <= st["pos"] < new_end and st["wrap_at"] == new_end):
                raise AssertionError("the playhead left the shortened loop: %r" % st)
            wraps += st["pos"] < prev
            prev = st["pos"]
            time.sleep(0.02)
        check(wraps >= 2, "and goes round it from then on (%d wraps)" % wraps)
        out = stop_and_capture(ed) if captured else None

    if out is None:
        print("skip shortened-loop audio check: this SDL build cannot capture audio to a file")
    else:
        # What was heard: the note from its attack, sample for sample, and
        # every time it went back it went back in step.
        start, i, jumps = follow_note(out, src, ls)
        last = max(k for k, v in enumerate(out) if v != 0)
        check(last - i < int(rate * 0.005) and len(jumps) >= 4,
              "every sample heard is a sample of the note, in the order the note has them "
              "but for %d times that it goes back" % len(jumps))
        # How far it gets before the marker reaches it depends on how fast
        # the marker is dragged; it must stay well short of the old end.
        furthest = max(left for left, to in jumps)
        check(furthest < old_end - 0.2 * rate,
              "the note never runs on to where the loop ended (%.2f s): it gets no further "
              "than %.2f s" % (old_end / rate, furthest / rate))

        early = [j for j in jumps if j != (new_end, ls)]
        check(1 <= len(early) <= 14 and all(ls <= to < left and whole_loops(data, ls, left, to)
                                             for left, to in early),
              "where the marker was dragged back past the playhead, the playhead came round "
              "by the length the loop then had, or a whole number of them: %s"
              % ", ".join("%.3f s to %.3f s" % (left / rate, to / rate) for left, to in early))
        settled = jumps[len(early):]
        step = max(abs(out[k] - out[k - 1]) for k in range(start + 1, i))
        check(len(settled) >= 3 and set(settled) == {(new_end, ls)}
              and jumps[:len(early)] == early and step <= natural * 1.5,
              "from then on it is the loop as it was left, from its end (%.2f s) to its "
              "start, %d times; nothing clicks on the way (steepest step %.3f, in the note "
              "%.3f)" % (new_end / rate, len(settled), step, natural))

    # With the fade the editor opens with, and the end taken back by the keys.
    period = 113
    with Editor(capture_audio=True) as ed:
        s = ed.state()
        rate, fade = s["rate"], s["fade_frames"]
        captured = s["audio"] == "disk"
        ed.xdo("mousemove", round(ed.frame_x(1000)), round(ed.wave_y(0.3)))
        ed.drag_marker("start", int(0.2 * rate))
        s = ed.drag_marker("end", int(1.8 * rate))
        ls, old_end = s["loop_start"], s["loop_end"]
        ed.key("space")
        ed.wait(lambda st: st["playing"] and 0.5 * rate < st["pos"] < 0.65 * rate,
                "the playhead to get well into the loop")
        keys = subprocess.Popen(["xdotool", "key", "--delay", "30"] + ["ctrl+shift+Left"] * 16,
                                env=ed.env, stdout=subprocess.DEVNULL)
        seen = []
        while keys.poll() is None:
            seen.append(ed.state())
            time.sleep(0.01)
        s = ed.wait(lambda st: st["loop_end"] <= old_end - 150 * period and st["pos"] < st["loop_end"]
                    and st["wrap_at"] == st["loop_end"], "the playhead to be in the shortened loop")
        new_end = s["loop_end"]
        seen.append(s)
        passed = [st for st in seen if st["pos"] >= st["loop_end"]]
        check(is_rising_zero(data, new_end) and all(st["playing"] for st in seen)
              and max(st["pos"] for st in seen) < old_end - 0.2 * rate
              and all(st["pos"] - st["loop_end"] < 2 * fade + 0.03 * rate for st in passed),
              "the end stepped back ten zero crossings at a time, 16 times, past the playhead: "
              "the note is held, never gets near where the loop ended (%.2f s; it gets to "
              "%.2f s) and is back inside the loop within two fades whenever the end passes it"
              % (old_end / rate, max(st["pos"] for st in seen) / rate))
        # It is left to go round the shortened loop long enough for the last
        # three rounds heard, which are looked at below, to be of that loop
        # and not of the loop on its way there.
        prev, wraps, deadline = s["pos"], 0, time.time() + 3.6 * (new_end - ls) / rate
        while time.time() < deadline:
            st = ed.state()
            if not (st["playing"] and ls <= st["pos"] < new_end and st["wrap_at"] == new_end):
                raise AssertionError("the playhead left the shortened loop: %r" % st)
            wraps += st["pos"] < prev
            prev = st["pos"]
            time.sleep(0.02)
        check(wraps >= 2, "and it goes round the loop as it was left (%d wraps)" % wraps)
        out = stop_and_capture(ed) if captured else None

    if out is None:
        print("skip shortened-loop audio check: this SDL build cannot capture audio to a file")
        return
    start = next(k for k, v in enumerate(out) if v != 0) - 1
    last = max(k for k, v in enumerate(out) if v != 0)
    there = levels(src, ls - fade - period, old_end + period, period)
    heard = levels(out, start + ls, last - int(0.01 * rate) - period, period)
    dip, bump = min(there) - min(heard), max(heard) - max(there)
    step = max(abs(out[k] - out[k - 1]) for k in range(start + 1, last + 1))
    check(dip < 1.0 and bump < 1.0 and step <= natural * 1.75 + 2.0 / (fade + 1),
          "the note is heard without a gap or a cut as the loop is shortened under it (its "
          "level stays within %.2f dB below and %.2f dB above what the note has there; "
          "steepest step %.3f, in the note %.3f)" % (max(dip, 0), max(bump, 0), step, natural))
    # The last passes: each begins on the loop start and is the loop as
    # recorded, sample for sample, up to its fade.
    body = new_end - ls - fade
    tail = last - int(0.01 * rate)
    begins = [k for k in range(tail - 3 * (new_end - ls), tail - body)
              if all(abs(out[k + m] - src[ls + m]) < 1e-6 for m in range(64))]
    check(len(begins) >= 2 and all(abs(out[k + m] - src[ls + m]) < 1e-6
                                   for k in begins for m in range(body))
          and all(b - a == new_end - ls for a, b in zip(begins, begins[1:])),
          "and what is left playing is the loop as recorded, sample for sample between its "
          "fades, coming round every %d samples" % (new_end - ls))


def pitch_of(v, start, end, rate):
    """The pitch of v between two frames, in Hz, from where it crosses zero
    going up, placed between the two samples either side."""
    at = [i - 1 + v[i - 1] / (v[i - 1] - v[i])
          for i in range(start + 1, end) if v[i - 1] < 0 <= v[i]]
    return (len(at) - 1) * rate / (at[-1] - at[0])


def levels(v, a, b, period):
    """The level of v in dB over the `period` frames from each frame in
    a..b on."""
    acc = sum(x * x for x in v[a:a + period])
    found = []
    for i in range(a, b):
        found.append(10 * math.log10(max(acc, 1e-12) / period))
        acc += v[i + period] * v[i + period] - v[i] * v[i]
    return found


def shown_pitch(text):
    """The cents a pitch readout shows, above zero for sharp, and None for
    one that shows none."""
    words = text.split()
    if words == ["Pitch", "in", "tune"]:
        return 0.0
    if len(words) == 4 and words[0] == "Pitch" and words[2] == "cents":
        return float(words[1]) * {"sharp": 1, "flat": -1}[words[3]]
    return None


def test_nudge_held(data):
    """A held note whose loop is nudged with the arrow keys until it is in
    tune: a sample at a time, ten with Shift, snap on all the while. Beside
    the marker the editor shows how far the held pitch is from the recorded
    note, sharp or flat. Checked in the editor's state and in the audio it
    sends out: the note sounds on, never starts over, and comes round every
    time without a gap or a click, however far out of step the loop is on
    the way; and what is heard has the pitch that is shown."""
    src = [x / 32768.0 for x in data]
    natural = max(abs(src[i] - src[i - 1]) for i in range(1, len(src)))
    period = 113
    cycle = 112.5  # the reed's, in samples

    def cents_of(st):
        """How far a loop of this length is from a whole number of cycles
        of the reed, in cents: sharp when it is shorter."""
        length = st["loop_end"] - st["loop_start"]
        return 1200 * math.log2(round(length / cycle) * cycle / length)

    def pitch_right(st, shown=True):
        """The editor's figure is that of the loop, and is shown as it is."""
        beside = shown_pitch(st["readout_pitch"])
        return (st["pitch"] is not None and abs(st["pitch"] - cents_of(st)) < 0.2
                and (beside is not None and abs(beside - st["pitch"]) < 0.051 if shown
                     else st["readout_pitch"] == ""))
    with Editor(capture_audio=True) as ed:
        s = ed.state()
        rate = s["rate"]
        captured = s["audio"] == "disk"
        fade = s["fade_frames"]

        # A loop of an eighth of a second on zero crossings, which comes
        # round often enough to be heard at every place the keys take it to.
        ed.xdo("mousemove", round(ed.frame_x(s["frames"] // 2)), round(ed.wave_y(0.3)))
        ed.drag_marker("end", int(0.725 * rate))
        s = ed.drag_marker("start", int(0.60 * rate))
        s = ed.drag_marker("end", s["loop_end"])  # the end marker is the one the keys move
        ls, le = s["loop_start"], s["loop_end"]
        check(is_rising_zero(data, ls) and is_rising_zero(data, le) and s["active"] == "end"
              and s["fade_lag"] == 0 and s["fade_note"] == "" and fade == round(0.02 * rate),
              "a loop of %d ms on zero crossings is in step: its 20 ms fade does not glide"
              % ((le - ls) * 1000 // rate))
        ed.xdo("mousemove", round(ed.frame_x(le)), round(ed.wave_y()))
        ed.xdo("mousedown", 1)
        try:
            held_by_mouse = ed.wait(lambda st: st["readout"] != "", "the readout of a drag")
        finally:
            ed.xdo("mouseup", 1)
        check(pitch_right(held_by_mouse, shown=False) and abs(held_by_mouse["pitch"]) < 1,
              "the loop is within a cent of the recorded note (%+.2f cents); a marker held "
              "by the mouse does not show the pitch beside it" % held_by_mouse["pitch"])

        ed.key("space")
        ed.wait(lambda st: st["playing"] and st["pos"] > ls + (le - ls) // 2,
                "the note to be held in its loop")
        watch = {"stopped": False, "low": ls, "wraps": 0, "prev": 0}

        def look():
            st = ed.state()
            watch["stopped"] |= not st["playing"]
            watch["low"] = min(watch["low"], st["pos"])
            watch["wraps"] += st["pos"] < watch["prev"]
            watch["prev"] = st["pos"]
            return st

        def listen(seconds):
            deadline = time.time() + seconds
            while time.time() < deadline:
                look()
                time.sleep(0.02)
            return look()

        def held(n):
            """Presses a key n times as fast as a held key repeats."""
            return ["--delay", "30"] + n

        listen(0.4)
        ed.key("Right")
        s = look()
        check((s["loop_start"], s["loop_end"]) == (ls, le + 1) and s["playing"]
              and s["snap_hint"] == -1 and not is_rising_zero(data, le + 1),
              "with the note held and snap on, Right moves the loop end one sample on")
        check(s["fade_lag"] == 1 and s["fade_note"] == "glide 1 sample"
              and s["readout"] == "Loop %.2f ms" % ((le + 1 - ls) * 1000.0 / rate),
              "the loop is now a sample out of step, and the editor says its fade glides by "
              "that (%s)" % s["fade_note"])
        check(pitch_right(s) and -2 < s["pitch"] < -0.3 and s["readout_pitch"].endswith(" cents flat"),
              "beside the marker it says how far the held pitch now is from the recorded "
              "note, and which way (%s, for a loop of %d samples made one longer)"
              % (s["readout_pitch"], le - ls))

        ed.xdo("key", *held(["Right"] * 39))
        s = ed.wait(lambda st: st["loop_end"] == le + 40, "the end to follow the key held down")
        check(s["playing"] and s["fade_lag"] == 40 and s["fade_note"] == "glide 40 samples",
              "held down, the key takes the end 40 samples on, a sample at a time; the fade "
              "glides as far")
        check(pitch_right(s) and s["pitch"] < -20 and s["readout_pitch"].endswith(" cents flat"),
              "the pitch shown follows the key: %s, with the glide count still beside the "
              "fade box" % s["readout_pitch"])
        listen(0.5)

        ed.key("shift+Right")
        ed.key("shift+Right")
        s = look()
        check(s["loop_end"] == le + 60 and s["playing"] and s["fade_lag"] in (-52, -53)
              and s["fade_note"] == "glide %d samples" % -s["fade_lag"],
              "Shift+Right moves it ten samples at a time; past half a cycle out of step, "
              "the fade glides the other, shorter way (%d samples)" % s["fade_lag"])
        check(pitch_right(s) and s["pitch"] > 20 and s["readout_pitch"].endswith(" cents sharp"),
              "and the held pitch is then sharp of the recorded note, not flat (%s)"
              % s["readout_pitch"])
        listen(0.5)

        ed.key("ctrl+Right")
        s = look()
        over = s["loop_end"] - (le + 60)
        check(is_rising_zero(data, s["loop_end"]) and s["loop_end"] - le in (period - 1, period)
              and abs(s["fade_lag"]) <= 1 and s["playing"],
              "Ctrl+Right takes it to the next zero crossing, a cycle on from where it "
              "began and in step again")
        ed.xdo("key", *held(["shift+Left"] * (over // 10) + ["Left"] * (over % 10)))
        s = ed.wait(lambda st: st["loop_end"] == le + 60, "the end to go back where it was")
        listen(0.3)

        # The loop start, in the same way.
        ed.key("Tab")
        ed.key("Tab")
        check(ed.state()["active"] == "start", "Tab chooses the start marker for the keys")
        ed.xdo("key", *held(["Left"] * 12))
        ed.wait(lambda st: st["loop_start"] == ls - 12, "the start to follow the key held down")
        ed.key("shift+Left")
        s = look()
        check((s["loop_start"], s["loop_end"]) == (ls - 22, le + 60) and s["playing"]
              and s["fade_lag"] in (-30, -31),
              "Left moves the loop start a sample at a time and Shift+Left ten, while the "
              "note is held (the loop is now %d samples out of step)" % s["fade_lag"])
        listen(0.5)

        # Into tune: on by ear, here by the figure, until the glide is gone.
        out_of_tune = s["match"]
        ed.xdo("key", *held(["Left"] * -s["fade_lag"]))
        s = ed.wait(lambda st: st["loop_start"] == ls - 22 + s["fade_lag"],
                    "the start to be nudged into step")
        check(abs(s["fade_lag"]) <= 1 and s["match"] > 0.9 > out_of_tune and s["playing"],
              "nudged that many samples further, the loop is in step: no glide is left, and "
              "its match is %.0f%% (it was %.0f%%)" % (s["match"] * 100, out_of_tune * 100))
        check(pitch_right(s) and abs(s["pitch"]) < 1,
              "and the pitch shown has come back to the recorded note (%s)" % s["readout_pitch"])
        final = (s["loop_start"], s["loop_end"])
        in_tune = s["pitch"]
        s = listen(0.8)
        check(not watch["stopped"] and watch["low"] >= final[0] - fade and watch["wraps"] >= 8
              and final[0] <= s["pos"] < final[1] and s["wrap_at"] == final[1],
              "the note was held all the while (%d times round seen, playhead never before "
              "%.3f s) and goes round the loop as it now is"
              % (watch["wraps"], watch["low"] / rate))
        out = stop_and_capture(ed) if captured else None

    if out is None:
        print("skip nudged-note audio check: this SDL build cannot capture audio to a file")
        return
    start = next(i for i, v in enumerate(out) if v != 0) - 1
    last = max(k for k, v in enumerate(out) if v != 0)
    first_fade = start + le - fade
    check(all(abs(out[start + k] - src[k]) < 1e-6 for k in range(le - fade)),
          "what was heard begins with the attack and the note up to the loop's first fade, "
          "sample for sample")

    # The level of the note, a cycle at a time, from the first fade to where
    # it was stopped, against the level the recording has where the loop was.
    there = levels(src, final[0] - fade - period, le + 2 * period, period)
    heard = levels(out, first_fade - period, last - int(0.01 * rate) - period, period)
    dip, bump = min(there) - min(heard), max(heard) - max(there)
    check(len(heard) > 4 * rate and dip < 1.0 and bump < 1.0,
          "the note sounds on for the %.1f s it is held, with no gap where the loop comes "
          "round and no start over: its level never falls more than %.2f dB below, nor "
          "rises more than %.2f dB above, the level the note has there"
          % (len(heard) / rate, max(dip, 0), max(bump, 0)))
    step = max(abs(out[i] - out[i - 1]) for i in range(start + 1, last + 1))
    check(step <= natural * 1.75 + 2.0 / (fade + 1),
          "and nothing clicks, at the loop point or when a key is pressed (steepest step "
          "%.3f, in the note %.3f)" % (step, natural))
    # The loop as it was left, over the last passes before the note was stopped.
    length = final[1] - final[0]
    recorded = pitch_of(src, final[0] - 1000, final[1] + 1000, rate)
    heard = 1200 * math.log2(pitch_of(out, last - int(0.01 * rate) - 4 * length,
                                      last - int(0.01 * rate), rate) / recorded)
    check(abs(heard - in_tune) < 0.3,
          "the held part ends up at the pitch the editor shows for it: %+.2f cents from the "
          "recorded note as heard, %+.2f as shown" % (heard, in_tune))


def test_slide_held(data):
    """A held note whose whole loop is nudged along the note with the arrow
    keys, a sample at a time and ten with Shift, to hear where it sits best.
    The loop keeps its length, so the pitch that is held stays where it was:
    the figure beside the loop says so all the while the keys go, for a loop
    that is in tune and for one that is not. Checked in the editor's state
    and in the audio it sends out."""
    src = [x / 32768.0 for x in data]
    natural = max(abs(src[i] - src[i - 1]) for i in range(1, len(src)))
    period = 113
    with Editor(capture_audio=True) as ed:
        s = ed.state()
        rate = s["rate"]
        captured = s["audio"] == "disk"
        fade = s["fade_frames"]

        ed.xdo("mousemove", round(ed.frame_x(s["frames"] // 2)), round(ed.wave_y(0.3)))
        ed.drag_marker("end", int(0.725 * rate))
        s = ed.drag_marker("start", int(0.60 * rate))
        s = ed.drag_marker("end", s["loop_end"])
        ls, le = s["loop_start"], s["loop_end"]
        length = le - ls
        ed.key("space")
        ed.wait(lambda st: st["playing"] and st["pos"] > ls + length // 2,
                "the note to be held in its loop")
        watch = {"stopped": False, "low": ls, "wraps": 0, "prev": 0}

        def look():
            st = ed.state()
            watch["stopped"] |= not st["playing"]
            watch["low"] = min(watch["low"], st["pos"])
            watch["wraps"] += st["pos"] < watch["prev"]
            watch["prev"] = st["pos"]
            return st

        def listen(seconds):
            deadline = time.time() + seconds
            while time.time() < deadline:
                look()
                time.sleep(0.02)
            return look()

        def hold(key, times):
            """Holds a key down for that many repeats, and returns what the
            editor showed from its first press on."""
            at = look()["loop_start"], look()["loop_end"]
            keys = subprocess.Popen(["xdotool", "key", "--delay", "30"] + [key] * times,
                                    env=ed.env, stdout=subprocess.DEVNULL)
            seen = []
            while keys.poll() is None:
                st = look()
                if seen or (st["loop_start"], st["loop_end"]) != at:
                    seen.append(st)
                time.sleep(0.02)
            time.sleep(0.15)
            seen.append(look())
            return seen

        def where(st):
            return "Loop %.2f ms from %.4f s" % (length * 1000.0 / rate, st["loop_start"] / rate)

        def steady(seen, pitch, text, glide):
            """All the while: the same length, the same pitch, shown beside
            the loop, and the same glide count beside the fade box."""
            return all(st["loop_end"] - st["loop_start"] == length and st["playing"]
                       and st["active"] == "loop" and st["readout"] == where(st)
                       and st["pitch"] is not None and abs(st["pitch"] - pitch) < 0.02
                       and st["readout_pitch"] == text and st["fade_note"] == glide
                       for st in seen)

        # The whole loop is what the keys move once Tab has gone on from
        # the end marker to it.
        ed.key("Tab")
        s = listen(0.3)
        in_tune = s["pitch"]
        check(s["active"] == "loop" and (s["loop_start"], s["loop_end"]) == (ls, le)
              and s["readout"] == "" and abs(in_tune) < 1,
              "with the note held, Tab chooses the whole loop for the arrow keys and moves "
              "nothing (the loop is %+.3f cents from the recorded note)" % in_tune)
        ed.key("Right")
        s = look()
        check((s["loop_start"], s["loop_end"]) == (ls + 1, le + 1) and s["snap_hint"] == -1
              and steady([s], in_tune, "Pitch in tune", ""),
              "Right moves both ends of the loop one sample on, snap on or not, and beside "
              "the loop it says where it now starts and that the held pitch is as it was (%s, %s)"
              % (s["readout"], s["readout_pitch"]))
        seen = hold("Right", 59)
        s = seen[-1]
        check(s["loop_start"] == ls + 60 and len({st["loop_start"] for st in seen}) > 10
              and steady(seen, in_tune, "Pitch in tune", ""),
              "held down, the key takes the loop 60 samples along a sample at a time: the "
              "length never changes, the note sounds on, and the pitch line stays up and stays "
              "put all the while (seen at %d places)" % len({st["loop_start"] for st in seen}))
        seen = hold("shift+Left", 9)
        s = seen[-1]
        check(s["loop_start"] == ls - 30 and steady(seen, in_tune, "Pitch in tune", ""),
              "Shift+Left takes it back ten samples at a time, with the same length and the "
              "same pitch")
        seen = hold("shift+Right", 3)
        check(seen[-1]["loop_start"] == ls, "and Shift+Right on again, to where it began")
        listen(0.3)

        # A loop that is out of tune stays as far out, wherever it is put.
        ed.key("Tab")
        ed.key("Tab")
        s = hold("Right", 17)[-1]
        flat, text, glide = s["pitch"], s["readout_pitch"], s["fade_note"]
        length = le + 17 - ls
        check(s["active"] == "end" and s["loop_end"] == le + 17 and -12 < flat < -10
              and shown_pitch(text) is not None and abs(shown_pitch(text) - flat) < 0.051
              and glide == "glide 17 samples",
              "the end marker nudged 17 samples on makes the loop flat (%s, %s)" % (text, glide))
        ed.key("Tab")
        seen = hold("Left", 40) + hold("shift+Right", 9) + hold("shift+Left", 5)
        s = seen[-1]
        check(s["loop_start"] == ls and len({st["loop_start"] for st in seen}) > 10
              and steady(seen, flat, text, glide),
              "the whole of that loop nudged back and forth along the note: it stays %s "
              "throughout, and its fade goes on gliding the same 17 samples" % text[6:])
        s = listen(1.0)
        check(s["readout_pitch"] == text and s["readout"] == where(s),
              "a second after the last key the pitch line is still up beside the loop")
        s = ed.wait(lambda st: st["readout"] == "" and st["readout_pitch"] == "",
                    "the readout to go once the keys are left alone", timeout=4)
        check(s["pitch"] is not None and abs(s["pitch"] - flat) < 0.02,
              "it goes a few seconds after the last key; the seam panel goes on showing "
              "the pitch")
        s = listen(1.3)
        check(not watch["stopped"] and watch["low"] >= ls - 30 - fade and watch["wraps"] >= 20
              and ls <= s["pos"] < le + 17 and s["wrap_at"] == le + 17,
              "the note was held all the while (%d times round seen, playhead never before "
              "%.3f s) and goes round the loop where it now is"
              % (watch["wraps"], watch["low"] / rate))
        out = stop_and_capture(ed) if captured else None

    if out is None:
        print("skip slid-loop audio check: this SDL build cannot capture audio to a file")
        return
    start = next(i for i, v in enumerate(out) if v != 0) - 1
    last = max(k for k, v in enumerate(out) if v != 0)
    check(all(abs(out[start + k] - src[k]) < 1e-6 for k in range(le - fade)),
          "what was heard begins with the attack and the note up to the loop's first fade, "
          "sample for sample")
    there = levels(src, ls - 30 - fade - period, le + 77 + 2 * period, period)
    heard = levels(out, start + le - fade - period, last - int(0.01 * rate) - period, period)
    dip, bump = min(there) - min(heard), max(heard) - max(there)
    step = max(abs(out[i] - out[i - 1]) for i in range(start + 1, last + 1))
    check(len(heard) > 6 * rate and dip < 1.0 and bump < 1.0
          and step <= natural * 1.75 + 2.0 / (fade + 1),
          "the note sounds on for the %.1f s the loop is moved under it, with no gap and no "
          "start over (its level stays within %.2f dB below and %.2f dB above what the note "
          "has there), and nothing clicks (steepest step %.3f, in the note %.3f)"
          % (len(heard) / rate, max(dip, 0), max(bump, 0), step, natural))
    recorded = pitch_of(src, ls - 1000, le + 1000, rate)
    heard = 1200 * math.log2(pitch_of(out, last - int(0.01 * rate) - 8 * length,
                                      last - int(0.01 * rate), rate) / recorded)
    check(abs(heard - flat) < 0.3,
          "the held part ends at the pitch shown for it all along: %+.2f cents from the "
          "recorded note as heard, %+.2f as shown" % (heard, flat))


def test_length_readout(data):
    """While a marker is moved on its own, by a drag or by the arrow keys, the
    loop length in ms is shown beside it, and under it how well the end of
    the loop it makes matches its start."""
    with Editor() as ed:
        s = ed.state()
        rate, y = s["rate"], round(ed.wave_y(0.4))
        check(s["readout"] == "" and s["readout_match"] == "",
              "no loop length or match is shown beside a marker at rest")

        def matched(st):
            want = match_of(data, st["loop_start"], st["loop_end"],
                            max(st["fade_frames"], rate // 100))
            return (st["readout_match"] == match_text(st["match"])
                    and abs(st["match"] - want) < 1e-6)

        def expected(st):
            return "Loop %.2f ms" % ((st["loop_end"] - st["loop_start"]) * 1000.0 / rate)

        def beside(st, which):
            bx, by, bw, bh = st["readout_box"]
            mx = (st["loop_" + which] - st["view_start"]) / st["spp"]
            gap = mx - (bx + bw) if which == "end" else bx - mx
            return (0 <= gap <= 12 and bx >= 0 and bx + bw <= st["wave"][2]
                    and by >= 0 and by + bh <= st["wave"][3])

        for which, dx in (("end", -150), ("start", 110)):
            x = round(ed.frame_x(ed.state()["loop_" + which]))
            before = ed.state()
            ed.xdo("mousemove", x, y)
            ed.xdo("mousedown", 1)
            try:
                s = ed.wait(lambda st: st["readout"] != "", "the loop length to appear")
                check(s["readout"] == expected(s) and beside(s, which) and matched(s),
                      "pressing the %s marker shows the loop length beside it, and the match "
                      "(%s, %s)" % (which, s["readout"], s["readout_match"]))
                seen, figures = {s["readout"]}, [s["readout_match"]]
                for step in range(1, 6):
                    ed.xdo("mousemove", x + dx * step // 5, y)
                    s = ed.wait(lambda st: st["readout"] == expected(st), "the readout to update")
                    time.sleep(0.06)
                    s = ed.state()
                    if s["readout"] != expected(s) or not beside(s, which) or not matched(s):
                        raise AssertionError("readout out of step with the loop: %r" % s)
                    seen.add(s["readout"])
                    figures.append(s["readout_match"])
                check(len(seen) >= 4 and s["loop_" + which] != before["loop_" + which],
                      "the length follows the %s marker as it is dragged (now %s)"
                      % (which, s["readout"]))
                check(len(set(figures)) >= 3,
                      "and so does the match of the loop it makes: %s"
                      % ", ".join(f[6:] for f in figures))
            finally:
                ed.xdo("mouseup", 1)
            s = ed.wait(lambda st: st["readout"] == "" and st["readout_match"] == "",
                        "the loop length and match to hide on release")

            # Trimmed with the arrow keys, the marker shows them as well.
            at = s["loop_" + which]
            ed.key("Right")
            s = ed.wait(lambda st: st["loop_" + which] > at and st["readout"] == expected(st)
                        and beside(st, which) and matched(st),
                        "the match to be shown beside the %s marker after an arrow key" % which)
            check(s["active"] == which and s["loop_" + ("start" if which == "end" else "end")]
                  == before["loop_" + ("start" if which == "end" else "end")],
                  "an arrow key moves the %s marker alone and shows the length and match of "
                  "that loop beside it (%s, %s)" % (which, s["readout"], s["readout_match"]))
            ed.key("Tab")
            ed.wait(lambda st: st["readout"] == "" and st["readout_match"] == "",
                    "the figures to go when Tab moves on", timeout=1.5)
        check(True, "the loop length and match disappear when the marker is released, and "
              "when Tab chooses something else")


def sounds(out, rate, gap=0.1):
    """The stretches of captured output that are not silence, as (first,
    last + 1), taking silences shorter than `gap` seconds as part of one."""
    found, first, last = [], None, None
    for i, v in enumerate(out):
        if v == 0:
            continue
        if first is not None and i - last > gap * rate:
            found.append((first, last + 1))
            first = None
        if first is None:
            first = i
        last = i
    if first is not None:
        found.append((first, last + 1))
    return found


def sped_up(v, pos):
    """A stretch of output at a place between two of its samples, worked out
    the long way: every sample within 32 of the place, weighed by the sinc
    that passes all that a recording holds. Before the stretch is silence."""
    i0, acc, total = math.floor(pos), 0.0, 0.0
    for k in range(i0 - 31, i0 + 33):
        t = pos - k
        w = (1.0 if abs(t) < 1e-9 else math.sin(math.pi * t) / (math.pi * t)) \
            * (0.5 + 0.5 * math.cos(math.pi * t / 32))
        total += w
        if 0 <= k < len(v):
            acc += w * v[k]
    return acc / total


def tone(v, a, b, hz, rate):
    """How much of v between two frames is a tone of that pitch."""
    re = sum(v[i] * math.cos(2 * math.pi * hz * i / rate) for i in range(a, b))
    im = sum(v[i] * math.sin(2 * math.pi * hz * i / rate) for i in range(a, b))
    return 2 * math.hypot(re, im) / (b - a)


def key_named(st, name):
    return next(k for k in st["keys"] if k[1] == name)


def key_spot(st, name):
    """A place to press a key with the mouse: clear of the black keys that
    lie over a white one."""
    note, _, x, y, w, h, _ = key_named(st, name)
    return x + w // 2, y + h - 10


def test_keyboard(data):
    """Plays the looped note from the keyboard along the bottom, with the
    computer keyboard and with the mouse: the root key must sound the note as
    recorded, a fifth above it a fifth higher with the loop coming round as
    it does on the root, and the root must be settable."""
    src = [x / 32768.0 for x in data]
    with Editor(capture_audio=True) as ed:
        s = ed.set_release("fade")  # a note let go dies away; test_release has the rest
        capture = s["audio"] == "disk"
        if not capture:
            print("skip keyboard audio checks: this SDL build cannot capture audio to a file")
        rate = s["rate"]

        # The keyboard lies along the bottom, under everything else, and
        # every key bears its name.
        kx, ky, kw, kh = s["keyboard"]
        check(ky >= s["wave"][1] + s["wave"][3] and kw > 0.8 * s["wave"][2]
              and all(ky <= k[3] and k[3] + k[5] == ky + kh for k in s["keys"] if "#" not in k[1]),
              "a keyboard lies along the bottom of the bench (%d keys)" % len(s["keys"]))
        names = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]
        check(len(s["keys"]) >= 37
              and all(k[1] == "%s%d" % (names[k[0] % 12], k[0] // 12 - 1) for k in s["keys"])
              and [k[0] for k in s["keys"]] == list(range(s["keys"][0][0], s["keys"][-1][0] + 1)),
              "each key is labelled with its note name, from %s to %s"
              % (s["keys"][0][1], s["keys"][-1][1]))
        whites = [k for k in s["keys"] if "#" not in k[1]]
        blacks = [k for k in s["keys"] if "#" in k[1]]
        check(all(a[2] + a[4] == b[2] for a, b in zip(whites, whites[1:]))
              and all(k[5] < whites[0][5] and k[4] < whites[0][4] for k in blacks)
              and all(key_named(s, k[1][0] + k[1][2:])[2] < k[2] + k[4] // 2
                      < key_named(s, k[1][0] + k[1][2:])[2] + 2 * whites[0][4] for k in blacks),
              "the white keys lie side by side with the black keys over the gaps between them")

        # The reed is a G: the root is found to be G3, which is 196 Hz.
        check(s["root"] == 55 and s["root_name"] == "G3" and not s["modified"],
              "the root note of a newly opened note is the key nearest to its pitch: %s"
              % s["root_name"])
        shown = "".join(k[6] for k in s["keys"] if k[6])
        check(key_named(s, "G2")[6] == "Z" and key_named(s, "G#2")[6] == "S"
              and key_named(s, "G3")[6] == "," and key_named(s, "D4")[6] == "W"
              and key_named(s, "G4")[6] == "T" and key_named(s, "G5")[6] == "]"
              and key_named(s, "F#2")[6] == "" and key_named(s, "G#5")[6] == ""
              and shown == "ZSXDCVGBHNMK,L.;/Q2W3ER5T6Y7UI9O0P[=]" and s["type_base"] == 43,
              "the keys show which computer keys play them, from an octave below the root "
              "to two octaves above it: %s" % shown)
        px = ed.pixels()
        if px:
            def tint(name):
                _, _, x, y, w, h, _ = key_named(ed.state(), name)
                return px(x + 3, y + h - 6)
            g, a = tint("G3"), tint("A3")
            check(g[2] > g[0] + 40 and abs(a[2] - a[0]) < 30 and min(a) > 180,
                  "the root key is marked out from the others (%r against %r)" % (g, a))

        # A short loop, so that a held key comes round it many times.
        ed.drag_marker("end", int(0.8 * rate))
        s = ed.drag_marker("start", int(0.6 * rate))
        ls, le, lag = s["loop_start"], s["loop_end"], s["fade_lag"]

        # The root key on the computer keyboard, held long enough for the
        # key to repeat: one note, struck once, holding in its loop.
        ed.xdo("keydown", "comma")
        ed.wait(lambda st: st["held"] == [55] and st["voices"] == 1 and st["note"] == 55,
                "the root key to sound")
        time.sleep(1.9)
        st = ed.state()
        check(st["held"] == [55] and st["voices"] == 1 and ls <= st["note_pos"] < le,
              "holding the comma holds one note in its loop, however long the key repeats")
        check(st["status"].startswith("Playing G3") and not st["playing"]
              and st["shown_note"] == 55,
              "the playhead follows the key that is down: %r" % st["status"])
        px = ed.pixels()
        if px:
            _, _, x, y, w, h, _ = key_named(st, "G3")
            lit = px(x + 3, y + h - 6)
            check(lit[0] > 200 and lit[0] > lit[2] + 40, "the key that is down is lit (%r)" % (lit,))
        ed.xdo("keyup", "comma")
        st = ed.wait(lambda st: st["held"] == [] and st["voices"] == 0
                     and st["shown_note"] == -1, "the note to die away")
        check(st["status"].startswith("Stopped") and st["shown_note"] == -1,
              "letting go of the key lets the note go")
        time.sleep(0.3)

        # A fifth above, on the computer keyboard.
        ed.xdo("keydown", "w")
        ed.wait(lambda st: st["held"] == [62] and st["note"] == 62, "the fifth to sound")
        time.sleep(1.6)
        ed.xdo("keyup", "w")
        ed.wait(lambda st: st["voices"] == 0, "the fifth to die away")
        time.sleep(0.3)

        # An octave above, with the mouse; then sliding from key to key.
        x, y = key_spot(s, "G4")
        ed.xdo("mousemove", x, y)
        ed.xdo("mousedown", 1)
        st = ed.wait(lambda st: st["held"] == [67] and st["note"] == 67 and st["shown_note"] == 67,
                     "the mouse to press G4")
        check(st["voices"] == 1 and st["status"].startswith("Playing G4"),
              "pressing a key with the mouse sounds it")
        time.sleep(1.0)
        ed.xdo("mouseup", 1)
        ed.wait(lambda st: st["held"] == [] and st["voices"] == 0, "the mouse to let go")
        time.sleep(0.3)
        x, y = key_spot(s, "C#4")
        ed.xdo("mousemove", x, key_named(s, "C#4")[3] + 20)
        ed.xdo("mousedown", 1)
        ed.wait(lambda st: st["held"] == [61], "the mouse to press a black key")
        ed.xdo("mousemove", x, key_spot(s, "D4")[1])
        ed.wait(lambda st: st["held"] in ([60], [62]),
                "the mouse to slide off the black key onto the white key under it")
        for name in ("D4", "E4"):
            ed.xdo("mousemove", *key_spot(s, name))
            ed.wait(lambda st: st["held"] == [key_named(s, name)[0]], "the mouse to slide to " + name)
        check(True, "sliding over the keys with the button down plays each in turn, black keys "
                    "where they lie over the white")
        ed.xdo("mouseup", 1)
        ed.wait(lambda st: st["held"] == [] and st["voices"] == 0, "the slide to end")
        time.sleep(0.3)

        # Two keys at once are two notes; the playhead goes with the newest
        # that is down. The loop can be nudged under them.
        ed.xdo("keydown", "comma")
        ed.wait(lambda st: st["held"] == [55], "the root to sound again")
        time.sleep(0.4)
        ed.xdo("keydown", "w")
        st = ed.wait(lambda st: st["held"] == [55, 62] and st["voices"] == 2 and st["note"] == 62,
                     "the fifth to sound over it")
        check(True, "two keys held are two notes sounding together")
        time.sleep(0.5)
        ed.key("Left")
        st = ed.wait(lambda st: st["loop_start"] == ls - 1, "the loop start to be nudged")
        check(st["held"] == [55, 62] and st["voices"] == 2,
              "the arrow keys nudge the loop while keys are held")
        ed.key("Right")
        ed.xdo("keyup", "w")
        st = ed.wait(lambda st: st["held"] == [55] and st["note"] == 55 and st["voices"] == 1,
                     "the fifth to die away under the root")
        check(st["loop_start"] == ls and ls <= st["note_pos"] < le,
              "letting go of one key leaves the other holding")
        ed.xdo("keyup", "comma")
        ed.wait(lambda st: st["voices"] == 0, "the root to die away")
        time.sleep(0.3)

        # The ends of what the computer keys reach: an octave below the
        # root on Z, two octaves above it on ].
        for name, note in (("z", 43), ("bracketright", 79)):
            ed.xdo("keydown", name)
            ed.wait(lambda st: st["held"] == [note] and st["voices"] == 1, "%s to sound" % name)
            time.sleep(0.6)
            ed.xdo("keyup", name)
            ed.wait(lambda st: st["held"] == [] and st["voices"] == 0, "it to die away")
            time.sleep(0.3)
        check(True, "Z plays the octave below the root and ] the second octave above it")

        # Page Up takes the playing keys up an octave.
        ed.key("Page_Up")
        st = ed.wait(lambda st: st["type_base"] == 55, "the playing keys to go up an octave")
        check(key_named(st, "G3")[6] == "Z" and key_named(st, "G4")[6] == ","
              and key_named(st, "G2")[6] == "",
              "Page Up takes the playing keys up an octave")
        ed.key("Page_Down")
        ed.wait(lambda st: st["type_base"] == 43, "the playing keys to come back down")

        # The root note: typed as a note. Letters typed there are its name,
        # and play nothing.
        x, y, w, h = st["root_box"]
        ed.xdo("mousemove", x + 16, y + h // 2)
        ed.xdo("click", 1)
        ed.wait(lambda st: st["root_typing"], "the root box to take the keyboard")
        ed.xdo("key", "ctrl+a")
        ed.xdo("type", "e3")
        time.sleep(0.2)
        st = ed.state()
        check(st["root"] == 55 and st["held"] == [] and st["voices"] == 0,
              "typing a note into the root box plays nothing")
        ed.xdo("key", "Return")
        st = ed.wait(lambda st: st["root"] == 52 and not st["root_typing"], "the root to be E3")
        check(st["root_name"] == "E3" and st["modified"] and st["type_base"] == 40
              and key_named(st, "E3")[6] == "," and key_named(st, "E2")[6] == "Z"
              and key_named(st, "E5")[6] == "]",
              "a note typed into the root box becomes the root note, to be saved, and the "
              "computer keys go with it")
        ed.xdo("mousemove", x + 16, y + h // 2)
        ed.xdo("click", 1)
        ed.wait(lambda st: st["root_typing"], "the root box to take the keyboard again")
        ed.xdo("key", "ctrl+a")
        ed.xdo("type", "x9")
        ed.xdo("key", "Return")
        st = ed.wait(lambda st: not st["root_typing"], "the root box to give the keyboard back")
        check(st["root"] == 52, "what is not a note leaves the root as it was")
        ed.xdo("click", 4)
        ed.xdo("click", 4)
        st = ed.wait(lambda st: st["root"] == 54, "the root to step up")
        ed.xdo("click", 5)
        st = ed.wait(lambda st: st["root"] == 53, "the root to step down")
        check(st["root_name"] == "F3" and not st["root_typing"],
              "scrolling over the root box steps the root a key at a time")
        ed.set_root("e3")

        # With the root on E3 the E3 key plays the note as recorded, and the
        # G3 key plays it three semitones up.
        ed.xdo("mousemove", round(ed.frame_x(s["frames"] // 2)), round(ed.wave_y(0.3)))
        ed.xdo("keydown", "comma")
        ed.wait(lambda st: st["held"] == [52], "the new root key to sound")
        time.sleep(1.2)
        ed.xdo("keyup", "comma")
        ed.wait(lambda st: st["voices"] == 0, "it to die away")
        time.sleep(0.3)
        ed.xdo("keydown", "slash")
        ed.wait(lambda st: st["held"] == [55], "G3 to sound")
        time.sleep(1.0)
        ed.xdo("keyup", "slash")
        ed.wait(lambda st: st["voices"] == 0, "it to die away")
        time.sleep(0.3)

        # The letters that did something in the editor play now, and do it
        # with Ctrl held.
        ed.xdo("keydown", "f")
        st = ed.wait(lambda st: st["held"] == [44], "F to play")
        check(abs(st["spp"] - s["spp"]) < 1e-6 * s["spp"], "F and the other letters play")
        ed.xdo("keyup", "f")
        ed.wait(lambda st: st["voices"] == 0, "it to die away")
        ed.key("ctrl+z")
        zoomed = ed.wait(lambda st: st["spp"] < 0.5 * s["spp"], "Ctrl+Z to zoom to the loop")
        ed.key("ctrl+f")
        ed.wait(lambda st: st["spp"] > 0.9 * s["spp"], "Ctrl+F to show all")
        ed.key("ctrl+equal")
        closer = ed.wait(lambda st: st["spp"] < 0.6 * s["spp"], "Ctrl and = to zoom in")
        ed.key("ctrl+minus")
        ed.wait(lambda st: st["spp"] > 0.9 * s["spp"], "Ctrl and - to zoom out")
        check(zoomed["voices"] == 0 and zoomed["held"] == [] and closer["voices"] == 0,
              "with Ctrl held Z and F zoom to the loop and show the whole note, = and - "
              "zoom in and out, and nothing plays")

        # A key held while the loop end is taken back past the playhead goes
        # on round the shortened loop: with Shift held to place the marker
        # freely, when the key goes on repeating with Shift, and stepped back
        # with Ctrl and Shift. The key stays the key of its note throughout:
        # O held does not open a file when Ctrl comes down beside it.
        time.sleep(0.3)
        ed.set_root("g3")
        ed.xdo("mousemove", round(ed.frame_x(s["frames"] // 2)), round(ed.wave_y(0.3)))
        ed.drag_marker("start", int(0.2 * rate))
        wide = ed.drag_marker("end", int(1.8 * rate))
        for name, note in (("l", 56), ("o", 74)):
            ed.drag_marker("end", wide["loop_end"])
            ed.xdo("keydown", name)
            ed.wait(lambda st: st["held"] == [note] and wide["loop_start"] + 0.3 * rate
                    < st["note_pos"] < wide["loop_start"] + 0.9 * rate,
                    "%s to get well into the loop" % name.upper())
            if name == "l":
                ed.xdo("keydown", "shift")
                time.sleep(0.7)  # the held key repeats with Shift down
                ed.xdo("keyup", "shift")
                st = ed.drag_marker("end", int(0.4 * rate), steps=30, shift=True)
                how = "dragged back with Shift"
            else:
                ed.xdo("keydown", "ctrl")
                time.sleep(0.7)  # the held key repeats with Ctrl down
                ed.xdo("keyup", "ctrl")
                for _ in range(4):
                    ed.key("ctrl+shift+Left")
                st = ed.drag_marker("end", int(0.4 * rate), steps=30)
                how = "stepped back with Ctrl and Shift, then dragged"
            short = (st["loop_start"], st["loop_end"])
            seen, deadline = [], time.time() + 1.5
            while time.time() < deadline:
                seen.append(ed.state())
                time.sleep(0.03)
            wraps = sum(b["note_pos"] < a["note_pos"] for a, b in zip(seen, seen[1:]))
            check(short[1] < 0.45 * rate
                  and all(st["held"] == [note] and st["voices"] == 1
                          and (st["loop_start"], st["loop_end"]) == short
                          and short[0] <= st["note_pos"] < short[1] for st in seen)
                  and wraps >= 3,
                  "with %s held and the loop end %s past the playhead, the note goes on round "
                  "the shortened loop (%d times in 1.5 s)" % (name.upper(), how, wraps))
            ed.xdo("keyup", name)
            ed.wait(lambda st: st["voices"] == 0, "it to die away")
            time.sleep(0.3)

        # The keys play with Shift down as without.
        ed.xdo("keydown", "shift")
        ed.xdo("keydown", "l")
        ed.xdo("keydown", "comma")
        st = ed.wait(lambda st: st["held"] == [55, 56] and st["voices"] == 2,
                     "L and the comma to play with Shift down")
        time.sleep(0.4)
        st = ed.state()
        check(st["held"] == [55, 56] and st["voices"] == 2,
              "with Shift down the keys play as they do without it")
        ed.xdo("keyup", "comma")
        ed.xdo("keyup", "l")
        ed.xdo("keyup", "shift")
        ed.wait(lambda st: st["voices"] == 0 and st["held"] == [], "them to die away")

        time.sleep(0.3)
        ed.app.terminate()
        ed.app.wait(timeout=5)
        out = ed.captured_audio() if capture else None

    if not capture:
        return
    notes = [out[a:b] for a, b in sounds(out, rate)]
    check(len(notes) == 13, "what was heard is what was played, with silence between: three "
          "single notes, a slide, two notes together, seven more single notes and two "
          "together (%d)" % len(notes))
    check(all(len(notes[k]) > 2.5 * rate for k in (10, 11)),
          "the notes held while the loop end was taken back sounded until their keys were "
          "let go (%.1f s and %.1f s)" % (len(notes[10]) / rate, len(notes[11]) / rate))
    root, fifth, octave = notes[0], notes[1], notes[2]
    release = 0.06 * rate

    # The root key: the note as recorded from its first sample, the attack
    # once and then the loop with its fade, until the key is let go.
    def as_recorded(note):
        start, i, passes, _ = follow_faded([0.0] + list(note), src, rate, ls, le, lag)
        return i - 1, passes
    held, passes = as_recorded(root)
    check(held > 1.8 * rate and len(passes) >= 6 and all(n > 0 for n, _, _ in passes),
          "the root key plays the note as recorded, sample for sample: the attack once, then "
          "%d times round the loop with its fade (%.2f s)" % (len(passes), held / rate))
    check(0.5 * release < len(root) - held <= release + 2,
          "let go, it dies away in %.0f ms" % ((len(root) - held) * 1000 / rate))

    # A fifth above it is the same thing at the speed of a fifth: the pitch,
    # and all that the root key played, attack and loop, read at that speed.
    ratio = 2 ** (7 / 12)
    a, b = int(0.7 * rate), int(1.4 * rate)
    cents = 1200 * math.log2(pitch_of(fifth, a, b, rate) / pitch_of(root, a, b, rate))
    check(abs(cents - 700) < 1.0,
          "a fifth above the root sounds a fifth above it: %.2f cents" % cents)
    n = int(min(1.3 * rate, (held - 40) / ratio))
    peak = max(abs(v) for v in fifth[:n])
    # The first sample of the note is silence, so what was captured of it
    # begins a sample or two into what was played.
    whole = [0.0] + list(root)
    worst = min(max(abs(fifth[i - late] - sped_up(whole, i * ratio)) for i in range(3, n, 3))
                for late in (0, 1, 2))
    rounds = int((n * ratio - ls) / (le - ls))
    check(worst < 0.003 * peak and rounds >= 5,
          "and is the root key's note at that speed, the attack and %d times round the loop: "
          "within %.3f%% of its peak" % (rounds, 100 * worst / peak))
    period = round(rate / pitch_of(fifth, a, b, rate))
    lo, hi = level_range(fifth, a, b, period)
    cycle = round(rate / pitch_of(root, a, b, rate))
    root_lo, root_hi = level_range(root, a, b, cycle)
    check(hi - lo < root_hi - root_lo + 0.2,
          "its level holds as the loop comes round up there, as on the root key (within "
          "%.2f dB, the root key's within %.2f dB)" % (hi - lo, root_hi - root_lo))

    cents = 1200 * math.log2(pitch_of(octave, int(0.5 * rate), int(0.9 * rate), rate)
                             / pitch_of(root, a, b, rate))
    check(abs(cents - 1200) < 1.0,
          "the key an octave above, pressed with the mouse, sounds an octave above: %.2f cents"
          % cents)

    # The two notes held together are both there: the root as recorded
    # until the fifth joins it, then the tone of each, kept within full
    # scale.
    both = notes[4]
    alone = next(i for i, v in enumerate(both) if abs(v - src[i + 1]) > 1e-6)
    low, high = pitch_of(root, a, b, rate), pitch_of(fifth, a, b, rate)
    span = (alone + int(0.05 * rate), alone + int(0.3 * rate))
    before = (alone - int(0.25 * rate), alone)
    check(alone > 0.3 * rate
          and tone(both, *before, high, rate) < 0.05 * tone(both, *before, low, rate)
          and tone(both, *span, high, rate) > 0.5 * tone(both, *span, low, rate)
          and tone(both, *span, low, rate) > 0.5 * tone(both, *before, low, rate)
          and max(abs(v) for v in both) <= 1.0,
          "two keys together are the two notes sounding together, within full scale (the "
          "fifth at %.2f of the level of the root, peak %.3f)"
          % (tone(both, *span, high, rate) / tone(both, *span, low, rate),
             max(abs(v) for v in both)))

    # With the root moved to E3, the E3 key is the note as recorded and the
    # G3 key is three semitones above it.
    cents = [1200 * math.log2(pitch_of(notes[k], int(0.25 * rate), int(0.55 * rate), rate)
                              / pitch_of(root, a, b, rate)) for k in (5, 6)]
    check(abs(cents[0] + 1200) < 2.0 and abs(cents[1] - 2400) < 2.0,
          "Z sounds an octave below the root and ] two octaves above it: %.2f and %.2f cents"
          % tuple(cents))
    held, passes = as_recorded(notes[7])
    check(held > 1.1 * rate and len(passes) >= 2,
          "with the root note set to E3 the E3 key plays the note as recorded (%.2f s)"
          % (held / rate))
    cents = 1200 * math.log2(pitch_of(notes[8], int(0.5 * rate), int(0.9 * rate), rate)
                             / pitch_of(notes[7], int(0.5 * rate), int(0.9 * rate), rate))
    check(abs(cents - 300) < 1.0,
          "and the G3 key now sounds three semitones above it: %.2f cents" % cents)


def watch(ed, until, what, timeout=8.0):
    """The states of the editor from now until one that `until` is true of,
    each with the time it was seen at."""
    seen, deadline = [], time.time() + timeout
    while time.time() < deadline:
        try:
            st = ed.state()
        except (OSError, ValueError):
            continue
        seen.append((time.time(), st))
        if until(st):
            return seen
        time.sleep(0.02)
    raise AssertionError("timed out waiting for %s; last state %r" % (what, seen[-1][1]))


def once_shown(states, cond):
    """The states from the first that `cond` is true of: the window takes a
    moment to show what has happened to a note."""
    first = next((k for k, st in enumerate(states) if cond(st)), len(states))
    return states[first:], first


def test_release(data):
    """Holds keys and lets go of them. A note let go must leave its loop and
    play on from where its playhead is through the rest of the note, to its
    end; switched to Fade it must die away in its loop over the fade length,
    which can be set. Checked in the editor's state, where the playhead
    goes, and in the audio sent out."""
    src = [x / 32768.0 for x in data]
    natural = max(abs(src[i] - src[i - 1]) for i in range(1, len(src)))
    with Editor(capture_audio=True) as ed:
        s = ed.state()
        capture = s["audio"] == "disk"
        if not capture:
            print("skip release audio checks: this SDL build cannot capture audio to a file")
        rate, frames = s["rate"], s["frames"]

        # The setting lies with the others beside the keyboard, and begins
        # on Play out, with the box under it holding the tail: all of it.
        kx = s["keyboard"][0]
        ob, fb, nb = s["release_out_box"], s["release_fade_box"], s["release_box"]
        check(s["release"] == "out" and s["release_title"] == "Tail (ms)"
              and s["release_text"] == "all" and s["tail_ms"] == -1 and not s["modified"],
              "a note let go plays out to begin with, and plays %s of the rest of the note"
              % s["release_text"])
        check(ob[0] + ob[2] <= fb[0] and fb[0] + fb[2] <= kx and nb[0] + nb[2] <= kx
              and s["high_box"][1] + s["high_box"][3] <= ob[1] and ob[1] + ob[3] <= nb[1]
              and nb[1] + nb[3] <= 760 and min(ob[2], fb[2]) > 30 and nb[2] > 60,
              "Play out and Fade and the box for their length lie under the high key, beside "
              "the keyboard")
        check(len(s["keys"]) >= 61 and s["wave"][3] >= 220,
              "the keyboard still shows five octaves and the waveform keeps its room "
              "(%d keys, %d pixels)" % (len(s["keys"]), s["wave"][3]))
        px = ed.pixels()
        if px:
            on, off = px(ob[0] + 5, ob[1] + ob[3] // 2), px(fb[0] + fb[2] - 5, fb[1] + fb[3] // 2)
            check(on[2] > on[0] + 15 and abs(off[2] - off[0]) < 15,
                  "Play out is lit as the one chosen (%r against %r)" % (on, off))
        st = ed.set_release("fade")
        back = ed.set_release("out")
        check(st["release_title"] == "Fade (ms)" and st["release_text"] == "60"
              and not st["modified"] and back["release_title"] == "Tail (ms)"
              and back["release_text"] == "all" and not back["modified"],
              "it is a setting of the bench, not of the note: changing it leaves the note "
              "with nothing to save")

        # A short loop, so that a held key comes round it many times.
        ed.drag_marker("end", int(0.8 * rate))
        s = ed.drag_marker("start", int(0.6 * rate))
        ls, le, lag, fade = s["loop_start"], s["loop_end"], s["fade_lag"], s["fade_frames"]
        ed.xdo("mousemove", round(ed.frame_x(frames // 2)), round(ed.wave_y(0.3)))

        # Hold the root key and let go: the playhead leaves the loop and
        # runs through the rest of the note to its end.
        ed.xdo("keydown", "comma")
        ed.wait(lambda st: st["held"] == [55] and st["note"] == 55, "the root key to sound")
        time.sleep(1.4)
        before = ed.state()
        ed.xdo("keyup", "comma")
        up = time.time()
        seen = watch(ed, lambda st: st["voices"] == 0 and st["shown_note"] == -1,
                     "the note to play out")
        gone = seen[-1][0]
        out_states = [st for _, st in seen if st["held"] == [] and st["voices"] == 1]
        check(before["held"] == [55] and ls <= before["note_pos"] < le
              and before["status"].startswith("Playing G3") and before["shown_phase"] == "held",
              "the held key is in its loop (%.3f s)" % (before["note_pos"] / rate))
        showing, late = once_shown(out_states, lambda st: st["shown_phase"] == "out")
        check(len(showing) >= 10 and late <= 6
              and all(st["note"] == -1 and st["notes"][0][:2] == [55, "out"] for st in out_states)
              and all(st["shown_note"] == 55 and st["shown_phase"] == "out"
                      and st["status"].startswith("Playing out G3") for st in showing),
              "let go, the key is up and its note goes on sounding: %r"
              % showing[len(showing) // 2]["status"])
        heads = [st["notes"][0][2] for st in out_states]
        shown = [st["shown_pos"] for st in showing]
        check(all(b >= a for a, b in zip(heads, heads[1:])) and heads[-1] > frames - 0.15 * rate
              and sum(le < h for h in heads) >= 6
              and all(b >= a for a, b in zip(shown, shown[1:])) and shown[-1] > frames - 0.2 * rate,
              "its playhead never goes back into the loop: it runs on past the loop end, "
              "through the rest of the note, to %.3f s of %.3f s" % (heads[-1] / rate, frames / rate))
        took = gone - up
        check((frames - le) / rate - 0.15 < took < (frames - ls) / rate + 0.35,
              "it sounds for as long as the rest of the note lasts from where it was let go "
              "(%.2f s; the note ends %.2f s after the loop end)" % (took, (frames - le) / rate))
        final = seen[-1][1]
        check(final["status"].startswith("Stopped") and final["notes"] == [],
              "and is gone when the note has ended")
        time.sleep(0.3)

        # A fifth above, held and let go.
        ed.xdo("keydown", "w")
        ed.wait(lambda st: st["held"] == [62] and st["note"] == 62, "the fifth to sound")
        time.sleep(1.0)
        ed.xdo("keyup", "w")
        seen = watch(ed, lambda st: st["voices"] == 0, "the fifth to play out")
        check(any(st["notes"] and st["notes"][0][:2] == [62, "out"] and st["notes"][0][2] > le
                  and st["status"].startswith("Playing out D4") for _, st in seen),
              "a fifth above the root, let go, plays out past the loop end as well")
        time.sleep(0.3)

        # A key struck and let go at once, long before its loop.
        ed.xdo("keydown", "comma")
        ed.wait(lambda st: st["held"] == [55], "the root key to sound")
        ed.xdo("keyup", "comma")
        seen = watch(ed, lambda st: st["voices"] == 0 and st["held"] == [], "the note to play out")
        check(any(st["held"] == [] and st["notes"] and st["notes"][0][2] < ls for _, st in seen)
              and any(st["notes"] and st["notes"][0][2] > le for _, st in seen),
              "a key let go before its note has reached the loop plays the note through, once")
        time.sleep(0.3)

        # Two keys: one let go plays out under the one still held, and the
        # playhead stays with the key that is down.
        ed.xdo("keydown", "comma")
        ed.wait(lambda st: st["held"] == [55], "the root key to sound")
        time.sleep(0.9)
        ed.xdo("keydown", "w")
        ed.wait(lambda st: st["held"] == [55, 62] and st["note"] == 62, "the fifth to join it")
        ed.xdo("keyup", "w")
        seen = watch(ed, lambda st: st["voices"] == 1 and st["held"] == [55], "the fifth to end")
        both = [st for _, st in seen if st["voices"] == 2 and st["held"] == [55]]
        showing, late = once_shown(both, lambda st: st["shown_note"] == 55)
        check(len(showing) >= 5 and late <= 6
              and all(st["shown_note"] == 55 and st["shown_phase"] == "held"
                      and st["status"].startswith("Playing G3") for st in showing)
              and all(ls <= st["note_pos"] < le
                      and sorted(n[1] for n in st["notes"]) == ["held", "out"] for st in both),
              "a key let go plays out under one that is held, which holds in its loop and "
              "keeps the playhead")
        ed.xdo("keyup", "comma")
        ed.wait(lambda st: st["voices"] == 0 and st["shown_note"] == -1, "the root to play out")
        time.sleep(0.3)

        # The loop can be moved and looping turned on and off under a note
        # that is playing out: it has left the loop and stays out of it.
        ed.xdo("keydown", "z")
        ed.wait(lambda st: st["held"] == [43] and st["note_pos"] > ls, "the low key to sound")
        ed.xdo("keyup", "z")
        ed.wait(lambda st: st["notes"] and st["notes"][0][:2] == [43, "out"], "it to be let go")
        ed.key("ctrl+l")
        ed.key("ctrl+l")
        moved = ed.drag_marker("end", int(1.6 * rate))
        seen = watch(ed, lambda st: st["voices"] == 0, "the low key to play out")
        heads = [st["notes"][0][2] for _, st in seen if st["notes"]]
        check(moved["loop_end"] > 1.5 * rate and all(b >= a for a, b in zip(heads, heads[1:]))
              and heads[-1] > frames - 0.2 * rate,
              "with looping turned off and on and the loop end moved under a note that is "
              "playing out, the note plays on to its end")
        ed.drag_marker("end", le)
        ed.wait(lambda st: st["loop_end"] == le, "the loop to be put back")
        ed.xdo("mousemove", round(ed.frame_x(frames // 2)), round(ed.wave_y(0.3)))
        time.sleep(0.3)

        # The switch back to the short fade: a note let go dies away.
        st = ed.set_release("fade")
        check(st["release_title"] == "Fade (ms)" and st["release_ms"] == 60
              and st["release_text"] == "60",
              "with Fade the box under it holds the fade length, 60 ms")
        px = ed.pixels()
        if px:
            off, on = px(ob[0] + 5, ob[1] + ob[3] // 2), px(fb[0] + fb[2] - 5, fb[1] + fb[3] // 2)
            check(on[2] > on[0] + 15 and abs(off[2] - off[0]) < 15,
                  "Fade is lit as the one chosen (%r against %r)" % (on, off))
        ed.xdo("keydown", "comma")
        ed.wait(lambda st: st["held"] == [55], "the root key to sound")
        time.sleep(1.2)
        ed.xdo("keyup", "comma")
        up = time.time()
        seen = watch(ed, lambda st: st["voices"] == 0 and st["held"] == [], "the note to die away")
        check(seen[-1][0] - up < 0.45
              and all(ls <= st["notes"][0][2] < le for _, st in seen if st["notes"]),
              "set to Fade, a note let go dies away at once, in its loop (gone within %.2f s)"
              % (seen[-1][0] - up))
        time.sleep(0.3)

        # The fade length: typed, stepped, and put back by Esc.
        st = ed.set_release_fade(400)
        check(st["release_text"] == "400",
              "a number typed into the fade length box is the fade length: %s ms"
              % st["release_text"])
        ed.xdo("click", 4)
        ed.wait(lambda st: st["release_ms"] == 401, "the fade length to step up")
        ed.xdo("click", 5)
        st = ed.wait(lambda st: st["release_ms"] == 400, "the fade length to step down")
        check(not st["release_typing"] and st["held"] == [],
              "scrolling over the box steps it a millisecond at a time")
        ed.xdo("click", 1)
        ed.wait(lambda st: st["release_typing"], "the fade length box to take the keyboard")
        ed.xdo("key", "ctrl+a")
        ed.xdo("type", "999")
        ed.xdo("key", "Escape")
        st = ed.wait(lambda st: not st["release_typing"], "the box to give the keyboard back")
        check(st["release_ms"] == 400 and st["release_text"] == "400" and st["voices"] == 0,
              "Esc puts back the fade length there was, and the digits typed play nothing")
        ed.xdo("mousemove", round(ed.frame_x(frames // 2)), round(ed.wave_y(0.3)))
        ed.xdo("keydown", "comma")
        ed.wait(lambda st: st["held"] == [55], "the root key to sound")
        time.sleep(1.2)
        ed.xdo("keyup", "comma")
        up = time.time()
        seen = watch(ed, lambda st: st["voices"] == 0 and st["held"] == [], "the note to die away")
        dying = [st for _, st in seen if st["held"] == [] and st["notes"]]
        check(0.25 < seen[-1][0] - up < 0.75 and len(dying) >= 4
              and all(st["notes"][0][1] == "fade" and ls <= st["notes"][0][2] < le for st in dying)
              and any(st["status"].startswith("Fading G3") for st in dying),
              "with a fade length of 400 ms it dies away over that, still going round its "
              "loop (gone after %.2f s): %r" % (seen[-1][0] - up, dying[len(dying) // 2]["status"]))
        time.sleep(0.3)

        # Back to Play out. A key that stops playing, because the low key
        # is taken past it, is still silenced rather than played out.
        st = ed.set_release("out")
        check(st["release_title"] == "Tail (ms)" and st["release_text"] == "all"
              and st["release_ms"] == 400,
              "with Play out the box holds the tail again, and the fade length is kept as it "
              "was set")
        ed.xdo("keydown", "comma")
        ed.wait(lambda st: st["held"] == [55] and st["note_pos"] > ls, "the root key to sound")
        ed.set_key("low", "a3")
        gone = ed.wait(lambda st: st["voices"] == 0, "the key to fall silent", timeout=0.8)
        check(gone["held"] == [] and 55 in gone["dim"],
              "a held key that the low key is taken past falls silent, though notes let go "
              "play out")
        ed.xdo("keyup", "comma")
        ed.set_key("low", "c-1")
        ed.xdo("mousemove", round(ed.frame_x(frames // 2)), round(ed.wave_y(0.3)))
        time.sleep(0.3)

        # Switching to Fade fades a note that is playing out: an octave
        # below the root, where the rest of the note lasts twice as long.
        ed.xdo("keydown", "z")
        ed.wait(lambda st: st["held"] == [43] and st["note_pos"] > ls, "the low key to sound")
        ed.xdo("keyup", "z")
        ed.wait(lambda st: st["notes"] and st["notes"][0][:2] == [43, "out"], "it to be let go")
        ed.set_release("fade")
        switched = time.time()
        seen = watch(ed, lambda st: st["voices"] == 0, "the low key to die away")
        check(seen[-1][0] - switched < 0.8 and 2 * (frames - le) / rate > 2.0
              and all(st["notes"][0][1] == "fade" for _, st in seen if st["notes"]),
              "switching to Fade while a note plays out has it die away from then, over the "
              "fade length (gone %.2f s later, with %.1f s of the note still to come)"
              % (seen[-1][0] - switched, 2 * (frames - seen[0][1]["notes"][0][2]) / rate))
        time.sleep(0.3)

        # The tail: how much of the note plays once the key is let go. The
        # note stops that much further on, well short of the end of the
        # recording, and the end fade ends there.
        ed.set_release("out")
        st = ed.set_tail(300)
        tail_n = round(0.3 * rate)
        check(st["release_title"] == "Tail (ms)" and st["release_text"] == "300"
              and st["release_ms"] == 400 and st["end_ms"] == 5,
              "a number typed into the box under Play out is the tail, 300 ms; the fade "
              "length and the end fade stay as they were")
        tails = []
        for name, note, end_ms in (("comma", 55, 5), ("comma", 55, 500), ("w", 62, 500)):
            if ed.state()["end_ms"] != end_ms:
                ed.set_end_fade(end_ms)
            ed.xdo("mousemove", round(ed.frame_x(frames // 2)), round(ed.wave_y(0.3)))
            ed.xdo("keydown", name)
            ed.wait(lambda st: st["held"] == [note], "the key to sound")
            time.sleep(1.2)
            ed.xdo("keyup", name)
            up = time.time()
            seen = watch(ed, lambda st: st["voices"] == 0 and st["held"] == [],
                         "the tail to be over")
            tails.append((seen[-1][0] - up,
                          [st["notes"][0] for _, st in seen if st["notes"] and st["held"] == []],
                          [st["status"] for _, st in seen if st["shown_phase"] == "out"]))
            time.sleep(0.3)
        took, heads, said = tails[0]
        check(0.15 < took < 0.6 and len(heads) >= 3
              and all(h[1] == "out" and h[2] <= le + tail_n for h in heads)
              and le + tail_n < frames - 0.5 * rate and any(t.startswith("Playing out G3") for t in said),
              "with a tail of 300 ms the root key let go plays out for that long and stops "
              "(gone after %.2f s, the playhead no further than %.3f s of %.3f s)"
              % (took, max(h[2] for h in heads) / rate, frames / rate))
        took, heads, said = tails[2]
        check(0.05 < took < 0.45 and all(h[2] <= le + tail_n + 300 for h in heads),
              "a fifth above plays the same 300 ms of the note, in less time (gone after "
              "%.2f s)" % took)
        st = ed.set_tail(99999)
        check(st["release_text"] == "all" and st["tail_ms"] == -1,
              "a tail longer than the note is all of it: the box reads %r" % st["release_text"])
        x, y, w, h = st["release_box"]
        ed.xdo("mousemove", x + 16, y + h // 2)
        ed.xdo("click", 5)
        st = ed.wait(lambda st: st["tail_ms"] != -1, "the tail to step down")
        ed.xdo("click", 4)
        back = ed.wait(lambda st: st["tail_ms"] == -1, "the tail to step back up")
        check(st["tail_ms"] == 1990 and st["release_text"] == "1990" and back["release_text"] == "all",
              "scrolling over the box steps the tail 10 ms at a time, down from all of the "
              "note and back")

        # A key pressed again while its note plays out starts the note again
        # from its attack: the playhead goes back to the start and into the
        # loop, and what was playing out is no longer among the notes. With
        # the computer key and all of the note for a tail, then with the
        # mouse and a tail of a second.
        ed.set_end_fade(5)
        gx, gy = key_spot(ed.state(), "G3")
        again = []
        for by, tail_ms in (("comma", -1), ("mouse", 1000)):
            if tail_ms > 0:
                ed.set_tail(tail_ms)
                ed.xdo("mousemove", gx, gy)

            def down():
                ed.xdo(*(("keydown", "comma") if by == "comma" else ("mousedown", 1)))

            def up():
                ed.xdo(*(("keyup", "comma") if by == "comma" else ("mouseup", 1)))

            down()
            try:
                ed.wait(lambda st: st["held"] == [55] and st["note_pos"] > ls, "the key to sound")
                time.sleep(0.7)
                up()
                ed.wait(lambda st: st["held"] == [] and st["notes"]
                        and st["notes"][0][:2] == [55, "out"]
                        and st["notes"][0][2] > le + (0.2 * rate if tail_ms < 0 else 0),
                        "the note to be playing out")
                time.sleep(0.1)
                mid = ed.state()
                down()
                seen = watch(ed, lambda st: st["held"] == [55] and st["note_pos"] >= ls,
                             "the note to start again and reach its loop")
                time.sleep(0.6)
                looping = ed.state()
            finally:
                up()
            let_go = time.time()
            played = watch(ed, lambda st: st["voices"] == 0 and st["held"] == [],
                           "the second note to play out")
            again.append((mid, [st for _, st in seen if st["held"] == [55]], looping,
                          played[-1][0] - let_go,
                          [st["notes"][0] for _, st in played if st["notes"] and st["held"] == []]))
            time.sleep(0.3)
        for (mid, struck, looping, took, heads), how in zip(again, ("its computer key", "the mouse")):
            showing, late = once_shown(struck, lambda st: st["shown_phase"] == "held")
            check(mid["voices"] == 1 and mid["shown_phase"] == "out"
                  and mid["status"].startswith("Playing out G3") and mid["notes"][0][2] > ls,
                  "the key is up and its note is playing out, %.3f s into the recording"
                  % (mid["notes"][0][2] / rate))
            first = struck[0]
            check(first["note"] == 55 and first["note_pos"] < mid["notes"][0][2] - 0.2 * rate
                  and first["note_pos"] < 0.3 * rate
                  and all(b["note_pos"] >= a["note_pos"] for a, b in zip(struck, struck[1:]))
                  and late <= 6 and showing[0]["shown_pos"] < ls
                  and all(st["shown_note"] == 55 and st["status"].startswith("Playing G3")
                          for st in showing),
                  "pressed again with %s, the key starts its note again from the attack: the "
                  "playhead is back at %.3f s and runs up into the loop" % (how, first["note_pos"] / rate))
            check(all(sorted(n[1] for n in st["notes"]) in (["held"], ["cut", "held"])
                      and all(n[0] == 55 for n in st["notes"]) for st in struck)
                  and all(st["voices"] == 1 for st in struck if st["note_pos"] > 0.1 * rate),
                  "what was playing out has given way to it: the key sounds the one note")
            check(looping["held"] == [55] and ls <= looping["note_pos"] < le and looping["voices"] == 1,
                  "and holds it in its loop")
        _, _, _, took, heads = again[0]
        check(heads[-1][2] > frames - 0.2 * rate and took > (frames - le) / rate - 0.15,
              "let go again, the note plays out afresh, to the end of the recording (%.2f s)" % took)
        _, _, _, took, heads = again[1]
        again_n = rate
        check(0.6 < took < 1.4 and all(h[1] == "out" and h[2] <= le + again_n for h in heads)
              and le + again_n < frames - 0.05 * rate,
              "and with a tail of a second, for a second from where it then is (%.2f s, the "
              "playhead no further than %.3f s of %.3f s)"
              % (took, max(h[2] for h in heads) / rate, frames / rate))
        ed.set_tail(99999)

        time.sleep(0.3)
        ed.app.terminate()
        ed.app.wait(timeout=5)
        out = ed.captured_audio() if capture else None

    if not capture:
        return
    # The recording as it is heard when it runs to its end: its last
    # samples go down under the end fade, which is 5 ms to begin with.
    src = end_faded(src, s["end_frames"])
    notes = [out[a:b] for a, b in sounds(out, rate)]
    check(len(notes) == 14, "what was heard is what was played, with silence between: three "
          "notes played out, two together, one more played out, two that died away, one "
          "silenced, one faded as it played out, three with a tail of 300 ms and two struck "
          "again as they played out (%d)" % len(notes))

    # The root key, let go in its loop: the note as recorded with its loop
    # for as long as the key was down, and from there the rest of the
    # recording, sample for sample, to its last sample.
    root = [0.0] + list(notes[0])
    start, i, passes, _ = follow_faded(root, src, rate, ls, le, lag)
    if passes[-1][0] == 0:
        passes.pop()  # let go short of the fade, it ran straight on through the loop end
    tail = next((k for k in range(len(root)) if abs(root[-1 - k] - src[-2 - k]) >= 1e-6),
                len(root))
    check(len(passes) >= 4 and all(n > 0 for n, _, _ in passes),
          "the root key held is the note as recorded: the attack once, then %d times round "
          "the loop with its fade" % len(passes))
    check(frames - le <= tail <= frames - ls + fade and i >= len(root) - tail - fade - 200,
          "let go, it plays the rest of the recording from where it was, sample for sample, "
          "down to the last, with the end fade over its last %d: the last %.3f s of what was "
          "heard, from where the pass it was let go in began, are the last %.3f s of the "
          "note, whose loop ends %.3f s before its end"
          % (s["end_frames"], tail / rate, tail / rate, (frames - le) / rate))
    step = max(abs(root[k] - root[k - 1]) for k in range(1, len(root)))
    gap = len(root) - tail - i
    if gap <= 0:
        how = "what was heard before and after is one unbroken stretch of the recording"
        dip = bump = 0.0
    else:
        # Let go while the loop was fading: what had faded in fades away
        # again, at a level between those of the two sides of the fade.
        how = "the loop fade it was in dies away over %d samples" % gap
        heard = levels(root, i - 113, len(root) - tail, 113)
        there = levels(src, le - fade - 226, le + 113, 113) \
            + levels(src, ls - fade - 226, ls + 113, 113)
        dip, bump = min(there) - min(heard), max(heard) - max(there)
    check(step <= natural * 1.05 and dip < 1.0 and bump < 1.0,
          "nothing clicks and nothing dips where it is let go: the steepest step is %.3f, in "
          "the note %.3f, and %s" % (step, natural, how))
    release = (frames - le) / rate

    # A fifth above: the rest of the recording at the speed of a fifth.
    ratio = 2 ** (7 / 12)
    fifth = [0.0] + list(notes[1])
    peak = max(abs(v) for v in fifth)
    first, last = le + 60, frames - 60
    best = None
    for rounds in range(1, 14):
        back = rounds * (le - ls)
        a, b = math.ceil((first + back) / ratio), int((last + back) / ratio)
        if b + 2 >= len(fifth):
            continue
        for late in (0, 1, 2):
            worst = max(abs(fifth[k + late] - sped_up(src, k * ratio - back))
                        for k in range(a, b, 7))
            if best is None or worst < best[0]:
                best = (worst, rounds, late, b - a)
    worst, rounds, late, n = best
    check(worst < 0.003 * peak and n > 0.6 * release * rate / ratio,
          "a fifth above, let go after %d times round the loop, plays the rest of the "
          "recording at the speed of a fifth: %.2f s of it, within %.3f%% of its peak"
          % (rounds, n / rate, 100 * worst / peak))
    cents = 1200 * math.log2(pitch_of(fifth, int(0.5 * rate), int(0.9 * rate), rate)
                             / pitch_of(root, int(0.7 * rate), int(1.3 * rate), rate))
    check(abs(cents - 700) < 1.0, "held, it sounded a fifth above the root: %.2f cents" % cents)

    # Let go in its attack: the whole recording, once.
    tap = notes[2]
    check(len(tap) >= frames - 3
          and all(abs(v - src[k + 1]) < 1e-6 for k, v in enumerate(tap)),
          "the root key let go in its attack plays the whole recording once, sample for "
          "sample (%.3f s)" % (len(tap) / rate))

    # Set to Fade: the note with its loop, then gone within the fade length.
    for k, ms in ((5, 60), (6, 400)):
        note = [0.0] + list(notes[k])
        start, i, passes, _ = follow_faded(note, src, rate, ls, le, lag)
        died = (len(note) - i) * 1000 / rate
        check(len(passes) >= 2 and 0.5 * ms < died <= ms + 0.2,
              "set to Fade with a fade length of %d ms, the note let go dies away in %.0f ms"
              % (ms, died))
    silenced, faded = notes[7], notes[8]
    check(len(silenced) < 1.9 * rate and len(faded) < 3.0 * rate,
          "the silenced key and the note faded as it played out were not heard to their "
          "ends: %.2f s, where the note played out lasts %.1f s at least, and %.2f s an "
          "octave down, where it lasts %.1f s"
          % (len(silenced) / rate, frames / rate, len(faded) / rate, 2 * frames / rate))

    # The tail of 300 ms. What was heard last is 300 ms of the recording
    # from where the note was when its key came up, and no more of it, with
    # the end fade ending there: over its last 5 ms, and then, set to 500
    # ms, which is longer than the tail, over all of it. Told from 600
    # samples in, by when a loop fade the key was let go in has died away.
    recorded = [x / 32768.0 for x in data]

    def tail_from(note, gain):
        for short in (0, 1, 2):  # the last samples heard can be nothing
            base = len(note) - tail_n + short
            for p in range(ls - 10, le + 10):
                if all(abs(note[base + k] - recorded[p + k] * gain(k)) < 1e-6
                       for k in range(600, tail_n - short)):
                    return p
        return None

    n = round(0.005 * rate)
    plain, long = [0.0] + list(notes[9]), [0.0] + list(notes[10])
    p = tail_from(plain, lambda k: min(1.0, (tail_n - k) / (n + 1)))
    check(p is not None and p + tail_n < frames - 0.5 * rate,
          "with a tail of 300 ms the root key let go plays %d samples more of the recording, "
          "from %.3f s to %.3f s of its %.3f s, sample for sample, the last %d of them under "
          "the end fade, which ends there" % (tail_n, (p or 0) / rate, ((p or 0) + tail_n) / rate,
                                              frames / rate, n))
    q = tail_from(long, lambda k: (tail_n - k) / (tail_n + 1))
    check(q is not None,
          "with the end fade at 500 ms, longer than the tail, the note is faded over the "
          "whole of its tail, from the level it has when the key comes up to nothing 300 ms "
          "on (from %.3f s of the recording)" % ((q or 0) / rate))
    for name, note in (("5 ms", plain), ("500 ms", long), ("500 ms, a fifth above",
                                                            [0.0] + list(notes[11]))):
        step = max(abs(b - a) for a, b in zip(note[-tail_n:] + [0.0], note[-tail_n + 1:] + [0.0, 0.0]))
        ratio = 2 ** (7 / 12) if "fifth" in name else 1
        check(step <= natural * ratio * 1.05,
              "the tail ends without a click with an end fade of %s (largest step %.3f, in "
              "the note %.3f)" % (name, step, natural * ratio))

    # The key pressed again while its note played out. What was heard is
    # one sound: the note and its loop, the recording from where the key
    # came up, and then, where the key went down again, the note from its
    # first sample, with what was left of the first dying away under its
    # first 10 ms; from there on it is the key played on its own.
    give = rate // 100
    for k, how, whole in ((12, "its computer key", True), (13, "the mouse", False)):
        note = [0.0] + list(notes[k])
        _, i, passes, _ = follow_faded(note, src, rate, ls, le, lag)
        at = next((r for r in range(i, len(note) - give - 3000)
                   if all(abs(note[r + give + j] - recorded[give + j]) < 1e-6
                          for j in range(3000))), None)
        check(len(passes) >= 2 and at is not None,
              "pressed again with %s as it played out, the key plays the note from its first "
              "sample: from 10 ms after it went down, %.3f s into what was heard, the "
              "recording from 10 ms in, sample for sample" % (how, (at or 0) / rate))
        if at is None:
            continue
        was = next((p for p in range(ls, frames - give)
                    if all(abs(note[at - 1 - j] - recorded[p - 1 - j]) < 1e-6 for j in range(600))),
                   None)
        check(was is not None and (whole or was + give < le + again_n - s["end_frames"])
              and (not whole or le < was < frames - 0.3 * rate),
              "until then the first note was playing out, as recorded: it had got to %.3f s "
              "of the recording, with %s still to come"
              % ((was or 0) / rate, "%.3f s of it" % ((frames - (was or 0)) / rate) if whole
                 else "more of its tail"))
        if was is None:
            continue
        worst = max(abs(note[at + j] - (recorded[j] + ((give - j) / give) ** 2 * recorded[was + j]))
                    for j in range(give))
        step = max(abs(note[j] - note[j - 1]) for j in range(at - 100, at + 2 * give))
        check(worst < 1e-5 and step <= natural * 1.05,
              "what was left of the first note dies away in 10 ms under the attack of the "
              "second, and is gone, without a click (within %.1g; largest step %.3f, in the "
              "note %.3f)" % (worst, step, natural))
        second = src[:give] + note[at + give:]
        _, i, passes, _ = follow_faded(second, src, rate, ls, le, lag)
        if passes and passes[-1][0] == 0:
            passes.pop()
        rest = len(second) - i
        if whole:
            tail = next((j for j in range(len(second)) if abs(second[-1 - j] - src[-2 - j]) >= 1e-6),
                        len(second))
            check(len(passes) >= 2 and frames - le <= tail <= frames - ls + fade,
                  "from there it is the key played on its own: the note from its start, %d "
                  "times round the loop, and let go the rest of the recording to its end "
                  "(%.3f s)" % (len(passes), tail / rate))
        else:
            check(len(passes) >= 2 and again_n - (le - ls) - fade <= rest <= again_n + fade,
                  "from there it is the key played on its own: the note from its start, %d "
                  "times round the loop, and let go a second more of the recording from "
                  "where it was in the loop (it ends %.3f s after its last pass would have)"
                  % (len(passes), rest / rate))


def end_faded(src, n):
    """The recording as it is heard when the playhead runs on to its end:
    each of its last n samples at left / (n + 1) of its level, where `left`
    counts the samples to the end, that one among them."""
    whole = len(src)
    return [v * min(1.0, (whole - k) / (n + 1)) for k, v in enumerate(src)]


def test_end_fade(data):
    """A note that stops short, at full level, played to its end with
    looping off: its last samples must be faded over the end fade, which has
    a length of its own, apart from the loop fade. Under Play, under a held
    key and for a key let go to play out; and a loop that comes round at the
    end of the recording must not be touched."""
    # The reed cut off in mid note, on a sample well away from zero.
    cut = max(range(29900, 30100), key=lambda k: abs(data[k])) + 1
    src = [x / 32768.0 for x in data[:cut]]
    natural = max(abs(src[i] - src[i - 1]) for i in range(1, cut))
    tmp = tempfile.mkdtemp(prefix="loopbench-end-")
    path = os.path.join(tmp, "short.wav")
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(22050)
        w.writeframes(struct.pack("<%dh" % cut, *data[:cut]))
    try:
        with Editor(path=path, capture_audio=True) as ed:
            s = ed.state()
            capture = s["audio"] == "disk"
            if not capture:
                print("skip end fade audio checks: this SDL build cannot capture audio to a file")
            rate = s["rate"]
            eb = s["end_box"]
            check(s["frames"] == cut and s["end_ms"] == 5 and s["end_frames"] == round(0.005 * rate)
                  and s["fade_ms"] == 20 and eb[1] + eb[3] <= s["wave"][1] and eb[2] > 60,
                  "the end fade has a box of its own, in the bar beside Loop, and is %g ms to "
                  "begin with; the loop fade is %g ms" % (s["end_ms"], s["fade_ms"]))

            def play_to_end(what):
                ed.key("space")
                ed.wait(lambda st: st["playing"], "playback of %s to start" % what)
                ed.wait(lambda st: not st["playing"], "%s to play to its end" % what)
                time.sleep(0.3)

            # Loop off, and Play from the start to the end: with the end
            # fade it opens with, then a longer one, then none.
            ed.xdo("mousemove", round(ed.frame_x(1000)), round(ed.wave_y(0.3)))
            ed.key("ctrl+l")
            ed.wait(lambda st: not st["loop_on"], "looping to be turned off")
            play_to_end("the note")
            st = ed.set_end_fade(40)
            check(st["end_frames"] == round(0.04 * rate) and st["fade_ms"] == 20
                  and st["fade_frames"] == s["fade_frames"] and not st["modified"],
                  "a number typed into the end fade box is the end fade, 40 ms; the loop fade "
                  "stays at 20 ms and the note has nothing to save")
            px = ed.pixels()
            if px:
                y = st["wave"][1] + 30
                inside = px(ed.frame_x(cut - st["end_frames"] // 4), y)
                before = px(ed.frame_x(cut - 2 * st["end_frames"]), y)
                check(sum(inside) > sum(before) + 30,
                      "the stretch it fades is marked at the end of the waveform (%r against "
                      "%r)" % (inside, before))
            play_to_end("the note with a longer end fade")
            st = ed.set_fade(30)
            check(st["end_ms"] == 40 and st["end_frames"] == round(0.04 * rate),
                  "setting the loop fade to 30 ms leaves the end fade at 40 ms")
            ed.set_fade(20)
            x, y, w, h = st["end_box"]
            ed.xdo("mousemove", x + 16, y + h // 2)
            ed.xdo("click", 5)
            ed.wait(lambda st: st["end_ms"] == 39, "the end fade to step down")
            ed.xdo("click", 4)
            st = ed.wait(lambda st: st["end_ms"] == 40, "the end fade to step up")
            check(not st["end_typing"], "scrolling over the box steps it a millisecond at a time")
            ed.set_end_fade(0)
            play_to_end("the note without an end fade")

            # A held key with looping off runs to the end as well.
            ed.set_end_fade(5)
            ed.xdo("keydown", "comma")
            ed.wait(lambda st: st["held"] == [st["root"]] and st["voices"] == 1, "the root key")
            st = ed.wait(lambda st: st["voices"] == 0 and st["shown_note"] == -1,
                         "the held note to reach its end")
            check(st["held"] == [st["root"]], "with looping off a held key plays to the end of "
                  "the note and stops there, still down")
            ed.xdo("keyup", "comma")
            time.sleep(0.3)

            # And a key let go to play out, with looping on.
            ed.key("ctrl+l")
            ed.wait(lambda st: st["loop_on"], "looping to be turned on")
            ed.xdo("keydown", "comma")
            ed.wait(lambda st: st["voices"] == 1, "the root key")
            ed.xdo("keyup", "comma")
            ed.wait(lambda st: st["voices"] == 0 and st["held"] == [], "it to play out")
            time.sleep(0.3)

            # A loop that ends where the recording does comes round: no end
            # fade there, however long it is set.
            ed.set_end_fade(40)
            st = ed.drag_marker("end", cut + 2000, shift=True)
            check(st["loop_end"] == cut, "the loop end can be taken to the end of the recording")
            ls = st["loop_start"]
            ed.set_release("fade")
            ed.xdo("keydown", "comma")
            ed.wait(lambda st: st["voices"] == 1, "the root key")
            seen, deadline = [], time.time() + 2.6
            while time.time() < deadline:
                seen.append(ed.state())
                time.sleep(0.03)
            wraps = sum(b["note_pos"] < a["note_pos"] for a, b in zip(seen, seen[1:]))
            check(wraps >= 2 and all(st["voices"] == 1 for st in seen),
                  "held with the loop running to the end of the recording, the note comes "
                  "round (%d times in 2.6 s)" % wraps)
            ed.xdo("keyup", "comma")
            ed.wait(lambda st: st["voices"] == 0, "it to die away")

            time.sleep(0.3)
            ed.app.terminate()
            ed.app.wait(timeout=5)
            out = ed.captured_audio() if capture else None
    finally:
        os.unlink(path)
        os.rmdir(tmp)

    if not capture:
        return
    notes = [out[a:b] for a, b in sounds(out, rate)]
    check(len(notes) == 6, "what was heard is the note played to its end three times, a held "
          "key, a key let go and a key held in its loop (%d)" % len(notes))

    def heard_as(note, want):
        return len(note) >= cut - 3 and len(note) <= cut \
            and all(abs(v - want[k + 1]) < 1e-6 for k, v in enumerate(note))

    def last_step(note):
        tail = list(note[-600:]) + [0.0]
        return max(abs(b - a) for a, b in zip(tail, tail[1:]))

    last = abs(src[-1])
    for k, ms in ((0, 5), (1, 40)):
        n = round(ms * rate / 1000)
        check(heard_as(notes[k], end_faded(src, n)) and last_step(notes[k]) <= natural * 1.05,
              "with looping off and an end fade of %d ms, Play gives the note as recorded up "
              "to its last %d samples, which fade out to nothing: no step there larger than "
              "the note's own (%.3f, in the note %.3f), where the recording stops at %.2f of "
              "full scale" % (ms, n, last_step(notes[k]), natural, last))
    check(heard_as(notes[2], src) and abs(last_step(notes[2]) - last) < 1e-6 and last > 0.3,
          "with the end fade at 0 the note is played as recorded to its last sample, and "
          "ends on the step it has there (%.2f of full scale)" % last_step(notes[2]))
    five = end_faded(src, round(0.005 * rate))
    check(heard_as(notes[3], five) and last_step(notes[3]) <= natural * 1.05,
          "a key held with looping off ends the same way: the note as recorded, its last "
          "5 ms faded (largest step there %.3f)" % last_step(notes[3]))
    check(heard_as(notes[4], five) and last_step(notes[4]) <= natural * 1.05,
          "and so does a key let go to play out, with looping on (largest step there %.3f)"
          % last_step(notes[4]))
    held = notes[5]
    there = levels(held, int(0.3 * rate), len(held) - int(0.1 * rate) - 113, 113)
    check(len(held) > 2.5 * rate and max(there) - min(there) < 6.0,
          "the note held round a loop that ends where the recording does is not faded there, "
          "with the end fade at 40 ms: its level stays within %.1f dB over %.1f s"
          % (max(there) - min(there), len(held) / rate))


def with_key_range(path, low, high):
    """Writes a copy of the fixture that names the keys it is played on."""
    with open(FIXTURE, "rb") as f:
        raw = f.read()
    raw += b"inst" + struct.pack("<I", 7) + bytes([60, 0, 0, low, high, 1, 127, 0])
    with open(path, "wb") as f:
        f.write(raw[:4] + struct.pack("<I", len(raw) - 8) + raw[8:])


def test_key_range(data):
    """Sets a low and a high key: the keys outside them must be dimmed, and
    silent to the mouse and to the computer keyboard, while the keys from one
    to the other play as before."""
    with Editor(capture_audio=True) as ed:
        s = ed.set_release("fade")
        capture = s["audio"] == "disk"
        if not capture:
            print("skip key range audio checks: this SDL build cannot capture audio to a file")
        rate = s["rate"]
        shown = [k[0] for k in s["keys"]]

        kx = s["keyboard"][0]
        check((s["low"], s["low_name"], s["high"], s["high_name"]) == (0, "C-1", 127, "G9")
              and s["dim"] == [] and not s["modified"],
              "a newly opened note plays on every key: low key %s, high key %s"
              % (s["low_name"], s["high_name"]))
        check(all(b[0] + b[2] <= kx and b[2] > 60 and b[3] > 20
                  for b in (s["root_box"], s["low_box"], s["high_box"]))
              and s["root_box"][1] < s["low_box"][1] < s["high_box"][1]
              and s["high_box"][1] + s["high_box"][3] <= 760,
              "a low key box and a high key box lie with the root note, beside the keyboard")
        check(len(shown) >= 61, "the keyboard still shows five octaves (%d keys)" % len(shown))

        # A low key and a high key, typed as notes.
        st = ed.set_key("low", "d3")
        check(st["low"] == 50 and st["high"] == 127 and st["modified"]
              and st["dim"] == [n for n in shown if n < 50],
              "a note typed into the low key box is the lowest key that plays, to be saved; "
              "the keys below it are dimmed")
        st = ed.set_key("high", "a#4")
        check(st["low"] == 50 and st["high"] == 70
              and st["dim"] == [n for n in shown if n < 50 or n > 70]
              and st["root"] == 55 and st["type_base"] == 43,
              "a note typed into the high key box is the highest; the keys above it are "
              "dimmed, and the root and the computer keys stay where they were")
        check(st["keys_note"].startswith("B to 7 play D3 to A#4"),
              "what the computer keys are said to play is what sounds: %r" % st["keys_note"])
        ed.xdo("mousemove", round(ed.frame_x(s["frames"] // 2)), round(ed.wave_y(0.3)))
        time.sleep(0.2)
        px = ed.pixels()
        if px:
            def face(name, dx=3):
                _, _, x, y, w, h, _ = key_named(st, name)
                return px(x + dx, y + h - 6)
            dim, lit = [face(n) for n in ("C3", "B4", "G2")], [face(n) for n in ("D3", "A4")]
            check(all(max(c) < 120 for c in dim) and all(min(c) > 180 for c in lit),
                  "the white keys outside the range are dimmed (%r against %r)"
                  % (dim[0], lit[0]))
            dim, lit = face("C#3"), face("D#3")
            check(all(d > v + 6 for d, v in zip(dim, lit)) and max(dim) < 90,
                  "and the black keys outside it (%r against %r)" % (dim, lit))

        def silent(what, wait=0.5):
            # The playhead goes with a note for as long as it dies away.
            ed.wait(lambda st: st["voices"] == 0 and st["shown_note"] == -1,
                    "the note before to be gone", timeout=2.0)
            deadline = time.time() + wait
            while time.time() < deadline:
                now = ed.state()
                if now["held"] or now["voices"] or now["note"] != -1 \
                        or not now["status"].startswith("Stopped"):
                    raise AssertionError("%s sounded: %r" % (what, now))
                time.sleep(0.03)

        # The keys outside the range are silent to the computer keyboard,
        # held long enough to repeat, and the keys at its ends play.
        for name, what in (("z", "G2"), ("v", "C3"), ("u", "B4"), ("bracketright", "G5")):
            ed.xdo("keydown", name)
            silent("%s, below or above the range," % what, 0.8 if name == "z" else 0.4)
            ed.xdo("keyup", name)
        check(True, "the computer keys of G2, C3, B4 and G5, outside the range, are silent")
        for name, note in (("b", 50), ("7", 70)):
            ed.xdo("keydown", name)
            now = ed.wait(lambda st: st["held"] == [note] and st["voices"] == 1
                          and st["note"] == note, "%s to sound" % name)
            time.sleep(0.9)
            ed.xdo("keyup", name)
            ed.wait(lambda st: st["held"] == [] and st["voices"] == 0, "it to die away")
            time.sleep(0.3)
        check(True, "the computer keys of the low key D3 and the high key A#4 play")

        # And to the mouse: pressed, and slid onto from a key that plays.
        for name in ("C3", "C#3", "B4"):
            x, y = key_spot(st, name)
            ed.xdo("mousemove", x, key_named(st, name)[3] + 20 if "#" in name else y)
            ed.xdo("mousedown", 1)
            silent("%s under the mouse" % name, 0.4)
            ed.xdo("mouseup", 1)
        check(True, "pressing C3, C#3 or B4 with the mouse, outside the range, is silent")
        ed.xdo("mousemove", *key_spot(st, "C3"))
        ed.xdo("mousedown", 1)
        silent("C3 under the mouse", 0.3)
        ed.xdo("mousemove", *key_spot(st, "D3"))
        ed.wait(lambda st: st["held"] == [50] and st["voices"] == 1,
                "the mouse to slide onto the low key")
        time.sleep(0.5)
        ed.xdo("mousemove", *key_spot(st, "C3"))
        ed.wait(lambda st: st["held"] == [] and st["voices"] == 0,
                "the mouse to slide back off the low key")
        silent("C3 slid onto", 0.3)
        ed.xdo("mouseup", 1)
        check(True, "sliding the mouse from a dimmed key onto the low key sounds it, and "
                    "sliding back off lets it go")
        time.sleep(0.3)

        # A key that is down when a bound moves past it falls silent, and is
        # not struck again as it repeats, or when the bound moves back.
        x, y, w, h = st["low_box"]
        ed.xdo("mousemove", x + 16, y + h // 2)
        ed.xdo("keydown", "b")
        ed.wait(lambda st: st["held"] == [50] and st["voices"] == 1, "D3 to sound")
        down = time.time()
        time.sleep(0.5)
        ed.xdo("click", 4)
        ed.xdo("click", 4)
        now = ed.wait(lambda st: st["low"] == 52 and st["held"] == [] and st["voices"] == 0,
                      "the low key to step past the key that is down")
        cut = time.time()
        check(now["low_name"] == "E3" and not now["low_typing"] and 50 in now["dim"],
              "scrolling over the low key box steps it a key at a time; a key that is down "
              "when the low key passes it falls silent")
        silent("D3, below the low key and still down,", 0.8)
        ed.xdo("click", 5)
        ed.xdo("click", 5)
        ed.wait(lambda st: st["low"] == 50, "the low key to step back")
        silent("D3, still down from before,", 0.5)
        ed.xdo("keyup", "b")
        up = time.time()
        time.sleep(0.2)
        ed.xdo("keydown", "b")
        ed.wait(lambda st: st["held"] == [50] and st["voices"] == 1, "D3 to sound again")
        time.sleep(0.4)
        ed.xdo("keyup", "b")
        ed.wait(lambda st: st["held"] == [] and st["voices"] == 0, "it to die away")
        check(True, "it stays silent until it is pressed again, inside the range")
        time.sleep(0.3)

        # Neither bound goes past the other, and what is not a note changes
        # nothing.
        st = ed.set_key("low", "c6", becomes="a#4")
        check(st["low"] == 70 and st["high"] == 70 and st["dim"] == [n for n in shown if n != 70],
              "a low key typed above the high key stops at the high key: one key plays")
        ed.xdo("click", 4)
        time.sleep(0.3)
        check(ed.state()["low"] == 70, "and scrolling takes it no higher")
        ed.set_key("low", "d3")
        st = ed.set_key("high", "c2", becomes="d3")
        check(st["low"] == 50 and st["high"] == 50,
              "a high key typed below the low key stops at the low key")
        st = ed.set_key("high", "x9", becomes="d3")
        check(st["high"] == 50, "what is not a note leaves the high key as it was")
        st = ed.set_key("high", "a#4")

        # The root itself can be left outside the range: it is silent too.
        st = ed.set_key("low", "a3")
        check(st["root"] == 55 and 55 in st["dim"]
              and st["keys_note"].startswith(". to 7 play A3 to A#4"),
              "the low key can be set above the root, which is then dimmed with the rest")
        ed.xdo("mousemove", round(ed.frame_x(s["frames"] // 2)), round(ed.wave_y(0.3)))
        ed.xdo("keydown", "comma")
        silent("the root, below the low key,", 0.4)
        ed.xdo("keyup", "comma")
        ed.xdo("keydown", "period")
        ed.wait(lambda st: st["held"] == [57] and st["voices"] == 1, "A3 to sound")
        time.sleep(0.9)
        ed.xdo("keyup", "period")
        ed.wait(lambda st: st["held"] == [] and st["voices"] == 0, "it to die away")
        check(True, "the root key is silent outside the range, and the keys inside it play")

        time.sleep(0.3)
        ed.app.terminate()
        ed.app.wait(timeout=5)
        out = ed.captured_audio() if capture else None

    # A file that names the keys it is played on opens with them.
    tmp = tempfile.mkdtemp(prefix="loopbench-range-")
    path = os.path.join(tmp, "ranged.wav")
    try:
        with_key_range(path, 48, 72)
        with Editor(path=path) as ed:
            s = ed.state()
            check((s["low_name"], s["high_name"]) == ("C3", "C5") and not s["modified"]
                  and s["dim"] == [k[0] for k in s["keys"] if not 48 <= k[0] <= 72]
                  and s["root"] == 55,
                  "a file that names its low and high keys opens with them: %s to %s"
                  % (s["low_name"], s["high_name"]))
    finally:
        if os.path.exists(path):
            os.unlink(path)
        os.rmdir(tmp)

    if not capture:
        return
    notes = [out[a:b] for a, b in sounds(out, rate)]
    check(len(notes) == 6, "all that was heard is the keys inside the range: D3, A#4, D3 "
          "under the mouse, D3 twice more and A3 (%d notes)" % len(notes))
    def cents(k, other):
        return 1200 * math.log2(pitch_of(notes[k], int(0.3 * rate), int(0.7 * rate), rate)
                                / pitch_of(notes[other], int(0.3 * rate), int(0.7 * rate), rate))
    check(abs(cents(1, 0) - 2000) < 5 and abs(cents(5, 0) - 700) < 5,
          "at their own pitches: A#4 is %.1f cents above D3, and A3 %.1f"
          % (cents(1, 0), cents(5, 0)))
    check(len(notes[3]) < (cut - down + 0.3) * rate and len(notes[3]) < (up - down - 0.8) * rate,
          "the key the low key passed sounded for %.2f s of the %.2f s it was down"
          % (len(notes[3]) / rate, up - down))


def test_shorten_under_key(data):
    """The loop end pulled back with the mouse, past the playhead, while a
    key is held: the note must go on sounding, cleanly, round the loop as it
    now is, for as long as the key is down. Checked in the editor's state
    and in the audio it sends out: on the root key with no fade, where every
    sample heard can be told, and a fifth above it with a fade, for its
    level, its steepest step, its pitch and the loop it is left going round."""
    src = [x / 32768.0 for x in data]
    natural = max(abs(src[i] - src[i - 1]) for i in range(1, len(src)))
    period = 113
    played = []
    with Editor(capture_audio=True) as ed:
        s = ed.set_release("fade")
        rate = s["rate"]
        capture = s["audio"] == "disk"
        for name, note, fade_ms in (("comma", 55, 0), ("w", 62, 20)):
            ed.set_fade(fade_ms)
            ed.xdo("mousemove", round(ed.frame_x(1000)), round(ed.wave_y(0.3)))
            ed.drag_marker("start", int(0.2 * rate))
            s = ed.drag_marker("end", int(1.8 * rate))
            ls, old_end = s["loop_start"], s["loop_end"]
            ed.xdo("keydown", name)
            before = ed.wait(lambda st: st["held"] == [note] and st["voices"] == 1
                             and 0.5 * rate < st["note_pos"] < 0.8 * rate,
                             "the held note to get well into the loop")
            new_end = ed.drag_marker("end", int(0.4 * rate), steps=14)["loop_end"]
            seen, deadline = [], time.time() + 1.5
            while time.time() < deadline:
                seen.append(ed.state())
                time.sleep(0.03)
            wraps = sum(b["note_pos"] < a["note_pos"] for a, b in zip(seen, seen[1:]))
            check(ls < new_end < 0.45 * rate < before["note_pos"]
                  and all(st["held"] == [note] and st["voices"] == 1 and st["note"] == note
                          and st["loop_end"] == new_end and ls <= st["note_pos"] < new_end
                          and st["status"].startswith("Playing") for st in seen)
                  and wraps >= 3,
                  "with %s held and the loop end pulled back past the playhead (from %.2f s "
                  "to %.2f s, the note at %.2f s), the note plays on round the loop as it now "
                  "is (%d times in 1.5 s)" % ("the root key" if note == 55 else "a fifth above",
                                              old_end / rate, new_end / rate,
                                              before["note_pos"] / rate, wraps))
            ed.xdo("keyup", name)
            ed.wait(lambda st: st["voices"] == 0 and st["held"] == [], "the note to die away")
            played.append((ls, old_end, new_end, seen[-1]["fade_frames"]))
            time.sleep(0.3)
        ed.app.terminate()
        ed.app.wait(timeout=5)
        out = ed.captured_audio() if capture else None

    if out is None:
        print("skip held-key audio checks: this SDL build cannot capture audio to a file")
        return
    notes = [out[a:b] for a, b in sounds(out, rate)]
    check(len(notes) == 2 and all(len(v) > 1.5 * rate for v in notes),
          "each note sounded without a break from when its key went down until it was let "
          "go (%s)" % ", ".join("%.2f s" % (len(v) / rate) for v in notes))
    release = int(0.06 * rate)

    # The root key, no fade: every sample heard is a sample of the note, and
    # every time it went back it went back in step.
    ls, old_end, new_end, fade = played[0]
    whole = [0.0] + list(notes[0])
    start, i, jumps = follow_note(whole, src, ls)
    check(len(whole) - i <= release + 70 and len(jumps) >= 4,
          "on the root key every sample heard, until the key is let go, is a sample of the "
          "note, in the order the note has them but for %d times that it goes back"
          % len(jumps))
    early = [j for j in jumps if j != (new_end, ls)]
    furthest = max(left for left, to in jumps)
    check(1 <= len(early) <= 14 and jumps[:len(early)] == early
          and all(ls <= to < left and whole_loops(data, ls, left, to) for left, to in early)
          and furthest < old_end - 0.2 * rate,
          "where the end was pulled back past it the note came round by the length the loop "
          "then had, or a whole number of them (%s), and never ran on to where the loop "
          "ended" % ", ".join("%.3f s to %.3f s" % (left / rate, to / rate) for left, to in early))
    settled = jumps[len(early):]
    step = max(abs(whole[k] - whole[k - 1]) for k in range(1, i))
    check(len(settled) >= 3 and set(settled) == {(new_end, ls)} and step <= natural * 1.5,
          "from then on it is the loop as it was left, %d times round; nothing clicks on the "
          "way (steepest step %.3f, in the note %.3f)" % (len(settled), step, natural))

    # A fifth above, with the fade: no gap, no cut, still a fifth above, and
    # left going round the short loop.
    ls, old_end, new_end, fade = played[1]
    fifth, ratio = notes[1], 2 ** (7 / 12)
    cycle = round(period / ratio)
    last = len(fifth) - release - int(0.01 * rate)
    there = levels(src, ls - fade - period, old_end + period, period)
    heard = levels(fifth, int(ls / ratio) + cycle, last - 2 * cycle, cycle)
    dip, bump = min(there) - min(heard), max(heard) - max(there)
    step = max(abs(fifth[k] - fifth[k - 1]) for k in range(1, last))
    check(fade > 400 and dip < 1.0 and bump < 1.0
          and step <= ratio * (natural * 1.75 + 2.0 / (fade + 1)),
          "a fifth above, with a %.0f ms fade, the note is heard without a gap or a cut as "
          "the loop is shortened under it (its level stays within %.2f dB below and %.2f dB "
          "above what the note has there; steepest step %.3f, in the note at that speed "
          "%.3f)" % (fade * 1000 / rate, max(dip, 0), max(bump, 0), step, natural * ratio))
    tail = int(0.5 * rate)
    cents = 1200 * math.log2(pitch_of(fifth, last - tail, last, rate)
                             / pitch_of(whole, i - tail, i, rate))
    check(abs(cents - 700) < 2.0,
          "it is still a fifth above the root key's note: %.2f cents" % cents)
    turn = (new_end - ls) / ratio
    begin = last - 2 * math.ceil(turn) - 64
    peak = max(abs(v) for v in fifth[begin:last])
    worst = max(abs(fifth[k] - sped_up(fifth, k + turn)) for k in range(begin, begin + int(turn), 5))
    check(worst < 0.001 * peak,
          "and is left going round the loop as it now is: what is heard comes again every "
          "%.1f samples, the length of the short loop at that speed, within %.3f%% of its peak"
          % (turn, 100 * worst / peak))


def main():
    data = read_mono(FIXTURE)
    test_keyboard(data)
    test_release(data)
    test_end_fade(data)
    test_key_range(data)
    test_shorten_under_key(data)
    test_audio_stream(data)
    test_shorten_held(data)
    test_loop_fade(data)
    test_nudge_held(data)
    test_slide_held(data)
    test_shift_loop(data)
    test_match_readout(data)
    test_snap_tick(data)
    test_length_readout(data)
    with Editor() as ed:
        s = ed.state()
        rate = s["rate"]
        check(s["frames"] == len(data), "the note is loaded")
        check(0 < s["loop_start"] < s["loop_end"] < s["frames"],
              "a starting loop lies inside the note")
        check(not s["modified"], "a freshly opened note has no unsaved changes")

        ed.xdo("mousemove", round(ed.frame_x(s["frames"] // 2)), round(ed.wave_y(0.3)))
        ed.key("space")
        ed.wait(lambda st: st["playing"] and st["pos"] > 0, "playback to start")
        check(True, "Space starts playback")

        # Drag both markers while the note plays, to a short loop around 0.6-0.8 s.
        want_end, want_start = int(0.8 * rate), int(0.6 * rate)
        s = ed.drag_marker("end", want_end)
        check(abs(s["loop_end"] - want_end) < 0.03 * rate, "dragging moves the loop end")
        check(is_rising_zero(data, s["loop_end"]), "the dragged loop end sits on a zero crossing")
        s = ed.drag_marker("start", want_start)
        check(abs(s["loop_start"] - want_start) < 0.03 * rate, "dragging moves the loop start")
        check(is_rising_zero(data, s["loop_start"]),
              "the dragged loop start sits on a zero crossing")
        check(s["playing"], "playback keeps running while the markers are dragged")
        check(s["modified"], "moving a marker marks the loop as unsaved")

        # The playhead must now stay inside the new loop and wrap around it.
        ls, le = s["loop_start"], s["loop_end"]
        ed.wait(lambda st: ls <= st["pos"] < le, "the playhead to enter the loop")
        wraps, prev, deadline = 0, None, time.time() + 1.5
        while time.time() < deadline:
            st = ed.state()
            if not (st["playing"] and ls <= st["pos"] < le):
                raise AssertionError("playhead left the loop: %r" % st)
            if prev is not None and st["pos"] < prev:
                wraps += 1
            prev = st["pos"]
            time.sleep(0.02)
        check(True, "the playhead stays between the markers")
        check(wraps >= 3, "the loop repeats (%d wraps in 1.5 s)" % wraps)

        # Shorten the loop while it plays: it carries on, shorter.
        s = ed.drag_marker("end", ls + (le - ls) // 3)
        check(s["loop_end"] < le and s["playing"], "the loop end can be shortened while playing")
        ed.wait(lambda st: st["playing"] and st["wrap_at"] == s["loop_end"]
                and s["loop_start"] <= st["pos"] < s["loop_end"], "the shorter loop to take over")
        deadline = time.time() + 0.5
        while time.time() < deadline:
            st = ed.state()
            if not (st["playing"] and s["loop_start"] <= st["pos"] < s["loop_end"]):
                raise AssertionError("playhead left the shortened loop: %r" % st)
            time.sleep(0.02)
        check(True, "the playhead then stays inside the shortened loop")

        # Arrow keys step the last-touched marker: a sample at a time, and
        # with Ctrl to the next zero crossing.
        before = ed.state()["loop_end"]
        ed.key("Right")
        after = ed.state()["loop_end"]
        check(after == before + 1, "Right arrow steps the loop end one sample on")
        before = after
        ed.key("ctrl+Right")
        after = ed.state()["loop_end"]
        check(after > before and is_rising_zero(data, after)
              and not any(is_rising_zero(data, i) for i in range(before + 1, after)),
              "Ctrl+Right steps the loop end to the next zero crossing")

        # Shift places a marker freely, off the zero crossings.
        target = after + 2000
        while is_rising_zero(data, target):
            target += 1
        s = ed.drag_marker("end", target, shift=True)
        check(not is_rising_zero(data, s["loop_end"]) and abs(s["loop_end"] - target) < 0.03 * rate,
              "Shift-drag places the loop end without snapping")

        # Markers cannot cross.
        s = ed.drag_marker("end", 0)
        check(s["loop_start"] < s["loop_end"], "the loop end cannot pass the loop start")

        ed.key("space")
        ed.wait(lambda st: not st["playing"], "playback to stop")
        check(True, "Space stops playback")

    print("gui test passed")


def out_of_time(signum, frame):
    raise AssertionError("the GUI test ran longer than %d s" % TIME_LIMIT)


if __name__ == "__main__":
    # Bound the whole run; raising here still closes the editor and its display.
    signal.signal(signal.SIGALRM, out_of_time)
    signal.alarm(TIME_LIMIT)
    try:
        main()
    except AssertionError as e:
        print("FAIL " + str(e))
        sys.exit(1)
