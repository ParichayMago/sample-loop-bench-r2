#!/usr/bin/env python3
"""Drives the real editor in a private headless display: plays the fixture,
drags both loop markers and changes the loop fade while it plays, and checks
that the loop follows. Slides the whole loop along the note and checks the
match figure shown beside it."""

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
TIME_LIMIT = 120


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
        self.key("f")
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


def follow_loop(out, src, loop_start):
    """Follows captured output against the note: it must be the note from its
    first sample, jumping back to the loop start now and then. Returns the
    output frame where the note starts, the frame where the output stops being
    that, and the note position before each jump back (the loop ends used)."""
    def same(i, pos, n=1):
        return all(abs(out[i + k] - src[pos + k]) < 1e-6 for k in range(n))

    start = next(i for i, v in enumerate(out) if v != 0) - 1
    i, pos, ends = start, 0, []
    while i < len(out) - 16:
        if not same(i, pos):
            # A jump can hide for a sample or two where both sides are equal.
            for back in range(4):
                if same(i - back, loop_start, back + 8):
                    ends.append(pos - back)
                    pos = loop_start + back
                    break
            else:
                break
        i += 1
        pos += 1
    return start, i, ends


def alike(src, rate, end, into, n):
    """How alike the n samples before `end` and the n before `into` are, from
    0 to 1: their correlation over the fade, or over 50 ms if it is shorter."""
    m = min(max(n, rate // 20), into)
    a, b = src[end - m:end], src[into - m:into]
    aa, bb = sum(x * x for x in a), sum(x * x for x in b)
    if aa == 0 or bb == 0:
        return 1.0
    return min(max(sum(x * y for x, y in zip(a, b)) / math.sqrt(aa * bb), 0.0), 1.0)


def fade_of(src, rate, loop_start, loop_end, n, straight=False):
    """What a pass plays over a fade of n samples: the end of the loop going
    down as the samples before the loop start come up, both raised by what
    holds the level when the two are not alike. With `straight` they are
    simply added as one goes down and the other comes up."""
    like = 1.0 if straight else alike(src, rate, loop_end, loop_start, n)
    played = []
    for j in range(n):
        x = (j + 1) / (n + 1)
        lift = 1 / math.sqrt(1 - 2 * (1 - like) * x * (1 - x))
        played.append(((1 - x) * src[loop_end - n + j] + x * src[loop_start - n + j]) * lift)
    return played


def follow_faded(out, src, rate, loop_start, loop_end):
    """Follows captured output of a loop that is faded: it must be the note
    from its first sample, exactly, up to where a pass starts to fade; from
    there to the loop end it must be the fade of that length; then it carries
    on from the loop start. Returns the output frame where the note starts,
    the frame where the output stops being that, and for each pass the
    length of its fade, the step in the output where it comes round and the
    output frame where its fade starts."""
    start = next(i for i, v in enumerate(out) if v != 0) - 1
    i, pos, passes, fades = start, 0, [], {}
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
            if n not in fades:
                fades[n] = fade_of(src, rate, loop_start, loop_end, n)
            same = next((j for j, v in enumerate(fades[n])
                         if i0 + j >= len(out) or abs(out[i0 + j] - v) >= 1e-5), n)
            best = max(best, (i0 + same, same == n, i0))
        i, whole, i0 = best
        if not whole:
            break
        n, pos = i - i0, loop_start
        passes.append((n, abs(out[i] - out[i - 1]), i0))
    return start, i, passes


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

    start, i, ends = follow_loop(out, src, ls)
    last = max(k for k, v in enumerate(out) if v != 0)
    check(i - start > 3.0 * rate and last - i < fade,
          "the audio output is the note and its loop, sample for sample, with no cut "
          "when the end is pulled back (%.1f s)" % ((i - start) / rate))
    check(len(ends) >= 8 and ends[0] == le and le2 in ends and ends[-1] == le3
          and ends.index(le2) < ends.index(le3) and all(le3 <= e <= le2 for e in ends),
          "the output loops at the end marker and follows it out and back (%d, %d, %d)"
          % (le, le2, le3))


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

        check(s["fade_like"] > 0.99 and s["fade_note"] == "",
              "the loop it opens with, on zero crossings, has both sides of its fade in step "
              "(%.3f alike), so nothing is raised" % s["fade_like"])

        # A loop that starts on a zero crossing and ends a quarter of a cycle
        # past one: it jumps at its seam, and its two sides are out of step,
        # so that added straight they would sag in the middle of the fade.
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
        lift = 10 * math.log10(2 / (1 + s["fade_like"]))
        check(s["fade_like"] < 0.25 and abs(s["fade_like"] - alike(src, rate, le, ls, frames(20))) < 1e-4
              and s["fade_note"] == "lift +%.1f dB" % lift,
              "its two sides are out of step (%.2f alike), and the editor says how far it "
              "raises the middle of the fade to hold the level (%s)"
              % (s["fade_like"], s["fade_note"]))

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
    start, i, passes = follow_faded(out, src, rate, ls, le)
    last = max(k for k, v in enumerate(out) if v != 0)
    lens = [n for n, step, at in passes]
    check(lens[:1] == [frames(20)],
          "the attack and the note up to the fade come out sample for sample; the fade then "
          "covers the last 20 ms before the loop end")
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
    straight = src[:le - n] + fade_of(src, rate, ls, le, n, straight=True) + src[ls:ls + 3 * period]
    dip, _ = level_range(straight, le - n, le, period)
    check(dip < -2.5 and lo > dip + 1.5 and lo > -1.25 and hi < 1.5,
          "the level of the note holds through the fade (%+.2f to %+.2f dB of the level either "
          "side; with one side just going down as the other comes up it would dip to %+.2f dB)"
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
        nxt = next(i for i in range(at + 1, total) if is_rising_zero(data, i))
        check(loop(s) == (nxt, nxt + length),
              "Right moves the whole loop to the next zero crossing, length unchanged")
        ed.key("shift+Left")
        s = ed.state()
        back = [i for i in range(nxt - 1, 0, -1) if is_rising_zero(data, i)][9]
        check(loop(s) == (back, back + length),
              "Shift+Left moves it ten crossings back, length unchanged")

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
        ed.key("Left")
        check(loop(ed.state()) == (first, first + length),
              "and the arrow key does not push it further")
        ed.drag(ed.frame_x(first) + 20, s["wave"][0] + 2, y, shift=True)
        s = ed.state()
        check(loop(s) == (0, length), "with Shift it goes right up to the start of the note")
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


def test_finish_pass(data):
    """Shortening the loop past the playhead leaves the pass being played
    alone; the loop wraps at its new end from the following pass on. Checked
    in the editor's state and in the audio it sends out."""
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
        check(s["playing"] and new_end < 0.45 * rate < s["pos"] < old_end
              and s["wrap_at"] == old_end,
              "with the end dragged back past the playhead, the pass plays on (playhead %.2f s, "
              "end marker %.2f s)" % (s["pos"] / rate, new_end / rate))

        prev, deadline = s["pos"], time.time() + 3
        while True:
            st = ed.state()
            if not st["playing"] or time.time() > deadline:
                raise AssertionError("the pass did not finish: %r" % st)
            if st["pos"] < prev:
                break
            prev = st["pos"]
            time.sleep(0.01)
        check(prev > old_end - 0.2 * rate and ls <= st["pos"] < new_end,
              "it runs on to the old end (%.2f s) before jumping back to the loop start"
              % (old_end / rate))

        wraps, prev, deadline = 0, st["pos"], time.time() + 1.2
        while time.time() < deadline:
            st = ed.state()
            if not (st["playing"] and ls <= st["pos"] < new_end and st["wrap_at"] == new_end):
                raise AssertionError("the new loop length was not taken: %r" % st)
            wraps += st["pos"] < prev
            prev = st["pos"]
            time.sleep(0.02)
        check(wraps >= 2, "from then on the loop has its new length (%d wraps)" % wraps)
        out = stop_and_capture(ed) if captured else None

    if out is None:
        print("skip shortened-loop audio check: this SDL build cannot capture audio to a file")
        return
    # What was heard: the note from its attack straight through to the old
    # end, untouched by the shortening, then the loop at its new length.
    start, i, ends = follow_loop(out, [x / 32768.0 for x in data], ls)
    last = max(k for k, v in enumerate(out) if v != 0)
    check(ends[:1] == [old_end] and last - i < int(rate * 0.005),
          "the pass playing when the loop was shortened is heard whole, up to the old end "
          "(%.2f s, sample for sample)" % (old_end / rate))
    check(len(ends) >= 4 and set(ends[1:]) == {new_end},
          "the following pass, and every one after, wraps at the new end (%.2f s, %d passes)"
          % (new_end / rate, len(ends) - 1))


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


def main():
    data = read_mono(FIXTURE)
    test_audio_stream(data)
    test_finish_pass(data)
    test_loop_fade(data)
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

        # Arrow keys step the last-touched marker to the next zero crossing.
        before = ed.state()["loop_end"]
        ed.key("Right")
        after = ed.state()["loop_end"]
        check(after > before and is_rising_zero(data, after)
              and not any(is_rising_zero(data, i) for i in range(before + 1, after)),
              "Right arrow steps the loop end to the next zero crossing")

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
