// `vessel new`, `build`, `dev` and `doctor` end to end, on an app made outside the repository, with
// windows that are never shown.
//   node cli/tests/app.mjs <empty work folder outside the repo> <folder with node_modules>
// The second folder holds @modelcontextprotocol/sdk. Needs the tools `vessel doctor` checks, and
// `pnpm install` done in examples/notes/web (for playwright-core). Every process of the app runs
// under the watchdog of examples/notes/test/helper.c. Nothing here touches the real Documents or
// AppData folders: the app is given temporary ones.
import { spawn, spawnSync } from 'node:child_process'
import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs'
import { createServer as tcp } from 'node:net'
import { createServer as http } from 'node:http'
import { createRequire } from 'node:module'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'
import assert from 'node:assert/strict'
import { allowDebugPort } from '../../examples/notes/test/debug-port.mjs'

const here = dirname(fileURLToPath(import.meta.url))
const repo = resolve(here, '..', '..')
const [workArg, modulesArg] = process.argv.slice(2)
if (!workArg || !modulesArg) { console.error('usage: app.mjs <work folder> <folder with node_modules>'); process.exit(2) }
const work = resolve(workArg)
assert.ok(!work.toLowerCase().startsWith(repo.toLowerCase()), 'the work folder must be outside the repo')
const { chromium } = createRequire(join(repo, 'examples/notes/web/package.json'))('playwright-core')
const load = createRequire(join(resolve(modulesArg), 'x.js'))
const from = name => import(pathToFileURL(load.resolve(name)))
const { Client } = await from('@modelcontextprotocol/sdk/client/index.js')
const { StdioClientTransport } = await from('@modelcontextprotocol/sdk/client/stdio.js')

const sleep = ms => new Promise(r => setTimeout(r, ms))
let checks = 0
const ok = label => { checks++; console.log(`ok    ${label}`) }
const note = text => console.log(`      ${text}`)
const running = new Set()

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
  for (const end = Date.now() + ms; Date.now() < end; await sleep(50)) {
    try { const got = await probe(); if (got) return got } catch (e) { last = e }
  }
  throw new Error(`never: ${what}${last ? ` (${last.message})` : ''}`)
}
const freePort = () => new Promise(done => {
  const s = tcp().listen(0, '127.0.0.1', () => { const { port } = s.address(); s.close(() => done(port)) })
})

// ---- the tools -------------------------------------------------------------------------------
// A folder with spaces and a letter outside ASCII, because users have them.
const parent = join(work, 'Te st é')
const name = 'my-list'
const app = join(parent, name)
const helper = join(work, 'helper.exe')
rmSync(parent, { recursive: true, force: true })
mkdirSync(parent, { recursive: true })
must('blood', ['build', 'vessel_cli.main', '-o', join(repo, 'bin/vessel.exe')], { cwd: repo })
must('clang', ['-std=c17', '-O2', '-Wall', '-Wextra', '-Werror', '-D_CRT_SECURE_NO_WARNINGS', '-DUNICODE',
  '-D_UNICODE', '-municode', join(repo, 'examples/notes/test/helper.c'), '-o', helper, '-luser32', '-ldwmapi', '-lpsapi', '-ladvapi32'])
const cli = join(repo, 'bin/vessel.exe')
const say = (args, options) => run(cli, args, { cwd: parent, ...options })
ok('built vessel.exe and the watchdog')

// ---- the command line ------------------------------------------------------------------------
let r = say(['--help'])
assert.equal(r.status, 0)
for (const word of ['new', 'dev', 'build', 'doctor', 'gen']) assert.match(r.out, new RegExp(`vessel ${word}`))
for (const args of [[], ['frob'], ['new'], ['new', 'a', 'b'], ['build', 'a', 'b'], ['doctor', 'x'], ['gen']]) {
  assert.equal(say(args).status, 2, `vessel ${args.join(' ')}`)
}
ok('help, and a wrong command line exits 2')

for (const bad of ['My', '2x', 'a b', '../up', 'a/b', 'a\\b', 'con', 'com1', 'é', 'a_b', '-x', 'x-']) {
  r = say(['new', bad])
  assert.notEqual(r.status, 0, bad)
}
assert.deepEqual(readdirSync(parent), [])
assert.match(say(['new', 'CON']).out, /can't be an app's name/)
ok('bad names are refused and make nothing')

