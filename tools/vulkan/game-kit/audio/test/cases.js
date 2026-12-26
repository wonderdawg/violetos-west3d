// The same graphs for Chrome and for wa.c. Each case is [seconds, build(ctx, at)];
// at(quantum, f) runs f just before that quantum of 128 frames is rendered.
import {track} from 'dead-west/sound.js'
import * as mulholland from 'mulholland-drive/audio.js'

let state = 1
const seed = n => { state = n }
Math.random = () => {
  state = state + 0x6D2B79F5 | 0
  let t = Math.imul(state ^ state >>> 15, 1 | state)
  t = t + Math.imul(t ^ t >>> 7, 61 | t) ^ t
  return ((t ^ t >>> 14) >>> 0) / 4294967296
}
const set = (node, values) => { for (const k in values) if (node[k] && typeof node[k] === 'object') node[k].value = values[k]; else node[k] = values[k]; return node }
const chain = (...nodes) => nodes.reduce((a, b) => (a.connect(b), b))
function samples(ctx, seconds, rate = 48000, channels = 1, f = () => Math.random() - .5) {
  const b = ctx.createBuffer(channels, Math.round(seconds * rate), rate)
  for (let c = 0; c < channels; c++) { const d = b.getChannelData(c); for (let i = 0; i < d.length; i++) d[i] = f(i / rate, c) }
  return b
}
function noise(ctx, channels = 1, level = 1) { const s = set(ctx.createBufferSource(), {buffer: samples(ctx, .5, 48000, channels, () => (Math.random() * 2 - 1) * level), loop: true}); s.start(); return s }
function tone(ctx, hz, type = 'sine') { const o = set(ctx.createOscillator(), {type, frequency: hz}); o.start(); return o }
function lfo(ctx, hz, depth, param) { const d = set(ctx.createGain(), {gain: depth}); tone(ctx, hz).connect(d); d.connect(param) }
// A steady 1, so that a gain's output is its automation.
const one = ctx => { const s = set(ctx.createBufferSource(), {buffer: samples(ctx, .01, 48000, 1, () => 1), loop: true}); s.start(); return s }
const curve = f => (ctx, at) => { const g = ctx.createGain(); chain(one(ctx), g, ctx.destination); f(g.gain, ctx, at) }
const filter = (type, values) => [.6, ctx => chain(noise(ctx), set(ctx.createBiquadFilter(), {type, ...values}), ctx.destination)]
const play = (rate, f, channels = 1, s = .3) => [.6, ctx => {
  const b = set(ctx.createBufferSource(), {buffer: samples(ctx, s, rate, channels, (t, c) => Math.sin(2 * Math.PI * (300 + 40 * c) * t) * .7 + .1 * Math.random())})
  b.connect(ctx.destination); f(b, ctx)
}]
const osc = (type, hz, f) => [.6, ctx => { const o = set(ctx.createOscillator(), {type, frequency: hz}); o.connect(ctx.destination); if (f) f(o, ctx); else o.start() }]

const held = (first, up, tau, hold, down, fall) => [1.5, (ctx, at) => {
  const b = set(ctx.createBufferSource(), {buffer: samples(ctx, 1, 48000, 1, t => Math.sin(1900 * t)), loop: true, loopStart: .01, loopEnd: .99}); b.playbackRate.value = first; b.connect(ctx.destination)
  at(51, () => b.start(ctx.currentTime, .01))
  for (const q of [51, 81, 111, 251, 341]) at(q, () => { const t = ctx.currentTime, r = b.playbackRate; r.cancelAndHoldAtTime(t); r.setTargetAtTime(up, t, tau); r.setTargetAtTime(down, t + hold, fall); b.stop(t + 1.1) })
}]

