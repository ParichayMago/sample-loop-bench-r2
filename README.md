# Sample Loop Bench

A waveform editor for turning sustained recordings into playable sampled instruments.

Open a recorded note, drag the loop start and end markers over its waveform, and
listen to the loop repeat while you move them.

fixtures/reed.wav is an original mono 22050 Hz sustained reed-like note with an attack and release.

## Build and run

Needs GTK 3, SDL2 and a C compiler.

    make
    ./build/loopbench fixtures/reed.wav

The file argument is optional; a note can also be opened with **Open…** or by
dropping a WAV file onto the window. Uncompressed PCM (8, 16, 24, 32-bit) and
float WAV files are supported. Files with more than two channels show and play
their first two.

## Using it

- **Play** (Space) plays the note from the playhead: the attack, then the loop,
  over and over. Click the waveform or the time ruler to move the playhead; if
  the note is playing it jumps there.
- **Drag the Start and End markers**, by their line or their flag, at any time.
  The loop that is playing changes as you drag, and the loop length in
  milliseconds is shown beside the marker until you let go. Esc cancels a drag.
- Moving a marker never cuts the note off. If you drag the End marker back past
  the playhead, the pass being played runs on to where the end was (shown by a
  dashed line), jumps back to the loop start there, and the loop has its new
  length from then on. While you keep dragging, each pass takes the end where
  the marker is when that pass begins. If you let go with the marker still
  ahead of the playhead, the current pass ends at the marker.
- With **Snap to zero crossings** on, a dragged marker is pulled to nearby
  points where the wave crosses zero going upward, which keeps loops free of
  clicks. While you drag, faint ticks (on the zero line and at the top and
  bottom of the waveform) mark the crossing the marker will land on; they turn
  white once it is on it. Hold Shift while dragging to place a marker freely.
- Left and Right move the marker you last touched to the previous or next zero
  crossing (one sample at a time when snap is off; ten steps with Shift). Tab
  switches between the two markers.
- Turn **Loop** off (L) to let the note play out through its release.
- Scroll to zoom around the pointer, Shift+scroll to move sideways, or drag in
  the overview strip at the top. **Zoom to Loop** (Z) and **Show All** (F) jump
  between the loop and the whole note.
- The **Loop seam** panel shows the last samples of the loop running into its
  first samples. The faint lines show what the recording itself did next; when
  the two sets of lines lie on top of each other the loop repeats cleanly.
  Scroll over the panel to show more or fewer samples.
- **Save As…** (Ctrl+S) writes a WAV with the loop points stored in a standard
  `smpl` chunk, which samplers read. The audio is copied unchanged. Loop points
  already in a file are shown when it is opened.

## Tests

    make test

runs the core tests (WAV loading and saving, zero-crossing search, the playback
engine) and then drives the real editor in a private headless X display (needs
Xvfb, xdotool and Python 3): it plays the fixture, drags the markers during
playback and checks both the editor state and the audio sent to the output.
No sound is played during tests.

## Layout

- `src/sample.c` — WAV reading and writing, waveform peaks, zero crossings
- `src/engine.c` — sample playback with a loop that can move while it plays
- `src/main.c` — the GTK window, drawing and input, SDL audio output
- `tests/` — core tests and the headless GUI test

Setting `LOOPBENCH_STATE_FILE` to a path makes the editor write its state there
as JSON several times a second; the GUI test uses this to observe it.