mkdirSync(join(parent, 'taken'))
writeFileSync(join(parent, 'taken', 'keep.txt'), 'mine')
writeFileSync(join(parent, 'a-file'), 'mine')
for (const taken of ['taken', 'a-file']) {
  r = say(['new', taken])
  assert.equal(r.status, 1, r.out)
}
assert.deepEqual(readdirSync(join(parent, 'taken')), ['keep.txt'])
assert.equal(readFileSync(join(parent, 'a-file'), 'utf8'), 'mine')
rmSync(join(parent, 'taken'), { recursive: true })
rmSync(join(parent, 'a-file'))
ok('a folder with something in it, or a file, is left alone')

r = say(['build'])
assert.equal(r.status, 1)
assert.match(r.out, /is not a Vessel app/)
ok('build outside an app says so')

// Nothing can be found: PATH holds only Windows, and the usual install folders point nowhere.
const nowhere = join(work, 'nowhere')
const bare = {
  PATH: 'C:\\Windows\\System32', SystemRoot: nowhere, LOCALAPPDATA: nowhere, ProgramFiles: nowhere,
  'ProgramFiles(x86)': nowhere, USERPROFILE: nowhere, TEMP: process.env.TEMP,
}
r = say(['doctor'], { env: bare })
assert.equal(r.status, 1, r.out)
for (const tool of ['Blood', 'LLVM', 'MSVC build tools', 'Node.js', 'pnpm', 'WebView2']) {
  assert.match(r.out, new RegExp(`missing: ${tool}[^\\n]*: .+`), tool)
}
note(r.out.trim().split('\n').join('\n      '))
r = say(['doctor'])
assert.equal(r.status, 0, r.out)
ok('doctor names each missing tool and where to get it, and passes here')

// ---- new and build ---------------------------------------------------------------------------
let began = Date.now()
must(cli, ['new', name], { cwd: parent })
const made = Date.now() - began
for (const command of ['build', 'dev']) {
  r = say([command, app], { env: bare })
  assert.equal(r.status, 1, r.out)
  assert.match(r.out, /missing: Blood: .+/)
}
assert.ok(!existsSync(join(app, 'dist')) && !existsSync(join(app, '.vessel')))
ok('build and dev stop with the same messages when tools are missing')

// The same app, built to make windows that are never shown.
const manifest = join(app, 'vessel/pkg/vessel_win/package.blood')
const flags = readFileSync(manifest, 'utf8')
assert.ok(flags.includes('c_flags: ['))
writeFileSync(manifest, flags.replace('c_flags: [', 'c_flags: ["-DVESSEL_TEST_HIDDEN", '))
began = Date.now()
must(cli, ['build'], { cwd: app })
note(`vessel new: ${made} ms; first vessel build: ${((Date.now() - began) / 1000).toFixed(1)} s`)
const exe = join(app, 'dist', `${name}.exe`)
assert.ok(existsSync(exe) && existsSync(join(app, 'dist/web/index.html')))
assert.deepEqual(readdirSync(join(app, 'dist')).sort(), [`${name}.exe`, 'web'])
assert.match(readFileSync(join(app, 'dist/web/index.html'), 'utf8').replaceAll('&#39;', "'"), /default-src 'none'; script-src 'self';.*connect-src 'none'/)
const imports = must('llvm-readobj', ['--coff-imports', exe])
assert.doesNotMatch(imports, /vcruntime|msvcp/i)
must('blood', ['test', 'commands'], { cwd: app })
must('blood', ['check'], { cwd: app })
ok('vessel new, then vessel build: exe and page, a CSP, no VCRUNTIME140.dll, and the commands test passes')

const bytes = readFileSync(exe)
for (const word of ['VESSEL_DEV_URL', '--dev-url', '--devtools']) {
  assert.ok(!bytes.includes(Buffer.from(word, 'utf16le')), `${word} in the released program`)
  assert.ok(!bytes.includes(Buffer.from(word)), `${word} in the released program`)
}
ok('the released program does not hold the name of the development variable or any such flag')

