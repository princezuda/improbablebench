# Desktop utilities

Launch each utility from the Start menu, its desktop shortcut or the Run box. Each holds one working document. Closing and reopening the window keeps the unsaved work in memory for this session. **Use Save before shutdown.** New and Open save pending changes first. A failed save keeps the current work in the editor.

The first save of a new document chooses a numbered filename under `C:\Documents`. Rename or move it in Files. The apps compare the previous path and a content checksum when saving. An externally renamed, replaced or deleted document normally causes Save to create a separate copy. These checks help avoid lost edits, but they do not lock the file. Files in the system's RAM volume require a supported data volume for persistence across restarts.

## Notes

Open a text file from Files, or start with an empty note. Notes edits up to 32 KiB of single-byte CP437 text. Files containing a zero byte are rejected. It recognizes LF and CRLF. A file containing CRLF is normalized to CRLF when saved. New notes use LF. A tab key inserts spaces to the next four-column stop.

* Scroll with the wheel, both scroll bars, Page Up or Page Down. Lines do not wrap.
* Click or drag to set the cursor or select text. Use Shift with arrows, Home or End to extend a selection. Ctrl+Home and Ctrl+End go to the beginning or end of the file.
* Ctrl+A selects all. Ctrl+X, Ctrl+C and Ctrl+V use the Notes clipboard. Ctrl+Z undoes one edit. Ctrl+N starts a fresh note and Ctrl+S saves.

## Paint

Select a color below the canvas. Draw with Pen or Brush, erase with the right mouse button, or use Fill for a connected area of the same color. The numbered zoom button cycles through 1× to 5×. Pan with the scroll bars, wheel, arrow keys or Page Up and Page Down. Ctrl+Z restores the previous stroke or fill.

* Ctrl+S writes a 256 × 248, 16-color INK drawing. Ctrl+N starts a white canvas.
* BMP exports a new uncompressed 4-bit bitmap. It leaves the working document and original image intact.
* Opening a BMP converts it to an untitled drawing. The importer fits large images to the canvas, maps colors to the nearest entries in the Paint palette and ignores alpha. The size limit for a file is 32 KiB.
* The reader handles uncompressed 1, 4, 8, 16, 24 and 32-bit DIBs, RGB bitfields for 16 and 32-bit images, RLE4 and RLE8. It checks dimensions, offsets, palette bounds, row lengths and compression commands before using them. Width and height each have a 4096-pixel limit.

## Pulse Studio

Press Space or Play to hear the initial loop. Pulse runs three independent, monophonic 16-step parts. Each column lasts a sixteenth note. Choose a lane with the tabs or number keys 1 through 3.

| Lane | Output | Pitch relative to grid |
| --- | --- | --- |
| Speaker | PC speaker tone | As labeled |
| FM | AdLib-compatible OPL | One octave lower |
| PCM | 8 kHz unsigned mono triangle pluck through ISA DSP DMA | Two octaves lower |

Click a cell or drag to write notes. Click an existing note or drag with the right button to erase. Arrow keys and Enter toggle notes, Delete clears a step. M mutes the selected lane. Clear empties the selected lane. New starts an empty sequence. Plus and minus adjust tempo from 50 to 220 BPM. Ctrl+S saves a SEQ file with the tempo and notes. Mute switches remain session controls.

No physical speaker means no speaker output. FM requires hardware detected by the driver. A busy or unavailable DSP can skip PCM notes and lights the PCM warning. The clock uses 100 Hz system ticks. If the machine falls behind it skips missed steps to avoid a burst of delayed notes. Other sound-producing apps share the same hardware.

## Relay

Rotate the tiles to connect the gold generator to the entire board. Left click turns clockwise and right click reverses the turn. Keyboard players can move the outline with arrows and press Space. H gives a hint by orienting one tile. R resets the current stage. Space advances a completed board. Each puzzle is scrambled from a connected circuit.

## Aurora

This software-rendered 3D animation uses a 96-ring tube with 12 sides, fixed-point rotations, depth buckets and filled triangles. Click or press Space to pause. W or right click toggles wireframe. Plus and minus change the speed. It schedules up to 25 updates per second, subject to hardware and workload.

## Verification

Run `sh tests/apps.sh` from the project root. The tests link the app handlers to the real memory filesystem, graphics functions and font. They cover selection and undo, long notes and scrolling, filling an entire canvas, saving and reloading drawings, malformed bitmap records, tick wraparound, 150 solvable Relay levels, 256 Aurora frames and clipping while partly offscreen.

The native tests check requests to instrumented sound hooks and the generated sample data. They cannot establish audible output, physical DMA operation, graphics mode switching or boot stability. For a visual check, use `APP_TEST_FLAGS=-DAPPS_CAPTURE sh tests/apps.sh` to write the client area of each app to a PPM file under `build/`.
