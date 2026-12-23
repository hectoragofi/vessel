// The real crash test: kills a process that is applying a large change set, at random moments.
//   node pkg/vessel/crash/run.mjs <empty work folder> [kills]
// Needs blood and clang on PATH and BLOOD_CC set. Only ever kills processes it started itself.
import { spawn, spawnSync } from 'node:child_process'
import { cpSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync, existsSync } from 'node:fs'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'

const here = dirname(fileURLToPath(import.meta.url))
const core = resolve(here, '..')
const work = resolve(process.argv[2] ?? fail('usage: run.mjs <work folder> [kills]'))
const wanted = Number(process.argv[3] ?? 60)
function fail(m) { console.error(m); process.exit(1) }

// Build.
const ws = join(work, 'ws')
rmSync(ws, { recursive: true, force: true })
mkdirSync(join(ws, 'vessel', 'command'), { recursive: true })
mkdirSync(join(ws, 'crashapp'), { recursive: true })
for (const f of readdirSync(core)) if (f.endsWith('.blood') && !f.endsWith('_tests.blood')) cpSync(join(core, f), join(ws, 'vessel', f))
for (const f of readdirSync(join(core, 'command'))) if (!f.endsWith('_tests.blood')) cpSync(join(core, 'command', f), join(ws, 'vessel', 'command', f))
writeFileSync(join(ws, 'vessel', 'package.blood'), 'Package { name: "vessel", src: "." }\n')
writeFileSync(join(ws, 'crashapp', 'package.blood'), 'Package { name: "crashapp", caps: [.Fs, .Env, .Stdio, .Clock], deps: [Dep { name: "vessel", caps: [.Fs, .Clock] }] }\n')
cpSync(join(here, 'app.blood.txt'), join(ws, 'crashapp', 'app.blood'))
writeFileSync(join(ws, 'workspace.blood'), 'Workspace { members: ["vessel", "crashapp"] }\n')
const exe = join(work, 'crash.exe')
const built = spawnSync('blood', ['build', 'crashapp.main', '-o', exe], { cwd: ws, encoding: 'utf8' })
if (built.status !== 0) fail(`build failed:\n${built.stdout}${built.stderr}`)

// The files before and after, as `path -> contents`; folders end in `/`.
const body = tag => `${tag}\n`.repeat(Math.ceil(32768 / (tag.length + 1)))
const before = new Map([['old/', '']]), after = new Map([['moved/', ''], ['fresh/', ''], ['fresh/deep/', '']])
for (let i = 0; i < 100; i++) { before.set(`edit${i}.txt`, body(`old ${i}`)); after.set(`edit${i}.txt`, body(`new ${i}`)) }
for (let i = 0; i < 20; i++) { before.set(`move${i}.txt`, body(`move ${i}`)); after.set(`moved/move${i}.txt`, body(`move ${i}`)) }
for (let i = 0; i < 20; i++) before.set(`old/gone${i}.txt`, body(`gone ${i}`))
for (let i = 0; i < 20; i++) after.set(`fresh/deep/n${i}.txt`, body(`made ${i}`))

const dir = join(work, 'run').replaceAll('\\', '/')
function reset() {
  rmSync(dir, { recursive: true, force: true })
  mkdirSync(join(dir, 'app', 'old'), { recursive: true })
  for (const [p, text] of before) if (!p.endsWith('/')) writeFileSync(join(dir, 'app', p), text)
  writeFileSync(join(dir, 'audit.log'), '')
}
function snapshot(root = join(dir, 'app'), prefix = '', out = new Map()) {
  for (const e of readdirSync(root, { withFileTypes: true })) {
    if (e.isDirectory()) { out.set(`${prefix}${e.name}/`, ''); snapshot(join(root, e.name), `${prefix}${e.name}/`, out) }
    else out.set(prefix + e.name, readFileSync(join(root, e.name), 'utf8'))
  }
  return out
}
const same = (a, b) => a.size === b.size && [...a].every(([k, v]) => b.get(k) === v)
const verdict = () => { const now = snapshot(); return same(now, before) ? 'old' : same(now, after) ? 'new' : 'mixed' }
const historyEnding = end => existsSync(join(dir, 'state', 'history')) ? readdirSync(join(dir, 'state', 'history')).filter(n => n.endsWith(end)).length : 0

