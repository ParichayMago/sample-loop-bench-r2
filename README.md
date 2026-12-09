# Sample Loop Bench

A waveform editor for turning sustained recordings into playable sampled instruments.

Open a recorded note, drag the loop start and end markers over its waveform, and
listen to the loop repeat while you move them. A fade across the loop point
brings a held note back round without a click.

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
  milliseconds is shown beside the marker until you let go, with the
  **match** of that loop under it (see below), which tells whether the cut
  is a clean one. Esc cancels a drag.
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
- **Drag inside the loop**, anywhere between the two markers, to move the
  whole loop along the note. Both markers move together and the loop keeps
  its length, so you can hunt for a stretch whose end already lines up with
  its start. The loop's length and where it starts are shown beside it while
  you drag, with its **match** under them (see below): slide the loop and
  stop where the figure is highest. With snap on, the loop start
  lands on zero crossings; hold Shift to place it freely. The loop stops at
  either end of the note rather than being squeezed, and it keeps playing
  while you move it. A click inside the loop, without dragging, still moves
  the playhead. Esc cancels a drag.
- Left and Right move what you last took hold of, a marker or the whole loop,
  to the previous or next zero crossing (one sample at a time when snap is
  off; ten steps with Shift). The whole loop moves by its start and keeps its
  length. Tab goes round the start marker, the end marker and the whole loop;
  the one chosen has its line drawn thicker, and the loop is lit up with both
  lines thick when the keys move all of it. The same figures as for a drag,
  the match among them, stay up beside it for a few seconds after each press.
- **Match** tells how well the end of the loop lines up with its start, as a
  percentage. It compares the recording leading up to the loop end with the
  recording leading up to the loop start, sample by sample: 100% when the two
  are the same wave, so that the loop comes round as if the note had never
  left; less for an end that is out of step with the start or at another
  level; 0% when the two have nothing in common. It is measured on the
  recording, not on what the fade makes of it, so it shows what the fade
  would otherwise hide: those two stretches are the ones the fade blends,
  and the better they match, the less the blend can be heard. They are
  compared over the length of the fade, or over 10 ms when the fade is
  shorter or off, so a longer fade asks for a longer stretch that fits. The
  figure is shown beside the loop or the marker while you move it, and at
  all times in the Loop seam panel. A loop that begins at the very start of
  the note is compared by what follows the two points instead, and one that
  takes up the whole note has no figure.
- **Fade**, beside the loop figures under the waveform, sets how long the end of
  the loop takes to blend into the loop start, in milliseconds (20 ms to begin
  with; 0 turns it off). Over that last stretch of each pass the loop fades
  out while the sound that leads up to the loop start fades in, so the jump
  back lands on sound that is already playing. Everything before the fade
  plays exactly as recorded: the attack and the note up to the loop start are
  never faded, on the first pass or any other.
  - The level of the note holds through the fade. When the end of the loop
    and the sound before the loop start are in step, as on a loop set on zero
    crossings of a steady note, one simply goes down as the other comes up and
    the two add up to the level of either. When they are not in step they
    partly cancel where they overlap, which would be heard as a dip in the
    middle of the fade, so both are raised by just what makes up for it: by
    up to 3 dB in the middle for two sides that have nothing in common. How
    alike the two sides are is measured on the note itself, over 50 ms or the
    fade if that is longer. "lift +… dB" beside the box shows how far the
    middle is raised; nothing is shown when nothing needs raising. The lift
    is held back where it would take the fade past full scale.
  - The part of the waveform that blends is shaded violet, with a solid line
    for the level of the loop as it fades out and a dashed line for what fades
    in; the lines bow upwards where the two are raised. A violet bar along
    the top marks the stretch before the loop start that fades in there; it
    plays unchanged where it is.
  - Change the fade at any time, also while the loop plays: use the − and +
    buttons (hold to keep going), the scroll wheel over the box, or click the
    number and type one, then Enter (Esc puts the old one back). Playback is
    never interrupted. A pass that is already blending finishes the fade it
    began, to the end and the loop start it was heading for, and the next pass
    takes the new fade and markers; while that pass is blending somewhere
    other than the markers show, its fade is shaded more faintly.
  - A fade can be no longer than the loop, nor than the part of the note
    before the loop start, since that is what fades in. When the loop allows
    less than you asked for, the longest it allows is used and shown beside
    the box.
  - The fade is part of playback in the editor. It is not stored in saved
    files, which hold the recording unchanged and the loop points.
- Turn **Loop** off (L) to let the note play out through its release. If it is
  blending at that moment, what had faded in fades away again.
- Scroll to zoom around the pointer, Shift+scroll to move sideways, or drag in
  the overview strip at the top. **Zoom to Loop** (Z) and **Show All** (F) jump
  between the loop and the whole note.
- The **Loop seam** panel shows the last samples of the loop running into its
  first samples. The faint lines show what the recording itself did next; when
  the two sets of lines lie on top of each other the loop repeats cleanly.
  With a fade, the violet line is what is played up to the seam: the end of
  the loop giving way to the sound before the loop start.
  Scroll over the panel to show more or fewer samples. Its heading gives the
  match of the loop as it stands and the step left at the seam, which a fade
  brings close to nothing however well the loop matches.
- **Save As…** (Ctrl+S) writes a WAV with the loop points stored in a standard
  `smpl` chunk, which samplers read. The audio is copied unchanged. Loop points
  already in a file are shown when it is opened.

## Tests

    make test

runs the core tests (WAV loading and saving, zero-crossing search, the match
figure, the playback engine, and the reed held through its loop point with a
short fade) and then drives the real editor in a private headless X display (needs
Xvfb, xdotool and Python 3): it plays the fixture, drags the markers and the
whole loop and changes the fade during playback and checks the editor state,
the audio sent to the output and, where a screenshot can be taken (scrot), the
shading.
No sound is played during tests.

## Layout

- `src/sample.c` — WAV reading and writing, waveform peaks, zero crossings,
  the match between a loop's end and its start
- `src/engine.c` — sample playback with a loop that can move while it plays,
  and the fade across the loop point
- `src/main.c` — the GTK window, drawing and input, SDL audio output
- `tests/` — core tests and the headless GUI test

Setting `LOOPBENCH_STATE_FILE` to a path makes the editor write its state there
as JSON several times a second; the GUI test uses this to observe it.
