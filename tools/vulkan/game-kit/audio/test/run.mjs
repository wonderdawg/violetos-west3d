// node run.mjs [--cache DIR] [--only NAME,NAME]
// Renders test/cases.js in Chrome's OfflineAudioContext and in wa.c, and compares every sample.
import {execFile, spawnSync} from 'node:child_process'
import {createRequire} from 'node:module'
import {promisify} from 'node:util'
import fs from 'node:fs'
import os from 'node:os'
import path from 'node:path'

const here = import.meta.dirname, audio = path.dirname(here), run = promisify(execFile)
const option = (name, or) => { const i = process.argv.indexOf(name); return i < 0 ? or : process.argv[i + 1] }
const scratch = process.env.VIOLET_SCRATCH ?? path.join(os.homedir(), '.gemini/antigravity/scratch')
const quickjs = process.env.VIOLET_QUICKJS ?? path.join(scratch, 'audit-deadwest/vendor/quickjs-2025-09-13')
const modules = process.env.VIOLET_PLAYWRIGHT ?? path.join(scratch, 'port-mulholland/browser/node_modules')
const ports = process.env.VIOLET_PORTS ?? path.join(scratch, 'VioletOS-w4-memory-trial/clock-evidence/arr-sampling/exp-test/claude-launch/ports')
const games = {'dead-west': path.join(ports, 'dead-west/reference/source/dead-west/web'), 'mulholland-drive': path.join(ports, 'mulholland-drive/reference/source')}
const chrome = process.env.VIOLET_CHROME ?? '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'
const cache = option('--cache', path.join(os.tmpdir(), 'violet-wa-test'))
const only = option('--only')?.split(',')
fs.mkdirSync(cache, {recursive: true})
const need = createRequire(path.join(modules, 'x.js'))
const began = Date.now()