// ---- the app ---------------------------------------------------------------------------------
const tool = (...args) => {
  const r = spawnSync(helper, args.map(String), { encoding: 'utf8', timeout: 60000 })
  return { status: r.status, out: r.stdout.trim() }
}
function watched(args, options) {
  const child = spawn(helper, args, { stdio: ['ignore', 'pipe', 'pipe'], ...options })
  running.add(child)
  const p = { child, out: '' }
  child.stdout.on('data', d => { p.out += d })
  child.stderr.on('data', d => { p.out += d })
  p.exit = new Promise(done => child.on('close', code => { running.delete(child); done(code) }))
  p.pid = () => until('the watchdog reports a process', () => Number(p.out.match(/WATCH pid=(\d+)/)?.[1]))
  return p
}
const exited = (p, ms = 30000) => Promise.race([p.exit, sleep(ms).then(() => 'still running')])
async function pageAt(port, prefix) {
  const browser = await until('the debugging port', () => chromium.connectOverCDP(`http://127.0.0.1:${port}`).catch(() => null), 60000)
  const page = await until(`the page at ${prefix}`, () => browser.contexts()[0]?.pages().find(p => p.url().startsWith(prefix)))
  await until('the page is drawn', () => page.evaluate(() => document.querySelector('h1')))
  return { browser, page }
}
const heading = page => page.evaluate(() => document.querySelector('h1').textContent)
const listed = page => page.evaluate(() => [...document.querySelectorAll('li span')].map(e => e.textContent))
// Clicks are dispatched in the page: a window that is never shown paints no frames to wait for.
async function addItem(page, text) {
  await page.locator('input[aria-label="New item"]').fill(text, { timeout: 10000 })
  await until('Add', () => page.evaluate(() => {
    const b = document.querySelector('button[type="submit"]')
    if (b.disabled) return false
    b.click()
    return true
  }))
}
async function agent(program, args) {
  const client = new Client({ name: 'app test', version: '1' })
  await client.connect(new StdioClientTransport({
    command: helper, args: ['watch', program, '--mcp', ...args], env: process.env, stderr: 'pipe',
  }))
  const call = async (tool, input = {}) => {
    const r = await client.callTool({ name: tool, arguments: input })
    let value
    try { value = JSON.parse(r.content[0].text) } catch { value = r.content[0].text }
    return { error: !!r.isError, value }
  }
  return { client, call, close: () => client.close() }
}
const dialog = pid => until('an approval window', () => tool('dialogs', pid).out.split('\n').map(line => {
  const [hwnd, visible, , sentence] = line.split('|')
  return { hwnd, visible: visible === '1', sentence }
}).find(d => d.sentence))

function folders(label) {
  const base = join(work, 'run', label)
  rmSync(base, { recursive: true, force: true })
  const f = { data: join(base, 'Vessel My list'), state: join(base, 'state') }
  mkdirSync(f.data, { recursive: true })
  return f
}
const todo = f => existsSync(join(f.data, 'todo.md')) ? readFileSync(join(f.data, 'todo.md'), 'utf8') : ''