const names = 'hit drop land trot cry fire0 load0 set0 fire1 load1 set1 fire2 load2 set2 fire3 load3 set3 fire4 load4 set4 fire5 load5 set5 fire6 load6 set6 fire7 load7 set7 fire8 load8 set8 skitter wet gulp gulpSip crit crash click damage clear gift fail call hoof case howl warning angry die bundle ember bottle lob boom scald flareCry snarl brushFire'.split(' ')
let game
const cases = {
  'gain': [.2, ctx => chain(noise(ctx, 2), set(ctx.createGain(), {gain: .37}), ctx.destination)],
  'param-set': [.2, curve(p => { p.setValueAtTime(.2, .01); p.setValueAtTime(.7, .0501); p.setValueAtTime(.4, 6400 / 48000); p.setValueAtTime(.9, 7167.5 / 48000) })],
  'param-linear': [.3, curve(p => { p.setValueAtTime(0, .01); p.linearRampToValueAtTime(1, .011); p.setValueAtTime(1, .1); p.linearRampToValueAtTime(.2, .2003) })],
  'param-exponential': [.4, curve(p => { p.setValueAtTime(.001, .0101); p.exponentialRampToValueAtTime(1, .1); p.exponentialRampToValueAtTime(.00005, .33) })],
  'param-target': [1.5, curve(p => { p.setTargetAtTime(.1, .0201, .04); p.setTargetAtTime(2, .3, .3); p.setTargetAtTime(0, 1.1, .02) })],
  'param-target-ramp': [.5, curve(p => { p.setTargetAtTime(.1, .0201, .1); p.linearRampToValueAtTime(1, .3); p.setTargetAtTime(.3, .35, .02); p.exponentialRampToValueAtTime(2, .45) })],
  'param-first-ramp': [.4, curve((p, ctx, at) => { p.linearRampToValueAtTime(.2, .1); at(60, () => p.exponentialRampToValueAtTime(1.5, ctx.currentTime + .1)) })],
  'param-value': [.4, curve((p, ctx, at) => { p.value = .3; at(20, () => { p.value = .8 }); at(40, () => p.setTargetAtTime(0, ctx.currentTime, .05)); at(60, () => { p.value = .5 }); at(80, () => { p.cancelScheduledValues(ctx.currentTime); p.value = 0 }); at(100, () => p.setTargetAtTime(1, ctx.currentTime, .1)) })],
  'param-cancel': [.4, curve((p, ctx, at) => { p.setValueAtTime(0, 0); p.linearRampToValueAtTime(1, .2); p.setValueAtTime(.5, .3); at(37, () => p.cancelScheduledValues(ctx.currentTime)); at(90, () => { p.setTargetAtTime(.48, ctx.currentTime, .014); p.setTargetAtTime(1, ctx.currentTime + .106, .11) }) })],
  'param-hold': [.9, curve((p, ctx, at) => {
    p.setValueAtTime(0, 0); p.linearRampToValueAtTime(1, .2); p.setValueAtTime(.5, .3)
    at(37, () => p.cancelAndHoldAtTime(ctx.currentTime))
    at(60, () => { p.exponentialRampToValueAtTime(.1, ctx.currentTime + .2); p.cancelAndHoldAtTime(ctx.currentTime + .1003) })
    for (const q of [120, 145, 170, 230]) at(q, () => { const t = ctx.currentTime; p.cancelAndHoldAtTime(t); p.setTargetAtTime(.94, t, .032); p.setTargetAtTime(0, t + .128, .154) })
  })],
  'param-input': [.5, ctx => { const g = set(ctx.createGain(), {gain: .5}); chain(one(ctx), g, ctx.destination); lfo(ctx, 7, .3, g.gain); lfo(ctx, 90, .1, g.gain) }],
  'sine': osc('sine', 440), 'sine-slow': osc('sine', .104),
  'square': osc('square', 150), 'sawtooth': osc('sawtooth', 77), 'triangle': osc('triangle', 810),
  'triangle-high': osc('triangle', 5200), 'sawtooth-detune': osc('sawtooth', 220, o => { o.detune.value = 130; o.start() }),
  'osc-sweep': osc('sine', 151, o => { o.frequency.setValueAtTime(900, .013); o.frequency.exponentialRampToValueAtTime(38, .3); o.start(.013); o.stop(.4004) }),
  'square-sweep': osc('square', 151, o => { o.frequency.setValueAtTime(900, .01); o.frequency.exponentialRampToValueAtTime(90, .3); o.start(.01); o.stop(.4) }),
  'osc-start': osc('sine', 1000, o => { o.start(.01001); o.stop(.05503) }),
  'lowpass': filter('lowpass', {frequency: 1620}), 'highpass': filter('highpass', {frequency: 300, Q: 2}),
  'bandpass': filter('bandpass', {frequency: 147, Q: 6}), 'peaking': filter('peaking', {frequency: 662, Q: .73, gain: 4.6}),
  'highshelf': filter('highshelf', {frequency: 3200, gain: 2.6}), 'lowshelf': filter('lowshelf', {frequency: 500, gain: -5}),
  'notch': filter('notch', {frequency: 900, Q: 3}), 'allpass': filter('allpass', {frequency: 700, Q: 2, detune: 300}),
  'filter-lfo': [1, ctx => { const f = set(ctx.createBiquadFilter(), {type: 'bandpass', frequency: 293, Q: 6}); chain(noise(ctx), f, ctx.destination); lfo(ctx, 3, 172, f.frequency) }],
  'filter-ramp': [.6, ctx => { const f = set(ctx.createBiquadFilter(), {frequency: 430, Q: .37}); chain(noise(ctx, 2), f, ctx.destination); f.frequency.setValueAtTime(430, .1); f.frequency.exponentialRampToValueAtTime(10580, .4) }],
  'filter-gain-ramp': [.6, ctx => { const f = set(ctx.createBiquadFilter(), {type: 'peaking', frequency: 900}); chain(noise(ctx), f, ctx.destination); f.gain.linearRampToValueAtTime(12, .4); f.Q.linearRampToValueAtTime(5, .3) }],
  'delay': [.6, ctx => chain(noise(ctx), set(ctx.createDelay(.3), {delayTime: .106}), ctx.destination)],
  'delay-part': [.6, ctx => chain(noise(ctx, 2), set(ctx.createDelay(.3), {delayTime: .01234567}), ctx.destination)],
  'delay-sweep': [.6, ctx => { const d = set(ctx.createDelay(), {delayTime: .05}); chain(noise(ctx), d, ctx.destination); d.delayTime.linearRampToValueAtTime(.02, .5) }],
  'pan-mono': [.3, ctx => chain(noise(ctx), set(ctx.createStereoPanner(), {pan: -.43}), ctx.destination)],
  'pan-stereo': [.3, ctx => { for (const pan of [-.6, .64]) chain(noise(ctx, 2), set(ctx.createStereoPanner(), {pan}), ctx.destination) }],
  'pan-sweep': [.3, ctx => { const p = ctx.createStereoPanner(); chain(noise(ctx, 2), p, ctx.destination); p.pan.setValueAtTime(-1, 0); p.pan.linearRampToValueAtTime(1, .3) }],
  'source': play(48000, b => b.start(.05)), 'source-32k': play(32000, b => b.start(), 2),
  'source-rate': play(48000, b => { b.playbackRate.value = 1.0371; b.start(.0123, .05, .1) }),
  'source-start': play(48000, b => b.start(.01001, .0333)), 'source-detune': play(22050, b => { b.detune.value = -350; b.start(.01001) }),
  'source-offset': play(48000, b => { b.playbackRate.value = 1.1; b.start(.01001, .0333) }), 'source-offset-loop': play(48000, b => { b.loop = true; b.start(0, .0333) }),
  'source-grain': play(48000, b => { b.playbackRate.value = 1.1; b.start(.01001, .0333, .10007) }), 'source-grain-one': play(48000, b => b.start(.01001, .0333, .10007)),
  'source-grain-round': play(48000, b => b.start(.01001, .0332, .10007)),
  'source-grain-up': play(48000, b => b.start(.01001, .0332, .10008)),
  'source-loop': play(48000, b => { b.loop = true; b.loopStart = .0512; b.loopEnd = .0934; b.playbackRate.value = .58; b.start(.02, .0512); b.stop(.45) }),
  'source-loop-duration': play(48000, b => { b.loop = true; b.start(.02, .1, .4) }),
  'source-rate-moves': play(48000, b => { b.loop = true; b.playbackRate.value = .58; b.playbackRate.setTargetAtTime(1.18, .1, .115); b.playbackRate.setTargetAtTime(.34, .3003, .14); b.start(0) }),
  // As sound.js holds a trigger: hold, approach, release, extended before it has ended.
  'source-held': held(.9, 1.04, .09, .128, .58, .27), 'source-held-spin': held(.58, 1.18, .115, .106, .34, .14),
  'gain-held': [1.5, curve((p, ctx, at) => { p.value = 0
    for (const q of [50, 80, 110, 250]) at(q, () => { const t = ctx.currentTime; p.cancelAndHoldAtTime(t); p.setTargetAtTime(.94, t, .032); p.setTargetAtTime(0, t + .128, .154) }) })],
  // Times whose frame numbers round a hair up (28) and down (54).
  'osc-rounding': [.6, (ctx, at) => { for (const q of [28, 54, 100]) at(q, () => { const o = ctx.createOscillator(), t = ctx.currentTime; o.connect(ctx.destination); o.frequency.setValueAtTime(167, t); o.frequency.exponentialRampToValueAtTime(64, t + .05); o.start(t); o.stop(t + .06) }) }],
  'gain-rounding': [.6, (ctx, at) => { for (const q of [28, 54, 100]) at(q, () => { const g = ctx.createGain(), t = ctx.currentTime; chain(one(ctx), g, ctx.destination); g.gain.setValueAtTime(0, t); g.gain.linearRampToValueAtTime(.3, t + .0016); g.gain.exponentialRampToValueAtTime(.00005, t + .1) }) }],
  'filter-held': [1.5, (ctx, at) => { const f = set(ctx.createBiquadFilter(), {type: 'bandpass', Q: .66, frequency: 3700}); chain(noise(ctx), f, ctx.destination); const p = f.frequency
    for (const q of [50, 80, 110, 250]) at(q, () => { const t = ctx.currentTime; p.cancelAndHoldAtTime(t); p.setTargetAtTime(2500, t, .049); p.setTargetAtTime(5100, t + .106, .097) }) }],
  'compressor': [1.5, ctx => { const g = ctx.createGain(); chain(noise(ctx, 2), g, set(ctx.createDynamicsCompressor(), {threshold: -13, ratio: 4, attack: .004, release: .17}), ctx.destination)
    for (let i = 0; i < 10; i++) { g.gain.setValueAtTime([.05, .9, .3, 1.4, 0][i % 5], i * .15) } }],
  'compressor-default': [1, ctx => { const g = set(ctx.createGain(), {gain: 0}); chain(tone(ctx, 220), g, ctx.createDynamicsCompressor(), ctx.destination); g.gain.setValueAtTime(.8, .2); g.gain.setTargetAtTime(0, .5, .05) }],
  'mixed-channels': [.4, (ctx, at) => { const bus = set(ctx.createGain(), {gain: .5}); bus.connect(ctx.destination); tone(ctx, 300).connect(bus); chain(noise(ctx), set(ctx.createStereoPanner(), {pan: .4}), bus) }],
  'dead-west': [20, (ctx, at) => {
    game.unlock(); game.wind(.55)
    names.forEach((name, i) => at(38 + i * 90, () => game.cue(name, .5 + .4 * Math.random(), Math.random() * 1.6 - .8, .9 + .2 * Math.random(), i % 11, name === 'hit' || name === 'wet' || name === 'drop' ? i % 8 : -1)))
    // Held fire: the continuous voices extend instead of starting again.
    for (let i = 0; i < 12; i++) at(5900 + i * 30, () => game.cue(i < 6 ? 'fire6' : 'fire7', .8, .1))
    // A crowded moment, as in play.
    for (let i = 0; i < 40; i++) at(6400 + i * 20, () => { game.cue('hit', .8, Math.random() - .5, 1, 0, i % 8); game.cue(['fire5', 'wet', 'skitter', 'die', 'damage'][i % 5], .7, Math.random() - .5, 1, 3 + i % 7) })
    for (let i = 0; i < 24; i++) at(100 + i * 290, () => game.night(.3 + .02 * i, i < 20 ? i : 20, i % 3 === 2, i * .9))
  }],
  // An engine's pitch, sent towards a new target every frame.
  'osc-steered': [6, (ctx, at) => {
    const o = ctx.createOscillator(), p = o.frequency; o.connect(ctx.destination); p.setValueAtTime(723, 0); o.start()
    for (let i = 0; i < 370; i++) at(6 * i, () => p.setTargetAtTime(885 + 277 * Math.sin(i / 60 * 4.1) + 33 * Math.sin(i / 60 * 2.1), ctx.currentTime, .038))
  }],
  // Another game's module: engine, siren and road, with its passing sounds on top.
  'mulholland': [6, (ctx, at) => {
    const m = mulholland; m.audioStart()
    for (let i = 0; i < 370; i++) at(6 * i, () => m.audioUpdate(i / 60, 18 + 9 * Math.sin(i / 50), .6 * Math.sin(i / 23), .1, 30 - i / 20, i % 90 / 90))
    const cues = [() => m.impact(.8, true), () => m.chargeSound(), () => m.bodyHit(.7, .4), () => m.horn(1, -.4, 6, .5, .02, true), () => m.ping(3, .3), () => m.burnSound(-.5, 9), () => m.upgrade(2), () => m.rotors(.8, -.3), () => m.thunder(.5, .8), () => m.rotors(.3, .6), () => m.horn(3, .7, 3, .9, 0, false)]
    cues.forEach((f, i) => at(61 + i * 170, f))
  }],
  'voices': [20, ctx => { game.unlock(); game.wind(.55); game.night(.6, 3, true, 1) }],
}

