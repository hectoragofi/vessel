// notes.exe end to end, with windows that are never shown.
//   node examples/notes/test/e2e.mjs <empty work folder> <folder with node_modules>
// Needs blood and clang on PATH, BLOOD_CC set, and pnpm install done in examples/notes/web. The
// second folder holds @modelcontextprotocol/sdk. It builds a VESSEL_TEST_HIDDEN copy of the app
// and runs every process of it under helper.c's watchdog.
import { spawn, spawnSync } from 'node:child_process'
import { cpSync, existsSync, mkdirSync, readdirSync, statSync, readFileSync, rmSync, writeFileSync } from 'node:fs'
import { createRequire } from 'node:module'
import { createServer } from 'node:net'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'
import assert from 'node:assert/strict'
import { allowDebugPort } from './debug-port.mjs'

const here = dirname(fileURLToPath(import.meta.url))
const repo = resolve(here, '..', '..', '..')
const [workArg, modulesArg] = process.argv.slice(2)
if (!workArg || !modulesArg) { console.error('usage: e2e.mjs <work folder> <folder with node_modules>'); process.exit(2) }
const work = resolve(workArg)
const web = join(repo, 'examples/notes/web')
const { chromium } = createRequire(join(web, 'package.json'))('playwright-core')
const load = createRequire(join(resolve(modulesArg), 'x.js'))
const from = name => import(pathToFileURL(load.resolve(name)))
const { Client } = await from('@modelcontextprotocol/sdk/client/index.js')
const { StdioClientTransport } = await from('@modelcontextprotocol/sdk/client/stdio.js')

const sleep = ms => new Promise(r => setTimeout(r, ms))
let checks = 0
const ok = label => { checks++; console.log(`ok    ${label}`) }
const note = text => console.log(`      ${text}`)

// ---- build -----------------------------------------------------------------------------------
function run(command, args, options = {}) {
  const r = spawnSync(command, args, { encoding: 'utf8', ...options })
  if (r.status !== 0) throw new Error(`${command} ${args.join(' ')}:\n${r.stdout}${r.stderr}${r.error ?? ''}`)
  return r.stdout
}
const ws = join(work, 'ws'), dist = join(work, 'dist')
const exe = join(dist, 'notes.exe'), helper = join(work, 'helper.exe')
rmSync(ws, { recursive: true, force: true })
mkdirSync(dist, { recursive: true })
const members = ['pkg/vessel', 'pkg/vessel_mcp', 'pkg/vessel_win', 'examples/notes/commands', 'examples/notes/app']
for (const rel of [...members, 'pkg/vessel/command']) {
  mkdirSync(join(ws, rel), { recursive: true })
  for (const f of readdirSync(join(repo, rel))) {
    if (f.endsWith('.blood') && f !== '.blood' && !f.endsWith('_tests.blood')) cpSync(join(repo, rel, f), join(ws, rel, f))
  }
}
cpSync(join(repo, 'pkg/vessel_win/host'), join(ws, 'pkg/vessel_win/host'), { recursive: true })
cpSync(join(repo, 'package.lock'), join(ws, 'package.lock'))
writeFileSync(join(ws, 'workspace.blood'), `Workspace { members: [${members.map(m => `"${m}"`).join(', ')}] }\n`)
const manifest = join(ws, 'pkg/vessel_win/package.blood')
const flags = readFileSync(manifest, 'utf8')
assert.ok(flags.includes('c_flags: ['))
writeFileSync(manifest, flags.replace('c_flags: [', 'c_flags: ["-DVESSEL_TEST_HIDDEN", '))
run('blood', ['build', 'notes_app.main', '-o', exe], { cwd: ws })
run('llvm-objcopy', ['--subsystem=windows', exe])
run('pnpm', ['build'], { cwd: web, shell: true })
rmSync(join(dist, 'web'), { recursive: true, force: true })
cpSync(join(web, 'dist'), join(dist, 'web'), { recursive: true })
run('clang', ['-std=c17', '-O2', '-Wall', '-Wextra', '-Werror', '-D_CRT_SECURE_NO_WARNINGS', '-DUNICODE',
  '-D_UNICODE', '-municode', join(here, 'helper.c'), '-o', helper, '-luser32', '-ldwmapi', '-lpsapi', '-ladvapi32'])
