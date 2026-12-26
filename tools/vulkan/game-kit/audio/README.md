# Web Audio for phone games

A game's browser sound code, unchanged, on Violet. `wa.c` is the engine, checked
sample by sample against Chrome. `wa_js.c` gives it to QuickJS as `AudioContext`.
`wa_out.c` plays it on `/dev/violet/audio`. A game in C can use `wa.h` alone.

## Using it

List `wa.c`, `wa_js.c` and `wa_out.c` among the game's phone sources, with QuickJS's
headers on the include path. Then, on the script thread:

```c
static WaOut *speaker;
static void opened(Wa *w) { speaker = wa_out_start(w, 0); }
static void closed(Wa *w) { wa_out_stop(speaker); speaker = NULL; }

wa_decode = my_decode;      /* file bytes to 48 kHz float samples made at build time */
wa_js_opened = opened; wa_js_closed = closed;
wa_js_init(ctx, global);    /* before the game's script */

/* each frame: */
step_the_game(); run_jobs();        /* JS_ExecutePendingJob until none are left */
wa_js_poll(ctx); run_jobs();        /* sends this frame's sound, then onended and decoded files */
```

Call `wa_out_pause(speaker, 1)` when the app leaves the front and `0` when it returns.
Nothing is heard until `wa_js_poll` (or `wa_flush` from C) sends it, so all of a
frame's sounds start together.

## What it covers

Gain, biquad (all eight types), oscillator (four shapes), delay, stereo panner,
buffer source, compressor and script processor; every AudioParam method but
`setValueCurveAtTime`; one node feeding another's parameter; suspend, resume, close.

Missing: wave shaper, convolver, analyser, periodic waves, `addEventListener`,
`node.context`, rendering with `OfflineAudioContext` (it only decodes), and
resampling while decoding, so `wa_decode` should return 48 kHz.
To give a decoded file without a copy, set `wa_decode_buffer`: it is asked first and returns a `WaBuffer`, or NULL to use `wa_decode`.
A loop through a delay runs up to one block (2.7 ms) differently from Chrome.

At once: 1024 nodes, 4096 connections, 8192 scheduled parameter changes. Past
that a call is dropped and counted in `wa_stats`; nothing is allocated while rendering.

## Testing

```
node test/run.mjs                    # everything, about 20 seconds
node test/run.mjs --only dead-west   # some cases, without the sanitizers
```

It renders each case in `test/cases.js` in Chrome and here, and fails above
-80 dB (RMS error against RMS signal). It also runs the address, undefined and
thread sanitizers, holds the output thread up to see it recover, and writes the Dead West cues to a WAV file. `VIOLET_QUICKJS`,
`VIOLET_PLAYWRIGHT`, `VIOLET_PORTS` and `VIOLET_CHROME` say where its inputs are.

Against Chrome 159:

| Case | Error |
|---|---|
| Dead West's cues, 20 s | -95 dB |
| Mulholland Drive's engine and cues, 6 s | -102 dB |
| Fixed gain, whole-sample delay, a sample at its own speed | exact |
| Other buffer sources, delays and panners | -146 dB or better; -110 dB detuned |
| Automation | -120 dB or better |
| Filters | -102 dB or better; highpass -93 dB; cutoff moved by an oscillator -87 dB |
| Sine and triangle | -104 dB or better |
| Square and sawtooth | -96 dB; single samples -68 dB |
| Compressor | -124 dB; -91 dB with the default settings |

The square and sawtooth remainder is at their jumps. The likely cause is rounding in
Chrome's own wave tables, which a page cannot read to check.

## Cost

Measured by replaying two recorded Dead West sessions, 3 minutes and 2.5 minutes long,
built with the phone's code generation flags and counted on a Mac, per 2.7 ms block:

| Instructions | Median | 95th percentile | Heaviest second |
|---|---|---|---|
| Ride | 39,000 | 63,000 | 68,500 |
| Nightmare | 39,000 | 61,000 | 71,900 |

The heaviest second is 27 million instructions, 1.4% of a 2 GHz core at one
instruction a cycle. This version has not been timed on a phone.

Most of that comes from doing less: a fixed gain or panner is two factors carried
to whoever adds the sound up; a ramp is worked out once and then carried on; a
filter runs four samples at a time in floats when its rounding stays small.

## When the phone is busy

`wa_out` keeps 32 ms queued. If its thread is held up for longer, sound is lost. After
running out it keeps 16 ms more, and after nearly running out 8 ms more, up to 96 ms in
all. It gives 4 ms back after every 5 s in which the thinner queue would have done.

`wa_out_stats` gives `load`, but Violet has no clock for a thread's own CPU time, so on
the phone that includes time spent waiting while other threads ran. `undisturbed` is
nearer to the engine's own cost. A large gap between them means the core is shared.