let due = {}
globalThis.caseNames = Object.keys(cases).filter(n => n !== 'voices')
// Builds a case on a context whose resume and suspend are left to the test.
globalThis.build = (name, ctx) => {
  due = {}; seed(12345)
  ctx.realResume = ctx.resume.bind(ctx); ctx.realSuspend = ctx.suspend.bind(ctx)
  ctx.resume = ctx.suspend = () => Promise.resolve()
  globalThis.ctx = ctx
  const Real = globalThis.AudioContext
  globalThis.AudioContext = function () { return ctx }
  game = track()
  cases[name][1](ctx, (q, f) => { (due[q] ??= []).push(f) })
  globalThis.AudioContext = Real
  return due
}
globalThis.caseFrames = name => Math.ceil(cases[name][0] * 375) * 128
globalThis.begin = name => { build(name, new AudioContext()); return caseFrames(name) }
globalThis.due = q => { for (const k of Object.keys(due)) if (+k <= q) { const f = due[k]; delete due[k]; for (const g of f) g() } }
globalThis.end = () => { ctx.close(); globalThis.ctx = game = undefined; due = {} }
let alive = 0
globalThis.keep = n => {
  while (alive < n) {
    const s = ctx.createBufferSource(), f = set(ctx.createBiquadFilter(), {type: 'peaking', frequency: 662, Q: .73, gain: 4.6}), g = ctx.createGain(), p = set(ctx.createStereoPanner(), {pan: Math.random() - .5}), t = ctx.currentTime
    s.buffer = globalThis.clip ??= samples(ctx, .7); s.playbackRate.value = .9 + .2 * Math.random()
    g.gain.setValueAtTime(0, t); g.gain.linearRampToValueAtTime(.1, t + .001); g.gain.setValueAtTime(.1, t + .5); g.gain.linearRampToValueAtTime(0, t + .6)
    chain(s, f, g, p, ctx.destination); alive++; s.onended = () => alive--; s.start(t, .02 * Math.random(), .6)
  }
  return alive
}
// What a page may ask besides sound. Run by wa_test api; step renders n quanta.
globalThis.api = async (step, turn) => {
  const is = (a, b, what) => { if (a !== b) throw Error(`${what}: ${a}, not ${b}`) }
  const throws = (f, name) => { try { f() } catch (e) { is(e.name, name, String(f)); return } throw Error('did not throw: ' + f) }
  const c = new webkitAudioContext({latencyHint: 'interactive'}), log = []
  is(c.state, 'running', 'state'); is(c.sampleRate, 48000, 'rate'); is(c.currentTime, 0, 'time')
  c.onstatechange = () => log.push(c.state)
  const g = c.createGain(), p = g.gain
  is(g.gain, p, 'same param'); is(p.value, 1, 'value'); is(p.defaultValue, 1, 'default'); is(g.connect(c.destination) instanceof Object, true, 'chain')
  p.value = .25; is(p.value, .25, 'value before rendering')
  is(p.linearRampToValueAtTime(.75, .1).setValueAtTime(.75, .2), p, 'chained events')
  step(38); is(Math.abs(p.value - .75) < 1e-6, true, 'value after the ramp')
  throws(() => p.exponentialRampToValueAtTime(0, 1), 'RangeError'); throws(() => { p.value = NaN }, 'TypeError')
  const b = c.createBuffer(2, 480, 48000), d = b.getChannelData(1)
  is(b.getChannelData(1), d, 'same array'); is(b.duration, .01, 'duration'); is(d.length, 480, 'length')
  b.copyToChannel(new Float32Array([1, 2, 3]).subarray(1), 1, 4); is(d[5], 3, 'copied')
  const out = new Float32Array(2); b.copyFromChannel(out, 1, 4); is(out[0], 2, 'copied back')
  let s = c.createBufferSource(); throws(() => s.stop(), 'InvalidStateError')
  s.buffer = b; is(s.buffer, b, 'buffer'); s.connect(g); s.start(); throws(() => s.start(), 'InvalidStateError')
  s.onended = e => log.push(e.type, e.target === s)
  const o = c.createOscillator(); o.type = 'triangle'; o.type = 'nonsense'; is(o.type, 'triangle', 'type')
  o.start(); o.onended = () => log.push('unheard'); o.stop(c.currentTime + .005)
  step(8); await turn(); is(log.join(), 'unheard,ended,true', 'ended')
  s = null; const t = c.currentTime; await c.suspend(); step(20); is(c.currentTime, t, 'suspended time'); is(c.state, 'suspended', 'state')
  await c.resume(); step(1); is(c.currentTime > t, true, 'time runs again')
  let blocks = 0; const sp = c.createScriptProcessor(512, 0, 1)
  sp.onaudioprocess = e => { blocks++; e.outputBuffer.getChannelData(0).fill(.5) }
  sp.connect(c.destination); for (let i = 0; i < 40; i++) { await turn(); step(1) }
  is(blocks >= 10 && blocks <= 13, true, blocks + ' blocks'); sp.disconnect()
  const file = new ArrayBuffer(8), sound = await new OfflineAudioContext(2, 1, 32000).decodeAudioData(file)
  is(sound.numberOfChannels, 1, 'decoded'); is(file.byteLength, 0, 'detached')
  await c.close(); is(c.state, 'closed', 'state'); is(await c.resume().catch(e => e.name), 'InvalidStateError', 'closed')
  is(log.slice(3).join(), 'suspended,running,closed', 'state changes')
  return 'ok'
}