ok('built the hidden test build, the page and the helper')

// ---- the app ---------------------------------------------------------------------------------
const running = new Set()
const freePort = () => new Promise(done => {
  const s = createServer().listen(0, '127.0.0.1', () => { const { port } = s.address(); s.close(() => done(port)) })
})
async function until(what, probe, ms = 15000) {
  let last
  for (const end = Date.now() + ms; Date.now() < end; await sleep(20)) {
    try { const got = await probe(); if (got) return got } catch (e) { last = e }
  }
  throw new Error(`never: ${what}${last ? ` (${last.message})` : ''}`)
}
const tool = (...args) => {
  const r = spawnSync(helper, args.map(String), { encoding: 'utf8', timeout: 60000 })
  return { status: r.status, out: r.stdout.trim() }
}

function folders(name) {
  const base = join(work, 'run', name)
  rmSync(base, { recursive: true, force: true })
  const f = { data: join(base, 'Vessel Notes'), state: join(base, 'state') }
  mkdirSync(f.data, { recursive: true })
  return f
}
const file = (f, name) => join(f.data, name)
const read = (f, name) => existsSync(file(f, name)) ? readFileSync(file(f, name), 'utf8') : null

/** Starts the app under the watchdog. `drive: false` starts it as a user would, with no debugging port. */
async function start(f, { args = [], drive = true, page = true } = {}) {
  const env = { ...process.env }
  let port
  if (drive) {
    env.VESSEL_TEST_DEBUG_PORT = String(port = await freePort())
    allowDebugPort('notes.exe', port)
  }
  // A killed app leaves its endpoint file behind; a new one is waited for.
  if (!drive && page) rmSync(join(f.state, 'mcp-endpoint'), { force: true })
  const started = Date.now()
  const child = spawn(helper, ['watch', exe, '--data', f.data, '--state', f.state, ...args], { env, stdio: ['ignore', 'pipe', 'pipe'] })
  running.add(child)
  const app = { child, started, err: '' }
  child.stderr.on('data', d => { app.err += d })
  child.stdout.on('data', d => { app.err += d })
  app.exit = new Promise(done => child.on('close', code => { running.delete(child); done(code) }))
  app.pid = Number(await until('the watchdog reports the app', () => app.err.match(/WATCH pid=(\d+)/)?.[1]))
  if (!page) return app
  if (!drive) { await until('the endpoint file', () => existsSync(join(f.state, 'mcp-endpoint'))); return app }
  app.browser = await until('the debugging port', () => chromium.connectOverCDP(`http://127.0.0.1:${port}`).catch(() => null), 30000)
  app.page = await until('the page', () => app.browser.contexts()[0]?.pages().find(p => p.url().startsWith('https://app.vessel.example/')))
  app.errors = []
  app.page.on('pageerror', e => app.errors.push(e.message))
  app.page.on('console', m => { if (m.type() === 'error') app.errors.push(m.text()) })
  await until('the list', () => app.page.evaluate(() => document.querySelector('nav') && !document.querySelector('.skeleton')))
  return app
}
async function stop(app) {
  await until('the window takes a close', () => tool('close', app.pid).status === 0)
  const code = await Promise.race([app.exit, sleep(15000).then(() => 'still running')])
  assert.equal(code, 0, `the app ends cleanly: ${app.err}`)
  await app.browser?.close().catch(() => {})
}

// ---- the page --------------------------------------------------------------------------------
// Clicks are dispatched in the page: a window that is never shown paints no frames to wait for.
const click = (app, selector, text) => until(`click ${selector} ${text ?? ''}`, () => app.page.evaluate(([selector, text]) => {
  const e = [...document.querySelectorAll(selector)].find(e => !text || e.textContent.includes(text))
  if (!e || e.disabled) return false
  e.click()
  return true
}, [selector, text]))
const area = (app, name) => app.page.locator(`textarea[aria-label="Text of ${name}"]`)
const shows = (app, name, value) => until(`the editor of ${name} shows ${JSON.stringify(value).slice(0, 60)}`,
  () => app.page.evaluate(n => document.querySelector(`textarea[aria-label="Text of ${n}"]`)?.value, name).then(v => v === value))