// ---- Build: QuickJS once, wa.c three ways ----
const flags = ['-std=c11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-DWA_OUT_TEST', '-isystem', quickjs]
async function engine() {
  const parts = ['quickjs', 'cutils', 'dtoa', 'libregexp', 'libunicode'].map(f => [path.join(quickjs, f + '.c'), path.join(cache, f + '.o')])
  await Promise.all(parts.map(([from, to]) => fs.existsSync(to) ? 0 : run('clang', ['-O2', '-w', '-D_GNU_SOURCE', '-DCONFIG_VERSION="2025-09-13"', '-c', from, '-o', to])))
  const sources = ['wa.c', 'wa_js.c', 'wa_out.c', 'test/wa_test.c'].map(f => path.join(audio, f))
  await Promise.all([['fast', ['-O3']], ['memory', ['-O1', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']], ['threads', ['-O1', '-fsanitize=thread']]].map(([name, extra]) =>
    run('clang', [...flags, ...extra, ...sources, ...parts.map(p => p[1]), '-lm', '-o', path.join(cache, name)])))
}
function host(binary, args, env = {}) {
  const r = spawnSync(path.join(cache, binary), args, {encoding: 'utf8', maxBuffer: 1 << 26, env: {...process.env, ...env}})
  if (r.status !== 0) { console.error(r.stdout + r.stderr); throw Error(`${binary} ${args[0]} failed (${r.status ?? r.signal})`) }
  return r.stdout.trim()
}

// ---- Chrome ----
async function reference(script) {
  const browser = await need('playwright').chromium.launch({executablePath: chrome, headless: true})
  try {
    const page = await browser.newPage()
    page.on('pageerror', e => console.error('chrome:', e.message))
    await page.addScriptTag({content: script})
    const names = (await page.evaluate(() => caseNames)).filter(n => !only || only.includes(n))
    const save = (file, text) => fs.writeFileSync(path.join(cache, file), Buffer.from(text, 'base64'))
    for (const name of names) {
      const out = await page.evaluate(async name => {
        const base64 = f => { const b = new Uint8Array(f.buffer, f.byteOffset, f.byteLength); let s = ''; for (let i = 0; i < b.length; i += 32768) s += String.fromCharCode(...b.subarray(i, i + 32768)); return btoa(s) }
        const frames = caseFrames(name), ctx = new OfflineAudioContext(2, frames, 48000)
        let sprite
        const decode = ctx.decodeAudioData.bind(ctx)
        ctx.decodeAudioData = async bytes => { const b = await decode(bytes); sprite = b; return b }
        const due = build(name, ctx), pause = () => new Promise(r => setTimeout(r))
        if (name === 'dead-west') while (!sprite) await pause()
        const wrong = []
        for (const q in due) ctx.realSuspend(q / 375).then(async () => {
          if (Math.round(ctx.currentTime * 375) !== +q) wrong.push([q, ctx.currentTime * 375])
          await pause()
          for (const f of due[q]) f()
          await pause()
          ctx.realResume()
        })
        const b = await ctx.startRendering(), x = new Float32Array(2 * frames), l = b.getChannelData(0), r = b.getChannelData(1)
        for (let i = 0; i < frames; i++) { x[2 * i] = l[i]; x[2 * i + 1] = r[i] }
        if (wrong.length) throw Error('wrong quantum: ' + JSON.stringify(wrong.slice(0, 3)))
        return {x: base64(x), sprite: sprite && base64(sprite.getChannelData(0)), channels: sprite?.numberOfChannels}
      }, name)
      if (out.sprite) { if (out.channels !== 1) throw Error('the sprite was expected to be mono'); save('sprite.f32', out.sprite) }
      save(name + '.chrome.f32', out.x)
    }
    return {names, version: browser.version()}
  } finally { await browser.close() }
}

// ---- Compare ----
const floats = file => { const b = fs.readFileSync(path.join(cache, file)); return new Float32Array(b.buffer, b.byteOffset, b.length / 4) }
const dB = x => x > 0 ? 20 * Math.log10(x) : -Infinity
function compare(name) {
  const a = floats(name + '.chrome.f32'), b = floats(name + '.f32')
  let signal = 0, error = 0, peak = 0, at = -1, first = -1
  for (let i = 0; i < a.length; i++) {
    const d = Math.abs(a[i] - b[i])
    signal += a[i] * a[i]; error += d * d
    if (!(d <= peak)) { peak = d; at = i >> 1 }
    if (first < 0 && !(d < 1e-5)) first = i >> 1
  }
  return {name, relative: dB(Math.sqrt(error / signal)), peak: dB(peak), at, first, level: dB(Math.sqrt(signal / a.length))}
}

const LIMIT = -80 // dB, error against signal, both RMS
const script = (await need('esbuild').build({entryPoints: [path.join(here, 'cases.js')], bundle: true, write: false, format: 'iife', target: 'es2022', logLevel: 'error',
  define: {CROSSFIRE: 'false'},
  plugins: [{name: 'games', setup(b) {
    b.onResolve({filter: /^(dead-west|mulholland-drive)\//}, a => ({path: path.join(games[a.path.split('/')[0]], a.path.split('/')[1])}))
    // Mulholland's core.js brings in all of three.js; its sound needs only these.
    b.onResolve({filter: /^\.\/core\.js$/}, () => ({path: 'core', namespace: 'stub'}))
    b.onLoad({filter: /.*/, namespace: 'stub'}, () => ({contents: 'export const {sin,abs,min,max,floor}=Math,TAU=Math.PI*2,clamp=(v,a=0,b=1)=>min(b,max(a,v))'}))
  }}]})).outputFiles[0].text
const native = path.join(cache, 'cases.js')
// The phone has no atob and no MP3 decoder: a marker stands for the sprite, and wa_decode supplies its samples.
fs.writeFileSync(native, 'globalThis.window=globalThis;globalThis.atob=()=>"sprite";globalThis.clearTimeout=()=>{};' + script)
const [, {names, version}] = await Promise.all([engine(), reference(script)])
const sprite = path.join(cache, 'sprite.f32')
const costs = Object.fromEntries(host('fast', ['cases', native, sprite, '48000', cache, ...names]).split('\n').map(l => JSON.parse(l)).map(r => [r.name, r]))
const results = names.map(compare)
console.log(`Chrome ${version} against wa.c, dB\n${'case'.padEnd(22)}error/signal   peak error  first over -100  nodes left`)
let failed = 0
for (const r of results) {
  const bad = !(r.relative < LIMIT)
  failed += bad
  console.log(`${r.name.padEnd(22)}${r.relative.toFixed(1).padStart(12)}${r.peak.toFixed(1).padStart(13)}${String(r.first).padStart(16)}${String(costs[r.name].nodes).padStart(12)}${bad ? '  <-- over the limit, worst at ' + r.at : ''}`)
}
if (!only) {
  const memory = path.join(cache, 'memory-out'); fs.mkdirSync(memory, {recursive: true})
  console.log(host('memory', ['api', native, sprite, '48000']))
  console.log(host('memory', ['churn', '1'])); console.log(host('memory', ['churn', '2']))
  host('memory', ['cases', native, sprite, '48000', memory, ...names])
  console.log('address and undefined sanitizers: clean')
  console.log(host('threads', ['live', native, sprite, '48000', 'dead-west', '6'], {WA_OUT_TEST: path.join(cache, 'live.raw'), TSAN_OPTIONS: 'halt_on_error=1'}))
  console.log('thread sanitizer: clean')
  const c = JSON.parse(host('fast', ['cost', native, sprite, '48000']))
  console.log(`CPU on this Mac: ${(c.load * 100).toFixed(3)}% of a core with ${c.voices.toFixed(1)} extra voices, worst quantum ${c.worst_us} us of 2667, ${c.cycles} cycles and ${c.instructions} instructions a quantum; Dead West's cues ${(costs['dead-west'].load * 100).toFixed(3)}%`)
}
console.log(`${failed} over ${LIMIT} dB, ${((Date.now() - began) / 1000).toFixed(0)} s; sound to hear: ${path.join(cache, 'dead-west.wav')}`)
process.exit(failed ? 1 : 0)