/** Starts the program. `onReady` runs when it prints its first line. */
function start(mode, onReady) {
  const child = spawn(exe, [mode, dir], { stdio: ['pipe', 'pipe', 'pipe'] })
  let out = '', ready = false, readyAt = 0
  const exited = new Promise(done => child.on('close', code => done({ code, out, readyAt })))
  child.stdout.on('data', d => {
    out += d
    if (!ready && out.includes('\n')) { ready = true; readyAt = performance.now(); onReady?.(child) }
  })
  child.stderr.on('data', d => { out += d })
  return { child, exited }
}
const recover = () => spawnSync(exe, ['recover', dir], { encoding: 'utf8' })

/** Calls `then` once the history file of a change set being applied is there, unless `child` ends. */
function whenWriting(child, then) {
  const look = () => {
    if (child.exitCode !== null || child.signalCode !== null) return
    if (historyEnding('.pending') > 0) then(); else setImmediate(look)
  }
  look()
}

// How long an undisturbed apply takes, and how much of it is writing.
const times = []
let writing = 0
for (const mode of ['page', 'agent']) {
  reset()
  let from = 0
  const run = start(mode, child => whenWriting(child, () => { from = performance.now() }))
  const r = await run.exited
  if (from) writing = Math.max(writing, performance.now() - from)
  const took = performance.now() - r.readyAt
  if (!r.out.includes('done {') && !r.out.includes('done ')) fail(`apply failed: ${r.out}`)
  if (verdict() !== 'new') fail(`an undisturbed ${mode} apply did not produce the new files: ${r.out}`)
  times.push(took)
}
const span = Math.max(...times)
console.log(`undisturbed apply: page ${times[0].toFixed(0)} ms, agent ${times[1].toFixed(0)} ms, writing ${writing.toFixed(0)} ms`)

// A second process is refused while the first holds the state folder, and let in once it is dead.
reset()
let held
const gotIt = new Promise(done => { held = start('hold', done) })
await gotIt
const second = recover()
if (second.status !== 3 || !second.stdout.includes('already running')) fail(`second copy was not refused: ${second.status} ${second.stdout}`)
held.child.kill()
await held.exited
const third = recover()
if (third.status !== 0) fail(`the lock outlived the killed process: ${third.stdout}`)
console.log(`lock: second copy "${second.stdout.trim()}"; after killing the holder "${third.stdout.trim()}"`)

const tally = { old: 0, new: 0 }
let kills = 0, tries = 0, midway = 0, torn = 0
while (kills < wanted && tries < wanted * 4) {
  tries++
  reset()
  const mode = tries % 2 ? 'page' : 'agent'
  // Half the kills come at any moment of the run, half while the files are being written.
  const aimed = (tries & 2) !== 0
  const delay = Math.random() * (aimed ? writing : span)
  const kill = child => setTimeout(() => child.kill(), delay)
  const run = start(mode, child => aimed ? whenWriting(child, () => kill(child)) : kill(child))
  const r = await run.exited
  if (r.out.includes('done ')) continue // finished before the kill: not a crash
  kills++
  const unfinished = historyEnding('.pending') > 0
  if (unfinished) midway++
  if (verdict() === 'mixed') torn++
  const back = recover()
  const now = verdict()
  const clean = back.status === 0 && /^recovered \d+ 0 0 0/.test(back.stdout) && historyEnding('.pending') === 0
  if (now === 'mixed' || !clean) {
    fail(`kill ${kills} (${mode}, ${delay.toFixed(1)} ms${aimed ? ' into the writing' : ''}): ${now}; ${back.stdout}${back.stderr}`)
  }
  tally[now]++
}
console.log(`kills: ${kills} (of ${tries} starts); history unfinished: ${midway}; files mixed before recovery: ${torn}`)
console.log(`after recovery: old ${tally.old}, new ${tally.new}, mixed 0`)
rmSync(dir, { recursive: true, force: true })
if (kills < wanted) fail('not enough kills landed')
if (torn === 0) fail('no kill landed in the middle of the file writes, so the test proved nothing')
console.log('PASS')