const type = (app, name, value) => area(app, name).fill(value, { timeout: 10000 })
const onDisk = (f, name, value) => until(`${name} on disk is ${JSON.stringify(value)?.slice(0, 60)}`, () => read(f, name) === value)
const titles = app => app.page.evaluate(() => [...document.querySelectorAll('.item .title')].map(e => e.textContent))

// ---- the agent -------------------------------------------------------------------------------
async function agent(f, name = 'e2e agent') {
  const client = new Client({ name, version: '1' })
  const transport = new StdioClientTransport({
    command: helper, args: ['watch', exe, '--mcp', '--data', f.data, '--state', f.state], env: process.env, stderr: 'pipe',
  })
  await client.connect(transport)
  const call = async (tool, args = {}) => {
    const r = await client.callTool({ name: tool, arguments: args })
    let value
    try { value = JSON.parse(r.content[0].text) } catch { value = r.content[0].text }
    return { error: !!r.isError, value, text: r.content[0].text }
  }
  const save = async (path, body) => {
    const before = await call('notes-read', { path })
    const r = await call('notes-save', { path, body, base_hash: before.error ? null : before.value.hash })
    assert.equal(r.value.status, 'needs_approval', r.text)
    return r.value.approval_id
  }
  const state = id => call('vessel_status', { id }).then(r => r.value.status)
  return { client, call, save, state, close: () => client.close() }
}
const dialogs = app => tool('dialogs', app.pid).out.split('\n').filter(Boolean).map(line => {
  const [hwnd, visible, enabled, sentence, words, action] = line.split('|')
  return { hwnd, visible: visible === '1', enabled: enabled === '1', sentence, words, action }
})
// The window exists a moment before its controls do, so wait for its sentence.
const dialog = app => until('an approval window with its sentence', () => dialogs(app).find(d => d.sentence))
const noDialog = app => until('the approval window is gone', () => dialogs(app).length === 0)
function press(window, answer) {
  assert.equal(tool('press', window.hwnd, answer).status, 0, `press ${answer}`)
}

// ---- the history window ------------------------------------------------------------------------
const ID = { entries: 200, sentence: 201, state: 202, changes: 203, undo: 204, clear: 205, notice: 206,
  question: 207, keep: 208, forget: 209, empty: 210 }
const history = app => {
  const line = tool('history', app.pid).out
  if (!line) return null
  const [hwnd, visible, rows, diff, undo, sentence, state, notice, parts] = line.split('|')
  return { hwnd, visible: visible === '1', rows: +rows, diff: +diff, undo: undo === '1', sentence, state, notice,
    shows: id => parts.trim().split(' ').includes(String(id)) }
}
const historyShows = (app, what, probe) => until(`history window: ${what}`, () => { const h = history(app); return h && probe(h) ? h : null })
const openHistory = async app => {
  assert.equal(tool('history-open', app.pid).status, 0)
  return historyShows(app, 'open', () => true)
}
const key = (app, id, k) => assert.equal(tool('key', history(app).hwnd, id, k).status, 0)
const listed = (app, text) => historyShows(app, `selected ${text}`, h => h.sentence.includes(text) && h.diff > 0)
/** An agent's save, approved. */
async function approved(app, bot, path, body) {
  const id = await bot.save(path, body)
  press(await dialog(app), 'approve')
  await noDialog(app)
  await until(`${path} applied`, async () => await bot.state(id) === 'applied')
}

