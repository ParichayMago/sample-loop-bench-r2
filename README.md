# Sample Loop Bench

A waveform editor for turning sustained recordings into playable sampled instruments.

Open a recorded note, drag the loop start and end markers over its waveform, and
listen to the loop repeat while you move them. Hold the note and nudge either
marker a sample at a time until the held part is in tune. A fade across the
loop point brings a held note back round without a click, and without a gap
while the loop is still out of step. A keyboard along the bottom plays the
looped note at the pitch of each key, from a root note that plays it as
recorded.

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
- Moving a marker never cuts the note off, and what plays is always the note
  and the loop as the markers have it. **If you shorten the loop under a held
  note**, by dragging or nudging the End marker back, the note does not run
  on to where the loop used to end. While the new end is still ahead of the
  playhead, the pass being played ends there. If the end is taken back past
  the playhead, or to less than a loop fade ahead of it, the playhead comes
  round into the loop there and then: with one fade of the usual length,
  begun at once, to the place inside the loop that is a whole number of loop
  lengths back from where it would have got to. A loop whose end is in step
  with its start is so come round in step, like its own seam, and one that
  is out of step glides as its seam does. With the fade at 0 the playhead
  goes to that place at once. From then on what you hear is the note and its
  loop, sample for sample, as if it had been played with that loop from the
  start. For the length of that one fade a dashed line shows where the pass
  comes round.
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
- **Left and Right nudge** what you last took hold of, a marker or the whole
  loop, **one sample at a time, and ten samples with Shift**. They are for
  tuning a loop by ear: press Play, take hold of the Start or the End marker
  (click it, or Tab to it) and nudge it while the note is held, until the held
  part falls into tune. The keys repeat while held down, and go by samples
  whether or not snap is on. One sample is the finest step there is: loop
  points are whole samples. Ctrl+Left and Ctrl+Right go to the previous or
  next zero crossing instead, and ten crossings with Shift. The whole loop
  moves by its start and keeps its length. Tab goes round the start marker,
  the end marker and the whole loop; the one chosen has its line drawn
  thicker, and the loop is lit up with both lines thick when the keys move
  all of it. The same figures as for a drag, the match among them, stay up
  beside it for a few seconds after each press.
  - The note sounds on through every nudge. The attack is not played again
    and the loop goes on coming round: a later end is used at once, an
    earlier one too (see above for an end nudged back to the playhead or past
    it), and a pass that is already fading into the loop start finishes that
    fade.
  - While the keys move it, the readout beside the marker has a line more:
    **how far the held pitch is from the recorded note, in cents, and whether
    it is sharp or flat**, as in "Pitch 7.7 cents flat". Flat, the loop is
    longer than a whole number of cycles of the note: nudge the End marker
    left or the Start marker right. Sharp, it is shorter: End right or Start
    left. "Pitch in tune" is shown within a twentieth of a cent, and a dash
    when the two ends of the loop are not the same wave, so that there is no
    pitch to tell. The figure is the pitch of what is played, since a loop
    goes round once in its length, and it is measured on the recording to a
    fraction of a sample, so it also tells how near the nearest whole sample
    can get. It stays up with the readout for a few seconds after the last
    press, and is in the heading of the Loop seam panel at all times.
  - **To nudge the whole loop along the note while it is held**, press Tab
    until both marker lines are thick (once, from the End marker), then
    Left or Right: a sample at a time, ten with Shift. Both ends move
    together, so the loop keeps its length and the held pitch stays where it
    is; the pitch line beside the loop stays up while the keys go and shows
    the same figure all the way. What changes is the stretch of the note
    that is held, and with it the match. Nothing is heard of the move
    itself: a loop that is in step stays in step on every pass, the one
    being played included, which comes round by the length of the loop when
    a key takes the loop back from under it.
  - On the way into tune the end of the loop is out of step with its start.
    It still comes round without a gap and without a click: the fade
    **glides** (see Fade below), which is heard as a slight bend in the
    pitch each time round. The bend shrinks with every nudge the right way
    and is gone when the loop is in tune. "glide … samples" beside the fade
    box counts the nudges left.
  - How much one sample does depends on the loop. It moves the seam by a
    112th of a cycle of the reed, whose cycle is 112.5 samples, and it
    changes the pitch that a short loop holds by one part in the loop's
    length: 15 cents for a loop of one cycle of the reed, 1.5 cents for ten
    cycles, a tenth of a cent for the loop the reed opens with.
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
    the two add up to the level of either.
  - **Glide.** When they are the same wave out of step, so many samples early
    or late, as they are while a loop is being nudged into tune, adding them
    as they lie would make them cancel where they overlap: at worst, half a
    cycle out, to silence in the middle of the fade, a gap every time the
    loop comes round. So the fade glides instead. It begins with the sound
    that fades in taken from that many samples off, where it is in step with
    the end of the loop, and through the fade plays both of them a little
    slower or a little faster, together, by just what brings the note to the
    loop start, exactly, as the fade ends. In place of the gap there is a
    bend in pitch for the length of the fade: a few cents for a loop one
    sample out of step with a 20 ms fade, a plain dip or rise in pitch for
    one that is half a cycle out, nothing at all for a loop that is in step.
    The level holds through it and nothing clicks. "glide … samples" beside
    the box says how far out of step the loop is, which is how far the loop
    end would have to move to be in step (its tooltip says which way, and
    how the fade is played meanwhile); nothing is shown for a loop that is
    in step. A loop shorter than the fade is all fade, and then the glide is
    what gives the held part the pitch that goes with the length of the
    loop, moving a step with each nudge.
  - A glide makes up no more than half the length of the fade, which keeps
    the note from being played slower than a quarter or faster than seven
    quarters of its speed. A fade much shorter than a cycle of the note
    cannot bring a loop that is half a cycle out into step: it glides as far
    as it can and holds the level less well. The 20 ms it starts with
    reaches half a cycle of any note from about 50 Hz up.
  - When the two sides are not the same wave at all, there is nowhere to
    glide to. They partly cancel where they overlap, which would be heard as
    a dip in the middle of the fade, so both are raised by just what makes up
    for it: by up to 3 dB in the middle for two sides that have nothing in
    common. How alike the two sides are is measured on the note itself, over
    50 ms or the fade if that is longer. "lift +… dB" beside the box shows
    how far the middle is raised; nothing is shown when nothing needs
    raising. The lift is held back where it would take the fade past full
    scale.
  - The part of the waveform that blends is shaded violet, with a solid line
    for the level of the loop as it fades out and a dashed line for what fades
    in; the lines bow upwards where the two are raised, and the shading is
    marked "fade, gliding" when the fade glides. A violet bar along the top
    marks the stretch before the loop start that fades in there; it plays
    unchanged where it is.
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
- Turn **Loop** off (Ctrl+L) to let the note play out through its release. If it is
  blending at that moment, what had faded in fades away again.
