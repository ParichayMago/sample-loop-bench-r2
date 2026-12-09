#!/usr/bin/env python3
"""Drives the real editor in a private headless display: plays the fixture,
drags both loop markers while it plays and checks that the loop follows."""

import json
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
TIME_LIMIT = 90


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

    def shot(self, path):
        subprocess.run(["scrot", "-o", path], env=self.env, check=True)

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


def test_length_readout():
    """While a marker is dragged, the loop length in ms is shown beside it."""
    with Editor() as ed:
        s = ed.state()
        rate, y = s["rate"], round(ed.wave_y(0.4))
        check(s["readout"] == "", "no loop length is shown beside a marker at rest")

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
                check(s["readout"] == expected(s) and beside(s, which),
                      "pressing the %s marker shows the loop length beside it (%s)"
                      % (which, s["readout"]))
                seen = {s["readout"]}
                for step in range(1, 6):
                    ed.xdo("mousemove", x + dx * step // 5, y)
                    s = ed.wait(lambda st: st["readout"] == expected(st), "the readout to update")
                    time.sleep(0.06)
                    s = ed.state()
                    if s["readout"] != expected(s) or not beside(s, which):
                        raise AssertionError("readout out of step with the loop: %r" % s)
                    seen.add(s["readout"])
                check(len(seen) >= 4 and s["loop_" + which] != before["loop_" + which],
                      "the length follows the %s marker as it is dragged (now %s)"
                      % (which, s["readout"]))
            finally:
                ed.xdo("mouseup", 1)
            ed.wait(lambda st: st["readout"] == "", "the loop length to hide on release")
        check(True, "the loop length disappears when the marker is released")


def main():
    data = read_mono(FIXTURE)
    test_audio_stream(data)
    test_finish_pass(data)
    test_snap_tick(data)
    test_length_readout()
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
