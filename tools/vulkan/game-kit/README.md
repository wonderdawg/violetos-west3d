# Native Vulkan game kit

One renderer kit for every 3D game on the Moto G Play. A game writes ordinary
Vulkan passes once. The Mac records them, checks the recording and signs it with
the existing development shader key. The phone app then sends only changed data.

## What you need that is not here

A fresh clone can neither build nor run these games. Outside the repository are:

- the Turnip and MoltenVK builds, the AArch64 runtime and the development shader
  key (`paths.py`, with the environment variable for each);
- each reference game and its recorded sessions (that game's `prepare.py`);
- a phone image with the Vulkan draw service.

## Commands

```
python3 kit.py mac    GAME OUT    # Mac renderer and the game's own tests
python3 kit.py record GAME OUT    # recordings, checks, development signature
python3 kit.py phone  GAME OUT    # app bundle for that exact recording
python3 kit.py verify GAME OUT    # recheck everything already built
python3 tests/kit_test.py         # kit tests, about 35 seconds
```

`sample/` is a complete small game. Copy its shape:

| File | Holds | Built for |
|---|---|---|
| `game.json` | name, app ID, sources, shaders | all |
| `game.c` | `vg_regions`, game state, per-frame data | Mac, recorder, phone |
| `passes.c` | `vg_setup`, `vg_commands` | Mac, recorder |
| `app.c` | `vg_app_*` callbacks (touch, focus, frame, save) | phone |
| `test.c` | scripted frames and checks | Mac |

## Rules a game must follow

- Commands never change after the first frame. Anything that varies is data:
  draw counts through `vg_set_draw`, everything else through a typed range.
- Report every write with `vg_dirty` or `vg_region_dirty`. The Mac build stops
  on a missed report, because the phone would show stale data.
- Per-frame constants go in an arena region. The 928-byte uniform range has
  fixed material rules in the phone service and stays zero here.
- The arena holds 16 MiB of storage buffers, constants and linear images, or
  21.3 MiB with `"large_arena": true`. The phone service accepts no other size.
  Image regions may overlap one another: several row widths over one pool. Read
  an image's row size with `vg_region_pitch`; the Mac and phone differ.
- The GPU notes which triangles touch each column of the picture in 16 KiB a
  column. Triangles past that go missing. `"large_visibility": true` gives 64 KiB
  for 0.8 MB more memory and no program space.
- Limits: 32768 vertices, 98304 indices, 1024 instances, 48 draw records,
  1048576 vertices drawn per frame, 262144 bytes of signed program (shaders,
  commands and descriptors). `record` prints the program size.
- Draw into tile memory: few passes, no needless loads, and clear or fully
  cover each target.
- The picture is 720x1528, shown below the 72 rows of the status icons. With
  `"full_screen": true` it is 720x1600 (`VG_H`) and the system lays its icons over
  the first 72 rows (`VG_SAFE_TOP`): continue the scene there, and keep text, meters
  and buttons out. Touches count from below the icons in both.
  Shaders get `VG_H` and `VG_SAFE_TOP` too, as floats. The icons are
  the system's alone; a game cannot read, move or hide them.

### System calls wait for the GPU

The phone's GPU service answers a draw only when the GPU has finished it, and
the runtime that serves every system call and page fault waits with it. A call
that takes 36 us on an idle phone took up to a whole draw (10 to 25 ms) during
play. So while the game runs:

- Hand work between threads through memory, not mutexes and conditions that
  sleep (`dead-west/workers.c`), and sleep only after a long pause.
- Take and drop memory freely: the phone build replaces `malloc()`
  (`vg_heap.h`) and never gives any back. `"warm_mb"` in `game.json` (8 if
  absent) is prepared before the first frame, at about 6.5 ms a MB.
- Touch memory of your own `mmap()` before play starts.
- An app has three fast cores: its first thread keeps one, the others get the
  second and third in turn, in the order they start. A thread that never rests
  holds up whatever shares its core, such as the frame thread or the sound.

### Where the GPU's time goes

`kit.py phone GAME OUT -D VG_PROBE=N --variant probe` stops the game at frame N
and logs the GPU time of every draw, alone and left out. "None" is what remains
without draws: compute, clears and the copy out. A layer over the whole screen
costs about 0.8 ms at 320 MHz before its shader does anything.

## What each result proves

Mac images prove appearance. `record` proves the program is repeatable, bounded
and accepted by the phone's own decoder. Neither proves phone speed. The phone
app logs real presentation times every 600 frames: average, p50, p95, p99, worst
and missed refreshes.

## Reusing a browser game's own module

`wasm/wasm2c.py module.wasm out name` turns a self-contained WebAssembly module
into C that computes the same bits, so the phone runs the reference's own
simulation and art. Each instance has its own memory, so a worker thread can
draw from a copy. `tests/wasm_test.py` checks every numeric
instruction against Node; each game's recorded sessions check the rest.