- Scroll to zoom around the pointer, Shift+scroll to move sideways, or drag in
  the overview strip at the top. **Zoom to Loop** (Ctrl+Z) and **Show All** (Ctrl+F) jump
  between the loop and the whole note.
- The **Loop seam** panel shows the last samples of the loop running into its
  first samples. The faint lines show what the recording itself did next; when
  the two sets of lines lie on top of each other the loop repeats cleanly.
  With a fade, the violet line is what is played up to the seam: the end of
  the loop giving way to the sound before the loop start, the two gliding
  into step when they are not.
  Scroll over the panel to show more or fewer samples. Its heading gives the
  match of the loop as it stands, how far the pitch of the held loop is from
  the recorded note, and the step left at the seam, which a fade brings
  close to nothing however well the loop matches.
- **The keyboard** along the bottom plays the looped note as an instrument.
  Press a key with the mouse, or with the computer keyboard, and the note
  sounds at the pitch of that key: the attack when the key goes down, then
  the loop, holding for as long as the key is down. Let go and it dies away
  in 60 ms.
  - Each key is labelled with its note name, C4 being middle C. The keys
    shown are the octave of the root and the octaves either side of it: five
    octaves in a window of the usual width, four in a narrow one.
  - **Root note**, to the left of the keyboard, says which key plays the note
    as it was recorded. That key is tinted blue and pointed out above the
    keys. Every other key plays the note higher or lower by as many
    semitones as it lies from the root, in equal temperament: a fifth above
    the root is seven keys up and sounds a fifth above it, an octave is
    twelve. Set it with the − and + buttons, the scroll wheel over the box,
    or click the note and type one, such as `G3`, `F#2` or `Bb4`, then Enter
    (Esc puts the old one back). A note typed without its octave is the one
    of that name nearest to the root there is.
  - **Low key** and **High key**, under the root note, bound the keys that
    play: the keys from the low key to the high key sound, and every key
    below the low key or above the high key is dimmed and silent, to the
    mouse and to the computer keyboard alike. They are set as the root note
    is, with − and +, the scroll wheel, or a typed note. Neither goes past
    the other: the low key stops at the high key, and a note typed beyond it
    is taken as the high key itself, so the least the range can be is one
    key. A key that is down when a bound moves past it falls silent. The
    root may be left outside the range, where it is silent like the rest and
    still what the others are tuned from. A newly opened note plays on every
    key, C-1 to G9, unless its file names a range.
  - A newly opened note has the root its file names, if the file has a
    `smpl` chunk. Otherwise the pitch of the recording is measured and the
    nearest key is taken, so that the keys play the notes they are labelled
    with: G3 for the reed, which is at 196 Hz. A recording with no steady
    pitch gets C4.
  - The computer keyboard reaches **from an octave below the root to two
    octaves above it**, laid out as the keys of a keyboard are: the white
    keys along the row from Z and then the row from Q, and each black key on
    the row above, between the two it lies between. With the root on a C that
    is Z S X D C V G B H N J M for the octave below it, the comma for the
    root, then L . ; / Q 2 W 3 E 4 R, T for the octave above, and 6 Y 7 U I
    9 O 0 P - [ up to ] two octaves above. From any other root the pattern
    of black and white moves along, and a root on a white key is still on
    the comma, with Z an octave below it and T and ] one and two octaves
    above; a root on a black key is on K, with A, 5 and = for its octaves.
    Each key on screen shows the computer key that plays it. **Page Up** and
    **Page Down** move them all an octave. Under the boxes is what they
    reach of the keys that play. Holding a key down does not
    strike the note again when the key repeats.
  - The letters and signs that have a use in the editor have it with
    **Ctrl**: Ctrl+L turns Loop on or off, Ctrl+Z zooms to the loop, Ctrl+F
    shows the whole note, and Ctrl with + and with - zoom in and out. Space,
    the arrows, Tab, Home and Esc are as they were. Shift does not change
    what the keys play, so they can be played while it is held to place a
    marker freely.
  - A key that is down is the key of its note until it comes up, whatever is
    pressed beside it. Hold a key and take the loop end back past the
    playhead, by dragging, with Shift or without, or with the arrow keys and
    Ctrl or Shift: the note goes on round the shortened loop.
  - What a key plays is what the root key plays, the attack and then the loop
    coming round with its fade, sped up or slowed down as a whole. Nothing
    about the loop is worked out afresh for a key, so a loop that comes round
    cleanly on the root comes round the same way on every key, in less time
    the higher the key: the fade lasts two thirds as long a fifth up, and
    half as long an octave up. Above the root, what the recording holds too
    high to be played at the output rate is left out rather than let fold
    back down as tones that were never in the note.
  - The root key plays the recording sample for sample.
  - Several keys can be down at once, each its own note, up to sixteen. When
    together they would pass full scale, all of the output is turned down by
    just what keeps it within it, and comes back up once they no longer
    would.
  - The playhead and the Playing figure go with the key pressed last that is
    still down. Everything that can be done to the loop under Play can be
    done under a held key: drag or nudge the markers, slide the loop, change
    the fade, turn Loop off to let the note play out through its release.
    With a key held on the computer keyboard the arrow keys still nudge.
