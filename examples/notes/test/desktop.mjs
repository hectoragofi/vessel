// The released app on a real screen: real windows, the real mouse and keyboard, screenshots.
//   node examples/notes/test/desktop.mjs <empty work folder> <folder with node_modules>
// It runs only on a GitHub-hosted runner (desktop.c refuses too). The second folder holds
// @modelcontextprotocol/sdk. Needs blood and clang on PATH, BLOOD_CC set and `blood pkg fetch` done.
import { spawn, spawnSync } from 'node:child_process'
import { existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs'
import { createRequire } from 'node:module'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'
import assert from 'node:assert/strict'

// Before anything else: this takes over the mouse and the keyboard.
const ci = process.env
if (!(ci.GITHUB_ACTIONS === 'true' && ci.CI === 'true' && ci.RUNNER_ENVIRONMENT === 'github-hosted' &&
  ci.GITHUB_RUN_ID && ci.RUNNER_TEMP && ci.RUNNER_NAME)) {
  console.error('desktop.mjs drives the real mouse and keyboard, and runs only on a GitHub-hosted runner')
  process.exit(3)
}

const here = dirname(fileURLToPath(import.meta.url))
const repo = resolve(here, '..', '..', '..')
const [workArg, modulesArg] = process.argv.slice(2)
if (!workArg || !modulesArg) { console.error('usage: desktop.mjs <work folder> <folder with node_modules>'); process.exit(2) }
const work = resolve(workArg)
const shots = join(work, 'screenshots')
const load = createRequire(join(resolve(modulesArg), 'x.js'))
const from = name => import(pathToFileURL(load.resolve(name)))
const { Client } = await from('@modelcontextprotocol/sdk/client/index.js')
const { StdioClientTransport } = await from('@modelcontextprotocol/sdk/client/stdio.js')

const sleep = ms => new Promise(r => setTimeout(r, ms))
let checks = 0
const failures = []
const ok = label => { checks++; console.log(`ok    ${label}`) }
const note = text => console.log(`      ${text}`)
const bad = label => { failures.push(label); console.log(`FAIL  ${label}`) }
const check = (label, pass, seen = '') => pass ? ok(label) : bad(`${label}${seen ? `: ${seen}` : ''}`)

function run(command, args, options = {}) {
  const r = spawnSync(command, args, { encoding: 'utf8', ...options })
  return { status: r.status, out: `${r.stdout ?? ''}${r.stderr ?? ''}${r.error ?? ''}` }
}
function must(command, args, options) {
  const r = run(command, args, options)
  assert.equal(r.status, 0, `${command} ${args.join(' ')}:\n${r.out}`)
  return r.out
}
async function until(what, probe, ms = 20000) {
  let last
  for (const end = Date.now() + ms; Date.now() < end; await sleep(100)) {
    try { const got = await probe(); if (got) return got } catch (e) { last = e }
  }
  throw new Error(`never: ${what}${last ? ` (${last.message})` : ''}`)
}

// ---- the helper ------------------------------------------------------------------------------
rmSync(work, { recursive: true, force: true })
mkdirSync(shots, { recursive: true })
const helper = join(work, 'desktop.exe')
must('clang', ['-std=c17', '-O2', '-Wall', '-Wextra', '-Werror', '-D_CRT_SECURE_NO_WARNINGS', '-DUNICODE',
  '-D_UNICODE', '-municode', join(here, 'desktop.c'), '-o', helper, '-luser32', '-lgdi32', '-ldwmapi',
  '-ladvapi32', '-lshell32', '-lole32', '-loleaut32', '-luuid', '-lwindowscodecs', '-luiautomationcore'])
const h = (...args) => {
  const r = spawnSync(helper, args.map(String), { encoding: 'utf8', timeout: 60000 })
  return { status: r.status, out: (r.stdout ?? '').replace(/\r/g, '').trim() }
}
const hmust = (...args) => {
  const r = h(...args)
  assert.equal(r.status, 0, `desktop ${args.join(' ')}: exit ${r.status} ${r.out}`)
  return r.out
}
/** The helper running while something else happens. */
const later = (...args) => new Promise(done => {
  const child = spawn(helper, args.map(String), { stdio: ['ignore', 'pipe', 'inherit'] })
  let out = ''
  child.stdout.on('data', d => { out += d })
  child.on('close', status => done({ status, out: out.replace(/\r/g, '').trim() }))
})
const table = out => out ? out.split('\n').map(line => line.split('\t')) : []
const windows = () => table(hmust('list')).map(([hwnd, pid, cls, title, l, t, r, b, dpi, front, topmost, cloaked, iconic]) => ({
  hwnd, pid: +pid, cls, title, l: +l, t: +t, r: +r, b: +b, dpi: +dpi, front: front === '1', topmost: topmost === '1',
  cloaked: cloaked === '1', iconic: iconic === '1',
}))
const controls = hwnd => Object.fromEntries(table(hmust('controls', hwnd)).map(([id, cls, visible, enabled, l, t, r, b, text]) =>
  [id, { cls, visible: visible === '1', enabled: enabled === '1', l: +l, t: +t, r: +r, b: +b, text: text ?? '' }]))
const tree = hwnd => table(hmust('uia', hwnd)).map(([depth, type, name, l, t, r, b, enabled, offscreen, focus, value]) => ({
  depth: +depth, type, name, l: +l, t: +t, r: +r, b: +b, enabled: enabled === '1', offscreen: offscreen === '1',
  focus: focus === '1', value: value ?? '',
}))
const click = (x, y) => hmust('click', Math.round(x), Math.round(y))
const middle = box => click((box.l + box.r) / 2, (box.t + box.b) / 2)
const key = (...names) => hmust('key', ...names)
const type = text => hmust('text', text)

let shotCount = 0
const shot = async (name, settle = 600) => {
  await sleep(settle)
  const file = join(shots, `${String(++shotCount).padStart(2, '0')}-${name}.png`)
  hmust('shot', file)
  note(`screenshot ${file.slice(shots.length + 1)}`)
}
const screen = () => {
  const m = hmust('info').match(/screen=(\d+)x(\d+) work=(-?\d+),(-?\d+),(\d+),(\d+) dpi=(\d+)/).slice(1).map(Number)
  return { w: m[0], h: m[1], work: { l: m[2], t: m[3], r: m[4], b: m[5] }, dpi: m[6] }
}

// ---- the app ---------------------------------------------------------------------------------
const started = new Set()
const alive = pid => { try { process.kill(pid, 0); return true } catch { return false } }
const kill = pid => { if (alive(pid)) spawnSync('taskkill', ['/F', '/T', '/PID', String(pid)]) }
const open = (program, args = []) => {
  const pid = Number(hmust('open', program, ...args))
  started.add(pid)
  return pid
}
const windowOf = (pid, cls, ms) => until(`a ${cls} window of ${pid}`, () => windows().find(w => w.pid === pid && w.cls === cls), ms)
const gone = pid => until(`process ${pid} ends`, () => !alive(pid))
const consoles = () => windows().filter(w => /^(ConsoleWindowClass|CASCADIA_HOSTING_WINDOW_CLASS)$/.test(w.cls))
/** An element of a window as a screen reader sees it; `match` is a name or a test. */
const element = (hwnd, match, ms) => until(`the element ${match}`, () => tree(hwnd).find(e =>
  typeof match === 'function' ? match(e) : e.name === match), ms)
const insideScreen = w => { const s = screen().work; return w.l >= s.l - 1 && w.t >= s.t - 1 && w.r <= s.r + 1 && w.b <= s.b + 1 }

function folders(label) {
  const base = join(work, 'run', label)
  rmSync(base, { recursive: true, force: true })
  const f = { data: join(base, 'Vessel Notes'), state: join(base, 'state') }
  mkdirSync(f.data, { recursive: true })
  const long = Array.from({ length: 60 }, (_, i) => `${i + 1}. Agenda point number ${i + 1}`).join('\n')
  writeFileSync(join(f.data, 'Trip to Lisbon.md'), '# Trip to Lisbon\n\nFly out Friday at 09:40.\nHotel near Alfama.\nBring the camera.\n')
  writeFileSync(join(f.data, 'Groceries.md'), '# Groceries\n\ncoffee\noat milk\nlemons\n')
  writeFileSync(join(f.data, 'Meeting.md'), `# Meeting\n\n${long}\n`)
  return f
}
const read = (f, name) => existsSync(join(f.data, name)) ? readFileSync(join(f.data, name), 'utf8') : null
const onDisk = (f, name, value) => until(`${name} on disk is ${JSON.stringify(value)?.slice(0, 60)}`, () => read(f, name) === value)

let exe
/** Starts notes.exe as a double-click does, and waits for the page. */
async function launch(f, label, { watch = false } = {}) {
  const before = consoles().map(w => w.hwnd)
  let frames
  if (watch) {
    const folder = join(shots, `starting-${label}`)
    mkdirSync(folder, { recursive: true })
    frames = later('frames', 'VesselWindow', folder, 2500)
    await sleep(300)
  }
  const pid = open(exe, ['--data', f.data, '--state', f.state])
  const seen = frames && await frames
  const window = await windowOf(pid, 'VesselWindow')
  await element(window.hwnd, 'New note', 40000)
  return { pid, hwnd: window.hwnd, window, frames: seen && table(seen.out).map(([ms, white]) => ({ ms: +ms, white: +white })), before }
}
const current = app => windows().find(w => w.hwnd === app.hwnd)
/** The real close button of the title bar. */
async function closeWindow(hwnd) {
  const [, , x, y] = hmust('caption', hwnd).split('\t').map(Number)
  click(x, y)
}
async function quit(app) {
  await closeWindow(app.hwnd)
  await gone(app.pid)
}
async function pick(app, title) {
  middle(await element(app.hwnd, e => e.name.startsWith(title) && /button/i.test(e.type)))
  await element(app.hwnd, `Text of ${title}.md`)
}
const editor = (app, name) => element(app.hwnd, `Text of ${name}`)
const shows = (app, name, value) => until(`the page shows ${JSON.stringify(value).slice(0, 60)}`, () =>
  // What a screen reader is given; line ends differ between versions of the browser.
  tree(app.hwnd).some(e => e.name === `Text of ${name}` && e.value.replace(/\s+/g, ' ').trim() === value.replace(/\s+/g, ' ').trim()))

// ---- the agent -------------------------------------------------------------------------------
async function agent(f) {
  const client = new Client({ name: 'claude', version: '1' })
  await client.connect(new StdioClientTransport({ command: exe, args: ['--mcp', '--data', f.data, '--state', f.state], env: process.env, stderr: 'pipe' }))
  const call = async (name, args = {}) => {
    const r = await client.callTool({ name, arguments: args })
    let value
    try { value = JSON.parse(r.content[0].text) } catch { value = r.content[0].text }
    return value
  }
  const propose = async (tool, args) => {
    const r = await call(tool, args)
    assert.equal(r.status, 'needs_approval', JSON.stringify(r))
    return r.approval_id
  }
  const save = async (path, body) => {
    const before = await call('notes-read', { path })
    return propose('notes-save', { path, body, base_hash: before.hash ?? null })
  }
  const remove = async path => propose('notes-delete', { path, base_hash: (await call('notes-read', { path })).hash })
  const state = id => call('vessel_status', { id }).then(r => r.status)
  return { client, call, save, remove, state, close: () => client.close() }
}
const approval = () => until('the approval window', () => windows().find(w => w.cls === 'VesselApproval'))
const noApproval = () => until('the approval window is gone', () => !windows().some(w => w.cls === 'VesselApproval'))
const answered = async (bot, id, want) => until(`${id} is ${want}`, async () => await bot.state(id) === want)
/** Waits out the 700 ms, then clicks Deny or Approve with the mouse. */
async function answer(yes) {
  const window = await approval()
  await until('Approve is ready', () => controls(window.hwnd)['101']?.enabled)
  middle(controls(window.hwnd)[yes ? '101' : '100'])
  await noApproval()
}
/** Proposes a change while the mouse is already waiting to click Approve. */
async function proposeAndPounce(bot, label, propose) {
  const pounce = later('early', 101, 20000)
  await sleep(200)
  const id = await propose()
  const [, clicked, open] = (await pounce).out.split('\t')
  await sleep(300)
  check(`${label}: a click on Approve ${clicked} ms after the window showed does nothing`,
    +clicked < 700 && open === '1' && await bot.state(id) === 'pending', `clicked after ${clicked} ms, open ${open}, ${await bot.state(id)}`)
  return id
}
function inFront(label) {
  const all = windows()
  const window = all.find(w => w.cls === 'VesselApproval')
  const app = all.findIndex(w => w.cls === 'VesselWindow')
  check(`${label}: the approval window is in front`, window.front && window.topmost && (app < 0 || all.indexOf(window) < app),
    `foreground ${window.front}, topmost ${window.topmost}`)
  check(`${label}: it is wholly on the screen`, insideScreen(window), JSON.stringify(window))
  const parts = controls(window.hwnd)
  for (const id of ['100', '101', '102', '103', '104']) {
    const c = parts[id]
    assert.ok(c.visible && c.l >= window.l && c.t >= window.t && c.r <= window.r + 4 && c.b <= window.b + 4, `control ${id} is inside the window`)
  }
  note(`window ${window.r - window.l}x${window.b - window.t} at ${window.dpi} dpi: "${parts['103'].text}" [${parts['101'].text}]`)
  return window
}
function reader(label, window) {
  const nodes = tree(window.hwnd)
  writeFileSync(join(shots, `screen-reader-${label}.txt`),
    nodes.map(e => `${'  '.repeat(e.depth)}${e.type}: ${e.name}${e.enabled ? '' : ' (unavailable)'}${e.focus ? ' (focus)' : ''}`).join('\n'))
  return nodes
}

async function section(name, work) {
  console.log(`---- ${name}`)
  try {
    await work()
  } catch (e) {
    bad(`${name}: ${e.message}`)
    try {
      await shot(`failed-${name.replace(/\W+/g, '-')}`, 0)
      writeFileSync(join(shots, `failed-${name.replace(/\W+/g, '-')}.txt`), `${e.stack}\n\n${hmust('list')}\n`)
    } catch (again) { note(`no screenshot: ${again.message}`) }
  } finally {
    // Only processes started here.
    for (const pid of started) kill(pid)
    started.clear()
    await sleep(500)
  }
}

// ---- the history window ----------------------------------------------------------------------
const historyWindow = () => windows().find(w => w.cls === 'VesselHistory')
const historyGone = () => until('the history window is gone', () => !historyWindow())
/** Right-clicks the title bar and picks "Agent changes". */
async function openHistory(app) {
  const [x, y] = hmust('caption', app.hwnd).split('\t').map(Number)
  hmust('click', x, y, 'right')
  const item = await until('the menu item', () => { const r = h('menu', 'Agent changes'); return r.status === 0 && r.out })
  click(...item.split('\t').map(Number))
  return until('the history window', historyWindow)
}
/** A row of the list of changes, by words a screen reader hears. */
const row = (window, words, ms) => element(window.hwnd, e => /item/i.test(e.type) && e.name.includes(words), ms)
const spoken = (window, words) => element(window.hwnd, e => e.name.includes(words))
const part = (window, id) => controls(window.hwnd)[id]
/** Nothing of the window hangs over its edge. */
function whole(label, window) {
  const out = Object.entries(controls(window.hwnd)).filter(([, c]) => c.visible &&
    (c.l < window.l || c.t < window.t || c.r > window.r + 4 || c.b > window.b + 4))
  check(`${label}: the history window is wholly on the screen with everything inside it`,
    insideScreen(window) && out.length === 0, JSON.stringify({ window, out }))
}
/** An agent's three changes, approved with the mouse: an edit, then a new note, then a delete. */
async function threeChanges(f, bot) {
  const changes = [
    () => bot.save('Trip to Lisbon.md', '# Trip to Lisbon\n\nFly out Friday at 07:15.\nHotel near Alfama.\nBring the camera.\n'),
    () => bot.save('Ideas.md', '# Ideas\n\nA tiny bakery that only sells one thing a day.\n'),
    () => bot.remove('Groceries.md'),
  ]
  for (const change of changes) {
    const id = await change()
    await answer(true)
    await answered(bot, id, 'applied')
  }
}

// ---- the desktop -----------------------------------------------------------------------------
note(hmust('info'))
hmust('theme', 'light')
hmust('tidy')
await sleep(1000)
await shot('desktop-before')

const cli = join(repo, 'bin/vessel.exe')
must('blood', ['build', 'vessel_cli.main', '-o', cli], { cwd: repo })
must(cli, ['build', join(repo, 'examples/notes')])
exe = join(repo, 'examples/notes/dist/notes.exe')
const pe = readFileSync(exe)
check('notes.exe is a window program, not a console one', pe.readUInt16LE(pe.readUInt32LE(0x3c) + 92) === 2)

// ---- first start, the page, an agent ---------------------------------------------------------
await section('first start and the page', async () => {
  const f = folders('page')
  const app = await launch(f, 'light', { watch: true })
  check('double-click: no console window', consoles().every(w => app.before.includes(w.hwnd)) && hmust('console', app.pid) === 'none')
  const w = current(app)
  check('the app window opens in front and wholly on the screen', w.front && insideScreen(w), JSON.stringify(w))
  await shot('first-start', 1500)
  writeFileSync(join(shots, 'screen-reader-page.txt'), tree(app.hwnd).map(e => `${'  '.repeat(e.depth)}${e.type}: ${e.name}`).join('\n'))

  middle(await element(app.hwnd, 'New note'))
  await element(app.hwnd, 'Note name')
  type('Packing list')
  await shot('naming-a-note')
  key('enter')
  await onDisk(f, 'Packing list.md', '# Packing list\n\n')
  await editor(app, 'Packing list.md')
  await sleep(500)
  type('Passport\nCharger\nThe blue jacket')
  key('s', 'ctrl')
  await onDisk(f, 'Packing list.md', '# Packing list\n\nPassport\nCharger\nThe blue jacket')
  ok('a note is made, typed and saved with the real mouse and keyboard')
  await shot('typed-and-saved')

  await pick(app, 'Trip to Lisbon')
  const bot = await agent(f)
  const trip = read(f, 'Trip to Lisbon.md')
  const better = '# Trip to Lisbon\n\nFly out Friday at 07:15.\nHotel near Alfama.\nBring the camera.\nBook the tram tour.\n'

  let id = await proposeAndPounce(bot, 'edit', () => bot.save('Trip to Lisbon.md', better))
  const window = inFront('edit')
  await shot('approve-edit')
  const nodes = reader('edit', window)
  const parts = controls(window.hwnd)
  const names = nodes.map(e => e.name)
  check('screen reader: the window, its sentence and its note have their names', nodes[0].name === 'Approval needed' &&
    names.includes(parts['103'].text) && names.includes(parts['104'].text), JSON.stringify(names.slice(0, 8)))
  check('screen reader: Deny and the action are buttons', ['Deny', 'Change note'].every(n => nodes.some(e => e.name === n && /button/i.test(e.type))))
  for (const wanted of ['Trip to Lisbon.md', 'Removed, line 3: Fly out Friday at 09:40.', 'Added, line 3: Fly out Friday at 07:15.',
    'Added, line 6: Book the tram tour.', 'Caller: claude', 'Command: notes.save']) {
    check(`screen reader: hears "${wanted}"`, names.some(n => n.includes(wanted)))
  }
  await answer(false)
  await answered(bot, id, 'denied')
  check('a mouse click on Deny changes nothing', read(f, 'Trip to Lisbon.md') === trip)
  await shows(app, 'Trip to Lisbon.md', trip)

  id = await bot.save('Trip to Lisbon.md', better)
  await answer(true)
  await answered(bot, id, 'applied')
  await onDisk(f, 'Trip to Lisbon.md', better)
  await shows(app, 'Trip to Lisbon.md', better)
  ok('a mouse click on Approve changes the file, and the page shows it')
  await shot('edit-applied')

  id = await proposeAndPounce(bot, 'create', () => bot.save('Ideas.md', '# Ideas\n\nA tiny bakery that only sells one thing a day.\n'))
  inFront('create')
  await shot('approve-create')
  await answer(false)
  check('a denied create makes no file', read(f, 'Ideas.md') === null)
  id = await bot.save('Ideas.md', '# Ideas\n\nA tiny bakery that only sells one thing a day.\n')
  await answer(true)
  await answered(bot, id, 'applied')
  await element(app.hwnd, e => e.name.startsWith('Ideas') && /button/i.test(e.type))
  check('an approved create makes the file, and the page lists it', read(f, 'Ideas.md') !== null)

  id = await proposeAndPounce(bot, 'delete', () => bot.remove('Groceries.md'))
  const doomed = inFront('delete')
  await shot('approve-delete')
  reader('delete', doomed)
  await answer(false)
  check('a denied delete keeps the file', read(f, 'Groceries.md') !== null)
  id = await bot.remove('Groceries.md')
  await answer(true)
  await answered(bot, id, 'applied')
  await onDisk(f, 'Groceries.md', null)
  await until('the page drops it', () => !tree(app.hwnd).some(e => e.name.startsWith('Groceries') && /button/i.test(e.type)))
  ok('an approved delete removes the file, and the page drops it')
  await shot('after-delete')

  // ---- the keyboard ------------------------------------------------------------------------------
  const ask = async () => {
    const id = await bot.save('Trip to Lisbon.md', `# Trip to Lisbon\n\nAsked at ${Date.now()}.\n`)
    const window = await approval()
    await until('Approve is ready', () => controls(window.hwnd)['101']?.enabled)
    return { id, window }
  }
  const focused = () => hmust('focus').split('\t')[1]
  let a = await ask()
  check('keyboard: the focus starts on Deny', focused() === '100', focused())
  key('tab')
  check('keyboard: Tab moves to Approve', focused() === '101', focused())
  await shot('keyboard-focus-on-approve', 300)
  key('tab')
  check('keyboard: Tab again moves to the list of changes', focused() === '102', focused())
  await shot('keyboard-focus-on-list', 300)
  key('tab', 'shift')
  check('keyboard: Shift+Tab goes back', focused() === '101', focused())
  key('enter')
  await noApproval()
  check('keyboard: Enter denies, even with the focus on Approve', await bot.state(a.id) === 'denied', await bot.state(a.id))

  a = await ask()
  key('escape')
  await noApproval()
  check('keyboard: Escape denies', await bot.state(a.id) === 'denied', await bot.state(a.id))

  a = await ask()
  key('space')
  await noApproval()
  check('keyboard: Space on the first focus denies', await bot.state(a.id) === 'denied', await bot.state(a.id))

  a = await ask()
  key('tab')
  key('space')
  await noApproval()
  await answered(bot, a.id, 'applied')
  ok('keyboard: Tab then Space approves')

  // ---- size --------------------------------------------------------------------------------------
  const meeting = read(f, 'Meeting.md')
  id = await bot.save('Meeting.md', meeting.replace('number 3\n', 'number 3 (moved to Monday)\n').replace('number 50\n', 'number 50 (dropped)\n'))
  let big = await approval()
  await shot('approve-long')
  const corner = w => hmust('grip', w.hwnd).split('\t').map(Number)
  hmust('drag', ...corner(big), big.l + 100, big.t + 100)
  big = await approval()
  const dpi = big.dpi / 96
  const outer = () => { const c = controls(big.hwnd); return { w: big.r - big.l, h: big.b - big.t, c } }
  let size = outer()
  check('resize: it stops at the smallest size', Math.abs(size.w - 600 * dpi) <= 20 && Math.abs(size.h - 400 * dpi) <= 20, `${size.w}x${size.h}`)
  check('resize: at the smallest size the buttons and list are still inside', ['100', '101', '102', '103'].every(i =>
    size.c[i].l >= big.l && size.c[i].r <= big.r + 4 && size.c[i].t >= big.t && size.c[i].b <= big.b + 4))
  await shot('approve-smallest')
  if (size.c['105']?.visible) {
    middle(size.c['105'])
    await shot('approve-smallest-scrolled')
  }
  hmust('drag', ...corner(big), Math.min(big.l + 1300 * dpi, screen().work.r - 20), Math.min(big.t + 900 * dpi, screen().work.b - 20))
  big = await approval()
  size = outer()
  check('resize: it grows when dragged', size.w > 1000 * dpi, `${size.w}x${size.h}`)
  await shot('approve-large')
  await closeWindow(big.hwnd)
  await noApproval()
  check('closing the approval window with its X denies', await bot.state(id) === 'denied', await bot.state(id))

  // ---- the title bar menu ------------------------------------------------------------------------
  await pick(app, 'Trip to Lisbon')
  const before = read(f, 'Trip to Lisbon.md')
  id = await bot.save('Trip to Lisbon.md', '# Trip to Lisbon\n\nCancelled.\n')
  await answer(true)
  await answered(bot, id, 'applied')
  await shows(app, 'Trip to Lisbon.md', '# Trip to Lisbon\n\nCancelled.\n')
  const [x, y] = hmust('caption', app.hwnd).split('\t').map(Number)
  hmust('click', x, y, 'right')
  const item = await until('the menu item', () => { const r = h('menu', 'Undo last agent change'); return r.status === 0 && r.out })
  await shot('title-bar-menu')
  click(...item.split('\t').map(Number))
  await onDisk(f, 'Trip to Lisbon.md', before)
  await shows(app, 'Trip to Lisbon.md', before)
  ok('"Undo last agent change" from a real right-click puts the file back, and the page shows it')
  await shot('after-undo')

  // ---- an agent asks while the owner works in another program ------------------------------------
  const other = open(join(process.env.SystemRoot, 'System32', 'notepad.exe'))
  const pad = await until('Notepad', () => windows().find(w => /notepad/i.test(w.cls)), 30000)
  started.add(pad.pid)
  await sleep(1000)
  click((pad.l + pad.r) / 2, (pad.t + pad.b) / 2)
  type('writing something else')
  id = await bot.remove('Trip to Lisbon.md')
  const over = await approval()
  await sleep(1000)
  const all = windows()
  const at = cls => all.findIndex(w => cls.test(w.cls))
  check('from the background: the approval window is above the other program', all[at(/^VesselApproval$/)].topmost && at(/^VesselApproval$/) < at(/notepad/i))
  note(`from the background: it ${all[at(/^VesselApproval$/)].front ? 'takes' : 'does not take'} the keyboard`)
  await shot('approve-over-another-program')
  type(' and on\n')
  await sleep(500)
  check('from the background: typing on in the other program approves nothing', await bot.state(id) !== 'applied' && read(f, 'Trip to Lisbon.md') !== null,
    await bot.state(id))
  if (await bot.state(id) === 'pending') await answer(false)
  kill(pad.pid)
  kill(other)

  // ---- closing with unsaved text, and a second copy ----------------------------------------------
  const second = open(exe, ['--data', f.data, '--state', f.state])
  const told = await windowOf(second, '#32770')
  await sleep(500)
  check('a second copy says so in a window in front', windows().find(w => w.hwnd === told.hwnd).front && insideScreen(told))
  await shot('second-copy')
  reader('second-copy', told)
  key('enter')
  await gone(second)
  check('and ends, leaving the first running', alive(app.pid))

  await bot.close()
  await pick(app, 'Packing list')
  middle(await editor(app, 'Packing list.md'))
  key('end', 'ctrl')
  type(' last words')
  await closeWindow(app.hwnd) // at once, well inside the autosave delay
  await gone(app.pid)
  check('closing with unsaved text saves it', read(f, 'Packing list.md').endsWith(' last words'), read(f, 'Packing list.md'))
})

await section('the history window', async () => {
  const f = folders('history')
  const app = await launch(f, 'history')
  let window = await openHistory(app)
  await spoken(window, 'No agent changes')
  check('history: it opens in front', window.front && !window.topmost, `foreground ${window.front}, topmost ${window.topmost}`)
  whole('history, empty', window)
  await shot('history-empty')
  key('escape')
  await historyGone()
  ok('history: Escape closes it when it is empty')

  const bot = await agent(f)
  await threeChanges(f, bot)
  window = await openHistory(app)
  await row(window, 'Deleted Groceries.md')
  await row(window, 'Created Ideas.md')
  await row(window, 'Changed \u201cTrip to Lisbon.md')
  await spoken(window, 'Removed, line 3: coffee')
  window = historyWindow()
  whole('history', window)
  await shot('history-three-changes')
  const nodes = reader('history', window)
  check('screen reader: the history window and its buttons have their names', nodes[0].name === 'Agent changes' &&
    ['Undo this change', 'Clear history\u2026'].every(n => nodes.some(e => e.name === n && /button/i.test(e.type))),
    JSON.stringify(nodes.map(e => e.name).slice(0, 12)))

  const named = (type, name) => nodes.some(e => type.test(e.type) && e.name === name)
  check('screen reader: the two lists have names and the sentence is text', named(/^list$/i, 'Agent changes') &&
    named(/^list$/i, 'What changed') && named(/^text$/i, 'claude: Deleted Groceries.md'), JSON.stringify(nodes.map(e => `${e.type}: ${e.name}`).slice(0, 16)))

  const focused = () => hmust('focus').split('\t')[1]
  check('history, keyboard: the focus starts on the list of changes', focused() === '200', focused())
  await shot('history-focus-on-list', 300)
  key('down')
  await spoken(window, 'Added, line 3: A tiny bakery')
  key('tab')
  check('history, keyboard: Tab moves to what changed', focused() === '203', focused())
  await shot('history-focus-on-diff', 300)
  key('tab')
  check('history, keyboard: Tab again moves to Undo', focused() === '204', focused())
  await shot('history-focus-on-undo', 300)
  key('enter')
  await onDisk(f, 'Ideas.md', null)
  await until('the page drops it', () => !tree(app.hwnd).some(e => e.name.startsWith('Ideas') && /button/i.test(e.type)))
  await until('two rows', () => !tree(historyWindow().hwnd).some(e => e.name.includes('Created Ideas.md')))
  ok('history: Enter on Undo takes back the change in the middle, and the page is told')
  check('history, keyboard: the focus is not lost after an undo', ['200', '203', '204'].includes(focused()), focused())
  await shot('history-after-undo')

  // another program edits the note after the list was drawn
  middle(await row(historyWindow(), 'Changed \u201cTrip to Lisbon.md'))
  await spoken(window, 'Added, line 3: Fly out Friday at 07:15.')
  await until('Undo is ready', () => part(window, '204')?.enabled)
  writeFileSync(join(f.data, 'Trip to Lisbon.md'), 'edited by someone else\n')
  middle(part(window, '204'))
  await until('the refusal is shown', () => part(window, '206')?.visible && part(window, '206').text.includes('Trip to Lisbon.md'))
  await sleep(500)
  check('history: an undo of a changed file is refused and changes nothing', read(f, 'Trip to Lisbon.md') === 'edited by someone else\n' &&
    !part(window, '204').enabled, read(f, 'Trip to Lisbon.md'))
  note(`refusal: "${part(window, '206').text}"`)
  check('history: the keyboard is not lost when Undo is greyed out', focused() === '200', focused())
  whole('history, refused', historyWindow())
  await shot('history-refused')

  middle(part(window, '205'))
  await until('the question', () => part(window, '209')?.visible)
  check('history: Clear history asks first, with the focus on Keep', focused() === '208', focused())
  whole('history, question', historyWindow())
  await shot('history-clear-question')
  key('escape')
  await until('the question is gone', () => !part(window, '209').visible)
  check('history: Escape leaves the question and keeps the window', !!historyWindow())

  hmust('drag', ...hmust('grip', window.hwnd).split('\t').map(Number), window.l + 100, window.t + 100)
  await sleep(500)
  window = historyWindow()
  const scale = window.dpi / 96
  check('history: it stops at the smallest size', Math.abs(window.r - window.l - 760 * scale) <= 20 && Math.abs(window.b - window.t - 460 * scale) <= 20,
    `${window.r - window.l}x${window.b - window.t}`)
  whole('history, smallest', window)
  await shot('history-smallest')

  // an approval opens in front of it and answers as usual
  const id = await bot.remove('Meeting.md')
  await approval()
  inFront('with the history open')
  await shot('history-behind-an-approval')
  await answer(false)
  await answered(bot, id, 'denied')

  window = historyWindow()
  middle(part(window, '205'))
  await until('the question', () => part(window, '209')?.visible)
  middle(part(window, '209'))
  await spoken(window, 'No agent changes')
  await shot('history-cleared')
  await closeWindow(window.hwnd)
  await historyGone()
  ok('history: Delete history empties it, and the X closes it')
  check('history: the app keeps running', alive(app.pid))
  await bot.close()
  await quit(app)
})

// ---- other looks -----------------------------------------------------------------------------
/** The main window, an edit and a delete, under whatever Windows is set to now. */
async function look(label, { watch = false, menu = false, message = false, reading = false } = {}) {
  const f = folders(label)
  const app = await launch(f, label, { watch })
  const w = current(app)
  note(`app window ${w.r - w.l}x${w.b - w.t} at ${w.dpi} dpi`)
  check(`${label}: the app window is wholly on the screen`, insideScreen(w), JSON.stringify(w))
  await pick(app, 'Trip to Lisbon')
  await shot(`${label}-app`, 1500)
  if (menu) {
    const [x, y] = hmust('caption', app.hwnd).split('\t').map(Number)
    hmust('click', x, y, 'right')
    await until('the menu', () => h('menu', 'Undo last agent change').status === 0)
    await shot(`${label}-menu`)
    key('escape')
  }
  const bot = await agent(f)
  let id = await bot.save('Trip to Lisbon.md', '# Trip to Lisbon\n\nFly out Friday at 07:15.\nHotel near Alfama.\nBring the camera.\n')
  await approval()
  await sleep(1200)
  const window = inFront(label)
  await shot(`${label}-approve-edit`)
  if (reading) reader(label, window)
  key('tab')
  await shot(`${label}-approve-focus`, 300)
  key('escape')
  await noApproval()
  id = await bot.remove('Groceries.md')
  await approval()
  await shot(`${label}-approve-delete`, 1200)
  const open1 = await approval()
  hmust('drag', ...hmust('grip', open1.hwnd).split('\t').map(Number), open1.l + 50, open1.t + 50)
  const small = await approval()
  check(`${label}: it stops at the smallest size`, Math.abs(small.r - small.l - 6 * small.dpi / 96 * 100) <= 24,
    `${small.r - small.l}x${small.b - small.t} at ${small.dpi} dpi`)
  await shot(`${label}-approve-smallest`)
  key('escape')
  await noApproval()
  await historyLook(label, app, f, bot)
  await bot.close()
  if (message) {
    const second = open(exe, ['--data', f.data, '--state', f.state])
    await windowOf(second, '#32770')
    await shot(`${label}-second-copy`)
    key('enter')
    await gone(second)
  }
  await quit(app)
  return app
}

/** The history window with one change of each state, as it looks now. */
async function historyLook(label, app, f, bot) {
  await threeChanges(f, bot)
  writeFileSync(join(f.data, 'Ideas.md'), 'edited by someone else\n')
  const folder = join(shots, `opening-history-${label}`)
  mkdirSync(folder, { recursive: true })
  const frames = later('frames', 'VesselHistory', folder, 1500)
  await sleep(300)
  await openHistory(app)
  const white = table((await frames).out).map(([, percent]) => +percent)
  if (label.includes('dark')) {
    check(`${label}: no white flash while the history window opens`, white.length > 0 && Math.max(...white) < 50, `${Math.max(...white)}% white in one frame`)
  }
  let window = historyWindow()
  await spoken(window, 'Removed, line 3: coffee')
  whole(label, window)
  await shot(`${label}-history`)
  key('down')
  await spoken(window, 'Added, line 3: A tiny bakery')
  await shot(`${label}-history-cannot-undo`)
  key('down')
  await spoken(window, 'Added, line 3: Fly out Friday at 07:15.')
  key('tab')
  key('tab')
  await shot(`${label}-history-focus`, 300)
  hmust('drag', ...hmust('grip', window.hwnd).split('\t').map(Number), window.l + 50, window.t + 50)
  await sleep(500)
  window = historyWindow()
  whole(`${label}, smallest`, window)
  await shot(`${label}-history-smallest`)
  key('escape')
  await historyGone()
}

await section('dark mode', async () => {
  hmust('theme', 'dark')
  await sleep(2000)
  const app = await look('dark', { watch: true, menu: true, message: true })
  const worst = Math.max(0, ...app.frames.map(f => f.white))
  check('dark mode: no white flash while the window starts', worst < 50, `${worst}% white in one frame`)
})
hmust('theme', 'light')

await section('150 percent', async () => {
  const before = screen().dpi
  const set = h('scale', 2)
  await sleep(4000)
  const f = folders('probe')
  const app = await launch(f, 'probe')
  const dpi = current(app).dpi
  await quit(app)
  if (set.status !== 0 || dpi !== 144) {
    note(`150 %: not possible here (set ${set.status}, ${before} dpi before, ${dpi} after)`)
    return
  }
  ok('150 %: the app is told 144 dpi')
  await look('scale150')
  hmust('theme', 'dark')
  await sleep(2000)
  await look('scale150-dark')
})
h('scale', 0)
hmust('theme', 'light')
await sleep(3000)

await section('high contrast', async () => {
  const set = h('contrast', 'on')
  await sleep(8000)
  if (set.status !== 0) { note('high contrast: it can not be switched on here'); return }
  hmust('tidy')
  await look('contrast', { reading: false })
})
h('contrast', 'off')
await sleep(5000)

// ---- an app from `vessel new` ----------------------------------------------------------------
await section('vessel new', async () => {
  const parent = join(work, 'projects')
  mkdirSync(parent, { recursive: true })
  // As on a PC that only ever ran the released tool: Blood's fetched packages are gone.
  rmSync(join(process.env.LOCALAPPDATA, 'blood', 'pkgs'), { recursive: true, force: true })
  must(cli, ['new', 'my-list'], { cwd: parent })
  const root = join(parent, 'my-list')
  const built = run(cli, ['build'], { cwd: root })
  check('vessel new then build works without blood pkg fetch', built.status === 0, built.out.slice(-600))
  for (const args of [['check'], ['test', 'commands']]) {
    const r = run('blood', args, { cwd: root })
    check(`blood ${args.join(' ')} in the new app works without blood pkg fetch`, r.status === 0, r.out.slice(-600))
  }
  const use = async (app, label) => {
    const w = await windowOf(app, 'VesselWindow', 180000)
    middle(await element(w.hwnd, 'New item', 90000))
    type('Water the plants')
    key('enter')
    await element(w.hwnd, e => e.name.includes('Water the plants'))
    await shot(label, 1000)
    return w
  }
  const local = join(work, 'local app data')
  mkdirSync(local, { recursive: true })
  const released = join(root, 'dist/my-list.exe')
  const data = join(parent, 'data'), state = join(parent, 'state')
  let pid = open(released, ['--data', data, '--state', state])
  let w = await use(pid, 'new-app-built')
  check('the new app opens in front', windows().find(x => x.hwnd === w.hwnd).front)
  await closeWindow(w.hwnd)
  await gone(pid)

  const dev = spawn(cli, ['dev'], { cwd: root, env: process.env, stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true })
  started.add(dev.pid)
  let out = ''
  dev.stdout.on('data', d => { out += d })
  dev.stderr.on('data', d => { out += d })
  const done = new Promise(r => dev.on('close', r))
  pid = await until(`vessel dev starts the app:\n${out}`, () => Number(out.match(/app started \(pid (\d+)\)/)?.[1]), 300000)
  started.add(pid)
  w = await use(pid, 'new-app-dev')
  await closeWindow(w.hwnd)
  const code = await Promise.race([done, sleep(30000).then(() => 'still running')])
  check('closing the window ends vessel dev', code === 0, `${code}\n${out.slice(-600)}`)
})

console.log(`checks: ${checks}, failures: ${failures.length}`)
for (const f of failures) console.log(`  ${f.split('\n')[0]}`)
process.exit(failures.length ? 1 : 0)