// ---- a flood of reads ----------------------------------------------------------------------------
/** The page keeps answering while three agents call the most expensive read as fast as they can. */
async function floodOfReads() {
  const f = folders('flood')
  for (let i = 0; i < 50; i++) writeFileSync(file(f, `note ${i}.md`), `# Note ${i}\n\n${'some text\n'.repeat(400)}`)
  const app = await start(f)
  const latency = () => app.page.evaluate(async () => {
    const times = []
    for (let i = 0; i < 60; i++) {
      const id = `m${i}-${performance.now()}`
      const at = performance.now()
      await new Promise(done => {
        const on = e => { if (JSON.parse(e.data).id === id) { chrome.webview.removeEventListener('message', on); done() } }
        chrome.webview.addEventListener('message', on)
        chrome.webview.postMessage(JSON.stringify({ v: 1, id, cmd: 'notes.read', args: { path: 'note 1.md' } }))
      })
      times.push(performance.now() - at)
      await new Promise(r => setTimeout(r, 100))
    }
    times.sort((a, b) => a - b)
    return { median: times[30].toFixed(1), p95: times[57].toFixed(1), max: times[59].toFixed(1) }
  })
  const logs = () => readdirSync(f.state).filter(n => n.startsWith('audit')).map(n => `${n}=${statSync(join(f.state, n)).size}`).join(' ')
  // An agent at work reads every note once and is never turned away.
  const reader = await agent(f, 'reader')
  const list = await reader.call('notes-list')
  assert.ok(!list.error, list.text)
  for (let i = 0; i < 50; i++) {
    const r = await reader.call('notes-read', { path: `note ${i}.md` })
    assert.ok(!r.error, r.text)
  }
  await reader.close()
  ok('an agent reads the list and all 50 notes without meeting the limit')
  console.log('      page round trip, ms, idle:', JSON.stringify(await latency()))
  const bots = [await agent(f, 'flood one'), await agent(f, 'flood two'), await agent(f, 'flood three')]
  let flooding = true, sent = 0, ran = 0, limited = 0, said = ''
  const began = Date.now()
  const workers = bots.flatMap(bot => Array.from({ length: 16 }, async () => {
    while (flooding) {
      const r = await bot.call('notes-list'); sent++
      if (r.error) { limited++; said = r.text } else ran++
    }
  }))
  await sleep(500)
  console.log('      page round trip, ms, flood (first burst):', JSON.stringify(await latency()))
  const sustained = await latency()
  console.log('      page round trip, ms, flood (sustained):', JSON.stringify(sustained))
  // A slow machine takes longer to use up the calls: flood on until the limit is met.
  await until('the flood meets the limit', () => limited > 0, 300000)
  const refusing = await latency()
  console.log('      page round trip, ms, flood (limit reached):', JSON.stringify(refusing))
  flooding = false
  await Promise.all(workers)
  console.log(`      flood: ${sent} calls, ${ran} ran, ${limited} refused; logs: ${logs()}`)
  if (said) console.log(`      refusal: ${said}`)
  for (const b of bots) await b.close()
  await stop(app)
  const allowed = 600 + 10 * Math.ceil((Date.now() - began) / 1000)
  assert.ok(limited > 0 && ran <= allowed, `the flood was limited: ${ran} ran of at most ${allowed}, ${limited} refused`)
  assert.match(said, /^rate_limited: too many calls, so this one was not run\. Try again in \d+ seconds?\.$/)
  const main = readFileSync(join(f.state, 'audit.log'), 'utf8')
  assert.ok(!main.split('\n').some(l => l.includes('"caller":"agent:') && l.includes('"decision":"ran"')), 'agent reads stay out of the log of changes')
  assert.ok(readFileSync(join(f.state, 'audit-reads.log'), 'utf8').includes('"caller":"agent:flood one"'))
  assert.ok(Number(sustained.median) < 150, `the page stays responsive: ${JSON.stringify(sustained)}`)
  ok(`a flood of reads is limited (${ran} ran, ${limited} refused), logged apart, and the page stays responsive`)
}