- **Save As…** (Ctrl+S) writes a WAV with the loop points and the root note
  stored in a standard `smpl` chunk, which samplers read. The low and high
  keys go in a standard `inst` chunk, with the root note beside them: one is
  added once the range is less than every key, and a file that has one
  keeps its tuning, gain and velocities. The audio is copied unchanged. Loop
  points, a root note and a key range already in a file are shown when it is
  opened.

## Tests

    make test

runs the core tests (WAV loading and saving, zero-crossing search, the match
figure, the playback engine, the reed held through its loop point with a
short fade, the glide of a loop that is out of step, a held note whose loop
is nudged about a thousand times, the pitch figure against the pitch of
what is played, a held note whose whole loop is nudged along it, a
loop shortened under a held note against the same loop played from the
start, and the keyboard: note names, the pitch found for the reed, the root
key against the recording, other keys against the root key's output read at
their speed, attack and loop, what is left out above half the output
rate, and keys held while the loop end is taken back from under them against
the engine with its loop cut short at the same moment) and then drives the
real editor in a
private headless X display (needs Xvfb, xdotool and Python 3): it plays the
fixture, drags the markers and the whole loop, changes the fade and nudges the
loop with the arrow keys during playback, plays the keyboard with the
computer keys and the mouse, sets the root note and the low and high keys,
pulls the loop end back past the playhead under a held key, and checks the
editor
state, the audio sent to the output (the root key against the recording, a
fifth above it for its pitch and against the root key's output at that
speed, and a held key through a shortened loop for gaps, clicks and the loop
it is left in) and, where a screenshot can be taken (scrot), the shading.
No sound is played during tests.

## Layout

- `src/sample.c` — WAV reading and writing, waveform peaks, zero crossings,
  the match between a loop's end and its start
- `src/engine.c` — sample playback with a loop that can move while it plays,
  and the fade across the loop point, with its glide
- `src/keys.c` — note names, and the notes sounding from the keyboard: the
  engine's output played at the pitch of a key, several at once
- `src/main.c` — the GTK window, drawing and input, SDL audio output
- `tests/` — core tests and the headless GUI test

Setting `LOOPBENCH_STATE_FILE` to a path makes the editor write its state there
as JSON several times a second; the GUI test uses this to observe it.