try {
  let f = folders('release')
  let port = await freePort()
  allowDebugPort(`${name}.exe`, port)
  let p = watched(['watch', exe, '--data', f.data, '--state', f.state], { env: { ...process.env, VESSEL_TEST_DEBUG_PORT: String(port) } })
  let pid = await p.pid()
  let { browser, page } = await pageAt(port, 'https://app.vessel.example/')
  const errors = []
  page.on('pageerror', e => errors.push(e.message))
  page.on('console', m => { if (m.type() === 'error') errors.push(m.text()) })
  assert.equal(await heading(page), 'My list')
  await addItem(page, 'milk')
  await until('the file', () => todo(f) === '- [ ] milk\n')
  await until('the box', () => page.evaluate(() => { const b = document.querySelector('li input'); if (b) b.click(); return !!b }))
  await until('ticked on disk', () => todo(f) === '- [x] milk\n')
  ok('the page adds and ticks items in a real file')

  const bot = await agent(exe, ['--data', f.data, '--state', f.state])
  assert.deepEqual((await bot.client.listTools()).tools.map(t => t.name).sort(), ['todo-add', 'todo-check', 'todo-list', 'vessel_status'])
  assert.equal((await bot.call('todo-list')).value[0].text, 'milk')
  const asked = await bot.call('todo-add', { text: 'bread' })
  assert.equal(asked.value.status, 'needs_approval', JSON.stringify(asked.value))
  const window = await dialog(pid)
  assert.equal(window.visible, false)
  await sleep(500)
  assert.equal(todo(f), '- [x] milk\n')
  ok(`an agent reads at once, and its write waits ("${window.sentence}")`)
  assert.equal(tool('press', window.hwnd, 'approve').status, 0)
  await until('applied', () => todo(f) === '- [x] milk\n- [ ] bread\n')
  await until('the page shows it', async () => (await listed(page)).includes('bread'))
  assert.equal((await bot.call('vessel_status', { id: asked.value.approval_id })).value.status, 'applied')
  assert.deepEqual(errors, [], 'page errors')
  ok('after a yes the change is applied and the page shows it, with no page errors')
  await bot.close()
  await until('the close', () => tool('close', pid).status === 0)
  assert.equal(await exited(p), 0, p.out)
  await browser.close().catch(() => {})

  // ---- the released program and development ----------------------------------------------------
  let hits = 0
  const trap = http((_req, res) => { hits++; res.end('<h1>trap</h1>') })
  await new Promise(done => trap.listen(0, '127.0.0.1', done))
  const url = `http://127.0.0.1:${trap.address().port}/`
  for (const args of [['--dev-url', url], ['--devtools'], ['--dev']]) {
    p = watched(['watch', exe, '--data', f.data, '--state', f.state, ...args], { env: process.env })
    assert.equal(await exited(p), 2, p.out)
    assert.match(p.out, /unknown argument/)
  }
  f = folders('trap')
  port = await freePort()
  allowDebugPort(`${name}.exe`, port)
  p = watched(['watch', exe, '--data', f.data, '--state', f.state],
    { env: { ...process.env, VESSEL_TEST_DEBUG_PORT: String(port), VESSEL_DEV_URL: url, VESSEL_DEV: '1' } })
  pid = await p.pid();
  ({ browser, page } = await pageAt(port, 'https://app.vessel.example/'))
  assert.equal(await heading(page), 'My list')
  assert.equal(hits, 0)
  trap.close()
  await until('the close', () => tool('close', pid).status === 0)
  assert.equal(await exited(p), 0, p.out)
  await browser.close().catch(() => {})
  ok('the released program refuses development flags and ignores VESSEL_DEV_URL')

  // ---- vessel dev ------------------------------------------------------------------------------
  const local = join(work, 'local app data')
  rmSync(local, { recursive: true, force: true })
  mkdirSync(local, { recursive: true })
  const real = {
    // vessel and pnpm find their usual things, but development data goes to a temporary folder.
    BLOOD: must('where', ['blood']).split(/\r?\n/)[0],
    npm_config_store_dir: dirname(must('pnpm', ['store', 'path'], { shell: true }).trim()),
  }
  port = await freePort()
  allowDebugPort(`${name}.exe`, port)
  const env = { ...process.env, ...real, LOCALAPPDATA: local, VESSEL_TEST_DEBUG_PORT: String(port) }
  const devData = join(local, 'Vessel-dev', name, 'data')
  const devState = join(local, 'Vessel-dev', name, 'state')
  const devExe = join(app, '.vessel/dev', `${name}.exe`)
  const starts = d => [...d.out.matchAll(/app started \(pid (\d+)\)/g)].map(m => Number(m[1]))
  const nthStart = (d, n) => until(`start ${n}:\n${d.out}`, () => starts(d).length >= n && starts(d)[n - 1], 240000)
  const startDev = () => watched(['watch-tree', `${name}.exe`, cli, 'dev'], { cwd: app, env })

  began = Date.now()
  let dev = startDev()
  let devPid = await dev.pid()
  let appPid = await nthStart(dev, 1)
  note(`vessel dev to a started app: ${((Date.now() - began) / 1000).toFixed(1)} s`)
  ;({ browser, page } = await pageAt(port, 'http://127.0.0.1:'))
  assert.equal(await heading(page), 'My list')
  await addItem(page, 'from dev')
  await until('the development file', () => readFileSync(join(devData, 'todo.md'), 'utf8') === '- [ ] from dev\n')
  ok('dev: the page comes from Vite, and commands write to the development folder')

  await page.evaluate(() => { window.__same = true })
  const tsx = join(app, 'web/src/App.tsx')
  const before = readFileSync(tsx, 'utf8')
  began = Date.now()
  writeFileSync(tsx, before.replace('<h1>My list</h1>', '<h1>Hot reloaded</h1>'))
  await until('the new heading', async () => await heading(page) === 'Hot reloaded')
  assert.equal(await page.evaluate(() => window.__same), true)
  assert.equal(starts(dev).length, 1)
  note(`page change on screen after ${Date.now() - began} ms`)
  ok('dev: a page change reloads in place, without restarting the app')

  const commands = join(app, 'commands/todo.blood')
  const good = readFileSync(commands, 'utf8') +
    '\n/// How many items there are.\n@derive(vessel.Command)\npub fn count() -> u64 needs { vessel.ReadFiles } fails { vessel.FileError } {\n    items_in(saved()?).len()\n}\n'
  await browser.close().catch(() => {})
  began = Date.now()
  writeFileSync(commands, good)
  appPid = await nthStart(dev, 2)
  note(`Blood change to a restarted app: ${((Date.now() - began) / 1000).toFixed(1)} s`)
  ;({ browser, page } = await pageAt(port, 'http://127.0.0.1:'))
  await until('the list again', async () => (await listed(page)).includes('from dev'))
  assert.match(readFileSync(join(app, 'web/src/commands.gen.ts'), 'utf8'), /todo\.count/)
  let tester = await agent(devExe, ['--state', devState])
  assert.equal((await tester.call('todo-count')).value, 1)
  await tester.close()
  ok('dev: a Blood change regenerates the types, rebuilds and restarts the app')

  const failures = () => dev.out.split('The build failed').length - 1
  writeFileSync(commands, good + '\npub fn broken() -> u64 { "not a number" }\n')
  await until(`the failure:\n${dev.out}`, () => failures() === 1, 240000)
  assert.match(dev.out, /commands[\\/]todo\.blood|todo\.blood/)
  assert.match(dev.out, /expected `u64`, found `str`/)
  assert.match(dev.out, /still runs the last good build/)
  await addItem(page, 'still here')
  await until('the old app still works', () => readFileSync(join(devData, 'todo.md'), 'utf8').includes('still here'))
  assert.equal(starts(dev).length, 2)
  ok('dev: a compile error is shown, and the last good app keeps running')
  await browser.close().catch(() => {})
  writeFileSync(commands, good)
  appPid = await nthStart(dev, 3)
  ;({ browser, page } = await pageAt(port, 'http://127.0.0.1:'))
  await until('the list again', async () => (await listed(page)).includes('still here'))
  ok('dev: fixing it rebuilds and restarts')

  // An error only `blood build` sees, not `vessel gen`. Blood checks what `main` reaches.
  const main = join(app, 'app/main.blood')
  const mainText = readFileSync(main, 'utf8')
  writeFileSync(main, mainText.replace('vessel_win.run(app)', 'vessel_win.run(nothing)'))
  await until(`the app's failure:\n${dev.out}`, () => failures() === 2, 240000)
  assert.match(dev.out, /unbound_name: nothing/)
  assert.doesNotMatch(dev.out, /"diagnostics"/)
  writeFileSync(main, mainText)
  await browser.close().catch(() => {})
  appPid = await nthStart(dev, 4)
  ok('dev: an error in the app package is shown and recovered from too')

  assert.equal(tool('ctrlc', devPid).status, 0)
  assert.equal(await exited(dev), 0, dev.out)
  assert.match(dev.out, /stopped/)
  assert.match(dev.out, /WATCH left=0/, dev.out)
  await assert.rejects(fetch(`${dev.out.match(/http:\/\/127\.0\.0\.1:\d+\//)?.[0] ?? 'http://127.0.0.1:1/'}`))
  ok('dev: Ctrl+C stops it, and no process is left')

  dev = startDev()
  appPid = await nthStart(dev, 1)
  ;({ browser, page } = await pageAt(port, 'http://127.0.0.1:'))
  await browser.close().catch(() => {})
  await until('the close', () => tool('close', appPid).status === 0)
  assert.equal(await exited(dev), 0, dev.out)
  assert.match(dev.out, /the window was closed/)
  assert.match(dev.out, /WATCH left=0/, dev.out)
  ok('dev: closing the window stops it, and no process is left')

  // Run by hand, without `vessel dev`, the development program refuses the real folders.
  const byHand = watched(['watch', devExe], { env: process.env })
  assert.equal(await exited(byHand), 2, byHand.out)
  assert.match(byHand.out, /development build needs --data and --state/)
  assert.equal(readFileSync(manifest, 'utf8').includes('VESSEL_DEV'), false)
  must(cli, ['build'], { cwd: app })
  const after = readFileSync(exe)
  assert.ok(!after.includes(Buffer.from('VESSEL_DEV_URL', 'utf16le')))
  ok('a development program needs its own folders, and a build after dev is a release build again')

  // A build while the app is open changes nothing.
  f = folders('open')
  p = watched(['watch', exe, '--data', f.data, '--state', f.state], { env: process.env })
  pid = await p.pid()
  await until('the endpoint', () => existsSync(join(f.state, 'mcp-endpoint')))
  const stamp = statSync(join(app, 'dist/web/index.html')).mtimeMs
  r = say(['build', app])
  assert.equal(r.status, 1, r.out)
  assert.match(r.out, /is in use/)
  assert.equal(statSync(join(app, 'dist/web/index.html')).mtimeMs, stamp)
  await until('the close', () => tool('close', pid).status === 0)
  assert.equal(await exited(p), 0, p.out)
  ok('building while the app is open says so and changes nothing')

  console.log(`checks: ${checks}, failures: 0`)
} finally {
  // Only processes started here; the job object takes their children.
  for (const c of running) c.kill()
}
process.exit(0)