try {
  // ---- the page against real files -------------------------------------------------------------
  let f = folders('page')
  writeFileSync(file(f, 'seed.md'), '# Seeded\n\nfrom disk\n')
  writeFileSync(file(f, 'binary.md'), Buffer.from([0xff, 0xfe, 0x00]))
  let app = await start(f)
  assert.ok((await titles(app)).includes('Seeded'))
  ok(`page: lists the notes on disk (${(await titles(app)).join(', ')})`)
  await click(app, '.item', 'Seeded')
  await shows(app, 'seed.md', '# Seeded\n\nfrom disk\n')
  ok('page: opens a note')

  await click(app, '[aria-label="New note"]')
  await app.page.locator('input[aria-label="Note name"]').fill('Plan', { timeout: 10000 })
  await click(app, 'button[type="submit"]')
  await onDisk(f, 'Plan.md', '# Plan\n\n')
  ok('page: creates a note as a real file')
  await type(app, 'Plan.md', '# Plan\n\nstep one\n')
  await onDisk(f, 'Plan.md', '# Plan\n\nstep one\n')
  ok('page: edits are saved to the file')
  const large = `# Plan\n\n${'a long line of text\n'.repeat(20000)}` // 400 KB, over the host's first buffer
  // Set as one input event: typing it through the debugging protocol takes minutes.
  await app.page.evaluate(value => {
    const e = document.querySelector('textarea')
    Object.getOwnPropertyDescriptor(HTMLTextAreaElement.prototype, 'value').set.call(e, value)
    e.dispatchEvent(new Event('input', { bubbles: true }))
  }, large)
  await onDisk(f, 'Plan.md', large)
  await type(app, 'Plan.md', '# Plan\n\nstep one\n')
  await onDisk(f, 'Plan.md', '# Plan\n\nstep one\n')
  ok('page: a 400 KB note is saved whole')

  // another program writes while the page has no idea: the save must be refused as stale
  writeFileSync(file(f, 'Plan.md'), 'changed by another program\n')
  await type(app, 'Plan.md', '# Plan\n\nstep two\n')
  await until('the conflict panel', () => app.page.evaluate(() => document.body.textContent.includes('This file changed elsewhere')))
  await sleep(1000)
  assert.equal(read(f, 'Plan.md'), 'changed by another program\n')
  ok('page: a stale save overwrites nothing and shows the conflict')
  await click(app, '.dock button', 'Keep both')
  await onDisk(f, 'Plan (my edits).md', '# Plan\n\nstep two\n')
  await shows(app, 'Plan.md', 'changed by another program\n')
  ok('page: Keep both keeps both versions')

  await click(app, '[aria-label="Delete note"]')
  await onDisk(f, 'Plan.md', null)
  ok('page: deletes the file')
  await click(app, '.toast button', 'Undo')
  await onDisk(f, 'Plan.md', 'changed by another program\n')
  await shows(app, 'Plan.md', 'changed by another program\n') // it is selected again, so the next click stays
  ok('page: its own undo writes the deleted note back')

  await click(app, '.item', 'binary')
  await until('unreadable', () => app.page.evaluate(() => document.body.textContent.includes("Couldn't open this note")))
  ok('page: a file that is not text is listed and said to be unreadable')
  assert.equal(await app.page.evaluate(() => typeof window.vesselPreview), 'undefined')
  assert.deepEqual(app.errors, [], 'page errors')
  ok('page: talked to the real backend, with no page errors')

  // ---- an agent --------------------------------------------------------------------------------
  await click(app, '.item', 'Seeded')
  let bot = await agent(f)
  const { tools } = await bot.client.listTools()
  assert.deepEqual(tools.map(t => t.name).sort(), ['notes-delete', 'notes-list', 'notes-read', 'notes-save', 'vessel_status'])
  const got = await bot.call('notes-read', { path: 'seed.md' })
  assert.equal(got.value.body, '# Seeded\n\nfrom disk\n')
  assert.ok((await bot.call('notes-list')).value.some(n => n.path === 'seed.md'))
  assert.equal(dialogs(app).length, 0)
  ok('mcp: lists 5 tools through notes.exe --mcp, and reading runs at once')
  for (const [name, args] of [['notes-read', { path: '../state/mcp-endpoint' }], ['notes-save', { path: 'sub/x.md', body: 'x', base_hash: null }],
    ['notes-save', { path: 'seed.md', body: 'x', base_hash: 'wrong' }], ['notes-delete', { path: 'gone.md', base_hash: 'x' }]]) {
    assert.ok((await bot.call(name, args)).error, name)
  }
  assert.equal(dialogs(app).length, 0)
  ok('mcp: bad names, a wrong hash and a missing file are refused without asking')

  let id = await bot.save('seed.md', 'agent says no\n')
  let window = await dialog(app)
  assert.equal(window.visible, false)
  assert.equal(window.sentence, '“e2e agent” wants to change 1 note')
  note(`approval window: "${window.sentence}" / "${window.words}" / [${window.action}]`)
  assert.equal(await bot.state(id), 'pending')
  press(window, 'deny')
  await noDialog(app)
  await until('denied', async () => await bot.state(id) === 'denied')
  assert.equal(read(f, 'seed.md'), '# Seeded\n\nfrom disk\n')
  ok('mcp: a save waits, the approval window opens hidden, and a no changes nothing')

  id = await bot.save('seed.md', '# Seeded\n\nby the agent\n')
  window = await dialog(app)
  assert.equal(read(f, 'seed.md'), '# Seeded\n\nfrom disk\n')
  press(window, 'approve')
  await onDisk(f, 'seed.md', '# Seeded\n\nby the agent\n')
  await shows(app, 'seed.md', '# Seeded\n\nby the agent\n')
  assert.equal(await bot.state(id), 'applied')
  ok('mcp: a yes changes the file, and the open page shows it')
  assert.equal(tool('undo', app.pid).status, 0)
  await onDisk(f, 'seed.md', '# Seeded\n\nfrom disk\n')
  await shows(app, 'seed.md', '# Seeded\n\nfrom disk\n')
  ok('undo from the window menu restores the file, and the page shows it')
  assert.equal(tool('undo', app.pid).status, 0)
  await until('told there is nothing to undo', () => app.err.includes('Nothing was undone: there is nothing to undo'))
  ok('a second undo says there is nothing to undo')

  // ---- an unsaved edit and an approved change to the same note ---------------------------------
  id = await bot.save('seed.md', 'the agent version\n')
  window = await dialog(app)
  let typing = true, mine
  const typist = (async () => {
    for (let i = 0; typing; i++) {
      await type(app, 'seed.md', mine = `my unsaved text ${i}\n`)
      await sleep(150) // well inside the autosave delay, so nothing is saved meanwhile
    }
  })()
  await sleep(100)
  await new Promise((done, failed) => {
    const p = spawn(helper, ['press', window.hwnd, 'approve'])
    p.on('close', code => code === 0 ? done() : failed(new Error('press')))
  })
  await onDisk(f, 'seed.md', 'the agent version\n')
  await sleep(300)
  typing = false
  await typist
  await until('the conflict panel', () => app.page.evaluate(() => document.body.textContent.includes('This file changed elsewhere')))
  await sleep(1000)
  assert.equal(read(f, 'seed.md'), 'the agent version\n')
  await shows(app, 'seed.md', mine)
  await click(app, '.dock button', 'Keep both')
  await onDisk(f, 'seed (my edits).md', mine)
  await shows(app, 'seed.md', 'the agent version\n')
  ok(`unsaved edit + approved agent change: both kept (seed.md, "seed (my edits).md" = ${JSON.stringify(mine)})`)

  // an agent that leaves takes its window with it
  const leaver = await agent(f, 'leaver')
  await leaver.save('seed.md', 'gone\n')
  await dialog(app)
  await leaver.close()
  await noDialog(app)
  assert.equal(read(f, 'seed.md'), 'the agent version\n')
  ok('an agent that disconnects has its window closed and nothing applied')

  // ---- a second copy ---------------------------------------------------------------------------
  const endpoint = readFileSync(join(f.state, 'mcp-endpoint'), 'utf8')
  const second = await start(f, { drive: false, page: false })
  assert.equal(await second.exit, 1, second.err)
  assert.match(second.err, /TOLD Notes: Notes can't start: another copy of this app is already running/)
  assert.equal(readFileSync(join(f.state, 'mcp-endpoint'), 'utf8'), endpoint)
  assert.equal((await bot.call('notes-read', { path: 'seed.md' })).value.body, 'the agent version\n')
  ok('a second copy says the app is already running and exits; the first is untouched')

  // ---- closing with things waiting -------------------------------------------------------------
  await click(app, '.item', 'Plan')
  await until('Plan.md open', () => area(app, 'Plan.md').count())
  await bot.save('seed.md', 'never approved\n')
  await bot.save('new.md', 'never approved\n')
  await dialog(app)
  await type(app, 'Plan.md', 'typed just before closing\n')
  await stop(app)
  assert.equal(read(f, 'Plan.md'), 'typed just before closing\n')
  assert.equal(read(f, 'seed.md'), 'the agent version\n')
  assert.equal(read(f, 'new.md'), null)
  assert.ok(!existsSync(join(f.state, 'mcp-endpoint')))
  await assert.rejects(bot.call('notes-read', { path: 'seed.md' }), /app closed the connection/)
  await bot.close()
  ok('closing with approvals waiting: nothing applied, the unsaved text is saved, clean exit')
  app = await start(f)
  await stop(app)
  ok('the next start takes the lock again')

  // ---- expiry ----------------------------------------------------------------------------------
  app = await start(f, { args: ['--expire-ms', '3000'] })
  bot = await agent(f)
  id = await bot.save('seed.md', 'too late\n')
  await dialog(app)
  const asked = Date.now()
  await noDialog(app)
  note(`the window closed by itself after ${((Date.now() - asked) / 1000).toFixed(1)} s`)
  assert.equal(await bot.state(id), 'expired')
  assert.equal(read(f, 'seed.md'), 'the agent version\n')
  ok('an approval that expires closes its window and changes nothing')
  await bot.close()
  await stop(app)

  // ---- the history window ------------------------------------------------------------------------
  f = folders('history')
  writeFileSync(file(f, 'ideas.md'), '# Ideas\n\n- one\n')
  writeFileSync(file(f, 'log.md'), '# Log\n')
  app = await start(f)
  await click(app, '.item', 'Ideas')
  let h = await openHistory(app)
  assert.equal(h.visible, false)
  assert.ok(h.shows(ID.empty) && !h.shows(ID.entries) && !h.shows(ID.undo))
  ok('history: the window menu opens it, empty')
  bot = await agent(f, 'claude')
  await approved(app, bot, 'ideas.md', '# Ideas\n\n- one\n- two\n')
  await approved(app, bot, 'plan.md', '# Plan\n')
  await approved(app, bot, 'log.md', '# Log\n\nwalked\n')
  h = await historyShows(app, 'three changes', h => h.rows === 3)
  assert.equal(h.sentence, 'claude: Changed ideas.md')
  ok('history: an open window follows approvals and keeps what was selected')
  key(app, ID.entries, 'up')
  key(app, ID.entries, 'up')
  h = await listed(app, 'Changed log.md')
  assert.equal(h.state, 'Can be undone')
  key(app, ID.entries, 'down')
  h = await listed(app, 'Created plan.md')
  assert.ok(h.undo)
  key(app, ID.undo, 'space')
  await onDisk(f, 'plan.md', null)
  assert.equal(read(f, 'log.md'), '# Log\n\nwalked\n')
  h = await historyShows(app, 'two changes', h => h.rows === 2)
  await until('the page dropped the note', async () => !(await titles(app)).includes('Plan'))
  ok('history: undoes the middle of three changes, and the page is told')

  writeFileSync(file(f, 'ideas.md'), 'edited by someone else\n')
  h = await listed(app, 'Changed ideas.md')
  // The list was made before the edit: the press is what finds out.
  if (h.undo) key(app, ID.undo, 'space')
  h = await historyShows(app, 'refused', h => !h.undo && h.state.includes('ideas.md changed since'))
  await sleep(300)
  assert.equal(read(f, 'ideas.md'), 'edited by someone else\n')
  assert.equal(h.rows, 2)
  note(`history window: "${h.sentence}" / "${h.state}" / notice "${h.notice}"`)
  ok('history: an undo of a changed file is refused, says which, and changes nothing')
  assert.equal(tool('dialogs', app.pid).out, '')
  const asking = await bot.save('log.md', 'while the history is open\n')
  press(await dialog(app), 'deny')
  await until('denied', async () => await bot.state(asking) === 'denied')
  assert.ok(history(app))
  ok('history: approvals open and answer while it is open')
  await bot.close()
  await stop(app)

  app = await start(f)
  assert.equal(history(app), null)
  h = await openHistory(app)
  h = await historyShows(app, 'two after a restart', h => h.rows === 2 && h.diff > 0)
  assert.equal(h.sentence, 'claude: Changed log.md')
  assert.ok(h.undo)
  ok('history: it is all there after a restart')
  key(app, ID.clear, 'space')
  h = await historyShows(app, 'asks first', h => h.shows(ID.forget))
  assert.equal(h.rows, 2)
  key(app, ID.forget, 'space')
  h = await historyShows(app, 'empty', h => h.rows === 0 && h.shows(ID.empty))
  assert.deepEqual(readdirSync(join(f.state, 'history')), [])
  key(app, ID.entries, 'escape')
  await until('closed', () => history(app) === null)
  ok('history: Clear history asks, then deletes the old contents from disk')
  assert.deepEqual(app.errors, [], 'page errors')
  await stop(app)

  // ---- a flood of reads ------------------------------------------------------------------------
  await floodOfReads()

  // ---- a damaged history file ------------------------------------------------------------------
  writeFileSync(join(f.state, 'history', '00000000000000000000-000000.pending'), 'not a history file')
  app = await start(f)
  assert.match(app.err, /TOLD Notes: These history files are damaged/)
  ok('a damaged history file is reported to the owner before the window opens')
  await stop(app)

  // ---- killed while applying -------------------------------------------------------------------
  f = folders('kill')
  const body = c => `${c.repeat(60)}\n`.repeat(30000) // 1.8 MB
  writeFileSync(file(f, 'big.md'), body('a'))
  let current = body('a')
  const seen = { during: 0, after: 0, missed: 0 }
  const delays = [0, 0, 0, 1, 2, 3, 5, 8, 12, 20, 30, 60]
  for (const [i, delay] of delays.entries()) {
    app = await start(f, { drive: false })
    const killer = await agent(f)
    const next = body('bcdefghijklm'[i])
    await killer.save('big.md', next)
    const window = await dialog(app)
    const result = tool('approve-kill', window.hwnd, app.pid, join(f.state, 'history'), delay).out
    seen[result]++
    await app.exit
    await killer.close()
    const left = read(f, 'big.md')
    assert.ok(left === current || left === next, `torn file after ${result}: ${left?.length} bytes`)
    app = await start(f, { drive: false })
    const after = read(f, 'big.md')
    if (result === 'during') assert.ok(after === current, 'an unfinished change is rolled back')
    assert.ok(after === current || after === next, 'whole after recovery')
    assert.ok(!readdirSync(join(f.state, 'history')).some(n => n.endsWith('.pending')), 'nothing left pending')
    assert.ok(!app.err.includes('TOLD'), app.err)
    current = after
    await stop(app)
  }
  assert.ok(seen.during > 0, `no kill landed while applying: ${JSON.stringify(seen)}`)
  ok(`killed ${delays.length} times around applying (${JSON.stringify(seen)}): always whole, lock free`)

  // ---- measurements ----------------------------------------------------------------------------
  f = folders('measure')
  for (let i = 0; i < 20; i++) writeFileSync(file(f, `note ${i}.md`), `# Note ${i}\n\nsome text\n`)
  const times = []
  for (let i = 0; i < 4; i++) {
    app = await start(f)
    const loaded = await app.page.evaluate(() => performance.timeOrigin + performance.getEntriesByType('navigation')[0].loadEventEnd)
    times.push(Math.round(loaded - app.started))
    await stop(app)
  }
  note(`start to page loaded, ms: first ${times[0]}, then ${times.slice(1).join(', ')}`)
  const idle = async label => {
    await sleep(5000)
    const a = JSON.parse(tool('usage', app.pid).out)
    await sleep(20000)
    const b = JSON.parse(tool('usage', app.pid).out)
    const percent = v => (v / 200).toFixed(3)
    note(`${label}: ${b.processes} processes, idle CPU of one core: all ${percent(b.cpu_ms - a.cpu_ms)}%, notes.exe ${percent(b.app_cpu_ms - a.app_cpu_ms)}%; ` +
      `memory MB: notes.exe ${b.app_working_mb} working / ${b.app_private_mb} private, with WebView2 ${b.working_mb} / ${b.private_mb}`)
    return percent(b.cpu_ms - a.cpu_ms)
  }
  app = await start(f, { drive: false })
  await idle('no agent')
  bot = await agent(f)
  await bot.call('notes-list')
  await idle('agent connected')
  const before = Date.now()
  for (let i = 0; i < 20; i++) await bot.call('notes-read', { path: 'note 1.md' })
  note(`agent read round trip: ${((Date.now() - before) / 20).toFixed(0)} ms`)
  await bot.close()
  await stop(app)
  note(`notes.exe: ${readFileSync(exe).length} bytes`)
  console.log(`checks: ${checks}, failures: 0`)
} finally {
  // Only processes started here; the job object takes their children.
  for (const c of running) c.kill()
}
process.exit(0)
