// The agent channel end to end: a real app, its `--mcp` bridge, and the official MCP clients.
//   node pkg/vessel_mcp/tests/run.mjs <empty work folder> <folder with node_modules>
// Needs blood and clang on PATH and BLOOD_CC set. The second folder holds
// @modelcontextprotocol/sdk (the `initialize` handshake) and @modelcontextprotocol/client (2026-07-28):
//   npm i @modelcontextprotocol/sdk @modelcontextprotocol/client
import { spawn, spawnSync } from 'node:child_process'
import { cpSync, existsSync, mkdirSync, readdirSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs'
import { createRequire } from 'node:module'
import { connect } from 'node:net'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath, pathToFileURL } from 'node:url'
import assert from 'node:assert/strict'

const here = dirname(fileURLToPath(import.meta.url))
const repo = resolve(here, '..', '..', '..')
const [workArg, modulesArg] = process.argv.slice(2)
if (!workArg || !modulesArg) { console.error('usage: run.mjs <work folder> <folder with node_modules>'); process.exit(2) }
const work = resolve(workArg)

const load = createRequire(join(resolve(modulesArg), 'x.js'))
const from = async name => import(pathToFileURL(load.resolve(name)))
const sdkClient = await from('@modelcontextprotocol/sdk/client/index.js')
const sdkStdio = await from('@modelcontextprotocol/sdk/client/stdio.js')
const next = await from('@modelcontextprotocol/client')
const nextStdio = await from('@modelcontextprotocol/client/stdio')

// ---- build -----------------------------------------------------------------------------------
const ws = join(work, 'ws')
rmSync(ws, { recursive: true, force: true })
const sources = d => readdirSync(d).filter(f => f.endsWith('.blood') && !f.endsWith('_tests.blood'))
const copy = (rel) => {
  mkdirSync(join(ws, rel), { recursive: true })
  for (const f of sources(join(repo, rel))) cpSync(join(repo, rel, f), join(ws, rel, f))
}
for (const rel of ['pkg/vessel', 'pkg/vessel/command', 'pkg/vessel_mcp', 'cli']) copy(rel)
cpSync(join(repo, 'pkg/vessel/package.blood'), join(ws, 'pkg/vessel/package.blood'))
mkdirSync(join(ws, 'notes')); mkdirSync(join(ws, 'app'))
if (existsSync(join(repo, 'package.lock'))) cpSync(join(repo, 'package.lock'), join(ws, 'package.lock'))
writeFileSync(join(ws, 'workspace.blood'), 'Workspace { members: ["pkg/vessel", "pkg/vessel_mcp", "notes", "app", "cli"] }\n')
writeFileSync(join(ws, 'notes/package.blood'), 'Package { name: "notes", caps: [], deps: [Dep { name: "vessel" }] }\n')
writeFileSync(join(ws, 'app/package.blood'), 'Package { name: "app", caps: [.Fs, .Net, .Random, .Clock, .Stdio, .Env], deps: [Dep { name: "vessel", caps: [.Fs, .Clock] }, Dep { name: "vessel_mcp", caps: [.Fs, .Net, .Random, .Clock, .Stdio] }, Dep { name: "notes" }] }\n')
cpSync(join(here, 'app/notes.blood.txt'), join(ws, 'notes/notes.blood'))
writeFileSync(join(ws, 'app/app.blood'), 'namespace app\n')

function blood(...args) {
  const r = spawnSync('blood', args, { cwd: ws, encoding: 'utf8' })
  if (r.status !== 0) { console.error(`blood ${args.join(' ')} failed:\n${r.stdout}${r.stderr}`); process.exit(1) }
  return r.stdout.trim()
}
const gen = join(work, 'vessel.exe'), exe = join(work, 'app.exe')
blood('build', 'cli', '-o', gen)
const g = spawnSync(gen, ['gen', 'notes'], { cwd: ws, encoding: 'utf8' })
assert.equal(g.status, 0, g.stdout + g.stderr)
cpSync(join(here, 'app/app.blood.txt'), join(ws, 'app/app.blood'))
blood('build', 'app.main', '-o', exe)

// ---- the app ---------------------------------------------------------------------------------
const dir = join(work, 'run').replaceAll('\\', '/')
rmSync(dir, { recursive: true, force: true })
mkdirSync(`${dir}/data`, { recursive: true }); mkdirSync(`${dir}/answers`)
writeFileSync(`${dir}/data/a.md`, 'old')
writeFileSync(`${dir}/audit.log`, '')
const note = () => readFileSync(`${dir}/data/a.md`, 'utf8')
const sleep = ms => new Promise(r => setTimeout(r, ms))
let checks = 0
const ok = label => { checks++; console.log(`ok    ${label}`) }

let appOut = ''
const children = []
function startApp() {
  const child = spawn(exe, ['serve', dir], { stdio: ['ignore', 'pipe', 'inherit'] })
  children.push(child)
  appOut = ''
  child.stdout.on('data', d => { appOut += d })
  child.gone = new Promise(done => child.on('close', done))
  return child
}
async function appSays(pattern, ms = 10000) {
  for (const end = Date.now() + ms; Date.now() < end; await sleep(5)) {
    const m = appOut.match(pattern)
    if (m) return m
  }
  throw new Error(`the app never said ${pattern}: ${appOut}`)
}
function answer(id, yes) {
  writeFileSync(`${dir}/answers/${id}.tmp`, yes ? 'yes\n' : 'no\n')
  renameSync(`${dir}/answers/${id}.tmp`, `${dir}/answers/${id}`)
}

const text = r => r.content[0].text
const json = r => JSON.parse(text(r))
const transport = lib => new lib.StdioClientTransport({ command: exe, args: ['--mcp', dir], stderr: 'pipe' })

try {
  // Without the app the bridge says so, and starts nothing.
  const early = new sdkClient.Client({ name: 'early', version: '1' })
  await assert.rejects(early.connect(transport(sdkStdio)), /The app is not running/)
  await early.close()
  assert.ok(!existsSync(`${dir}/state`), 'the bridge created state')
  ok('with no app running, connecting fails with "The app is not running"')

  let app = startApp()
  await appSays(/ready/)

  const clients = [
    ['sdk 1.x', sdkClient, sdkStdio, {}],
    ['client 2.x, 2026-07-28', next, nextStdio, { versionNegotiation: { mode: { pin: '2026-07-28' } } }],
    ['client 2.x, auto', next, nextStdio, { versionNegotiation: { mode: 'auto' } }],
  ]
  for (const [label, lib, stdio, options] of clients) {
    writeFileSync(`${dir}/data/a.md`, 'old')
    const client = new lib.Client({ name: 'same name', version: '1' }, options)
    await client.connect(transport(stdio))
    const era = client.getProtocolEra?.() ?? 'legacy'
    const { tools } = await client.listTools()
    assert.deepEqual(tools.map(t => t.name).sort(), ['notes-load', 'notes-save', 'notes-wipe', 'vessel_status'])
    const by = Object.fromEntries(tools.map(t => [t.name, t]))
    assert.equal(by['notes-load'].annotations.readOnlyHint, true)
    assert.equal(by['notes-save'].annotations.readOnlyHint, false)
    assert.equal(by['notes-wipe'].annotations.destructiveHint, true)
    assert.deepEqual(by['notes-save'].inputSchema.required, ['path', 'body'])
    const call = (name, args) => client.callTool({ name, arguments: args })
    ok(`${label} (${era}): connects and lists ${tools.length} tools`)

    const read = await call('notes-load', { path: 'a.md' })
    assert.ok(!read.isError); assert.equal(json(read), 'old')
    ok(`${label}: reads at once`)

    const asked = json(await call('notes-save', { path: 'a.md', body: 'approved' }))
    assert.equal(asked.status, 'needs_approval'); assert.match(asked.summary, /edit a\.md/)
    await appSays(new RegExp(`ask ${asked.approval_id} agent:same name notes\\.save`))
    await sleep(200)
    assert.equal(note(), 'old')
    assert.equal(json(await call('vessel_status', { id: asked.approval_id })).status, 'pending')
    ok(`${label}: a write returns needs_approval and changes nothing`)

    // No tool, method or argument approves it.
    for (const name of ['vessel_approve', 'vessel_answer', 'vessel_undo', 'vessel-undo', 'approve']) {
      await assert.rejects(call(name, { id: asked.approval_id, yes: true }), /Unknown tool|not found/i)
    }
    assert.ok((await call('vessel_status', { id: asked.approval_id, yes: true })).isError)
    assert.equal(note(), 'old')
    ok(`${label}: no way to approve`)

    // Another connection with the same name sees nothing of this one.
    const other = new lib.Client({ name: 'same name', version: '1' }, options)
    await other.connect(transport(stdio))
    const peek = await other.callTool({ name: 'vessel_status', arguments: { id: asked.approval_id } })
    assert.ok(peek.isError); assert.match(text(peek), /no such approval/)
    await other.close()
    ok(`${label}: a second connection with the same name can't see it`)

    const settle = async (id) => {
      await appSays(new RegExp(`answered ${id}\\n`))
      return json(await call('vessel_status', { id }))
    }
    answer(asked.approval_id, true)
    const applied = await settle(asked.approval_id)
    assert.equal(applied.status, 'applied'); assert.equal(applied.result, true); assert.equal(note(), 'approved')
    ok(`${label}: applied after the owner says yes`)

    const no = json(await call('notes-wipe', { path: 'a.md' }))
    answer(no.approval_id, false)
    assert.equal((await settle(no.approval_id)).status, 'denied'); assert.equal(note(), 'approved')
    ok(`${label}: denied leaves the file`)

    const late = json(await call('notes-save', { path: 'a.md', body: 'agent' }))
    writeFileSync(`${dir}/data/a.md`, 'mine')
    answer(late.approval_id, true)
    const stale = await settle(late.approval_id)
    assert.equal(stale.status, 'stale'); assert.equal(note(), 'mine')
    assert.ok(!stale.message.includes(dir) && !/[A-Za-z]:[\\/]/.test(stale.message), stale.message)
    ok(`${label}: stale applies nothing ("${stale.message}")`)

    for (const [name, args] of [['notes-load', { path: `${dir}/data/missing` }], ['notes-load', { path: 'C:/Users/someone/x' }], ['notes-load', { path: '../audit.log' }], ['notes-load', { path: '../state/mcp-endpoint' }]]) {
      const r = await call(name, args)
      assert.ok(r.isError); assert.ok(!/[A-Za-z]:[\\/]/.test(text(r)), text(r))
    }
    ok(`${label}: outside paths are refused without absolute paths`)

    // Leaving with a call waiting withdraws it.
    const left = json(await call('notes-save', { path: 'a.md', body: 'gone' }))
    await client.close()
    await appSays(new RegExp(`withdrawn ${left.approval_id}\\n`))
    answer(left.approval_id, true)
    await sleep(200)
    assert.equal(note(), 'mine')
    ok(`${label}: a disconnect withdraws the waiting call`)
  }

  // The bridge itself under rough input, spoken to raw.
  const raw = spawn(exe, ['--mcp', dir], { stdio: ['pipe', 'pipe', 'ignore'] })
  children.push(raw)
  let got = Buffer.alloc(0)
  raw.stdout.on('data', d => { got = Buffer.concat([got, d]) })
  const reply = async () => {
    for (const end = Date.now() + 10000; Date.now() < end; await sleep(5)) {
      const i = got.indexOf(10)
      if (i >= 0) { const line = got.subarray(0, i).toString(); got = got.subarray(i + 1); return JSON.parse(line) }
    }
    throw new Error('no reply')
  }
  const sends = async line => { raw.stdin.write(line); return reply() }
  assert.equal((await sends('{"jsonrpc":"2.0","id":1,"method":"tools/list"}\n')).error.code, -32600)
  assert.equal((await sends('[{"jsonrpc":"2.0","id":1,"method":"ping"}]\n')).error.code, -32600)
  assert.equal((await sends(Buffer.from([0xff, 0xfe, 10]))).error.code, -32700)
  assert.equal((await sends('x'.repeat(6_000_000) + '\n')).error.code, -32600)
  assert.deepEqual((await sends('{"jsonrpc":"2.0","id":2,"method":"ping"}\n')).result, {})
  raw.stdin.write(Array.from({ length: 2000 }, (_, i) => `{"jsonrpc":"2.0","id":${i},"method":"ping"}\r\n`).join(''))
  for (let i = 0; i < 2000; i++) assert.equal((await reply()).id, i)
  // Hidden methods, sent raw so that the answer is the server's and no library's.
  assert.ok((await sends('{"jsonrpc":"2.0","id":3,"method":"initialize","params":{"protocolVersion":"2025-11-25","clientInfo":{"name":"ui","version":"1"}}}\n')).result)
  const held = await sends('{"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"notes-save","arguments":{"path":"a.md","body":"raw"}}}\n')
  const heldId = JSON.parse(held.result.content[0].text).approval_id
  await appSays(new RegExp(`ask ${heldId} agent:ui `))
  for (const method of ['approve', 'approval/answer', 'vessel/approve', 'vessel.approve', 'vessel.undo', 'vessel.clear_history', 'resources/list', 'prompts/list', 'logging/setLevel']) {
    assert.equal((await sends(`{"jsonrpc":"2.0","id":5,"method":"${method}","params":{"id":"${heldId}","yes":true}}\n`)).error.code, -32601, method)
  }
  assert.equal(note(), 'mine')
  ok('hidden methods are unknown to the server, and a client named "ui" is still an agent')
  raw.stdin.end('{"jsonrpc":')
  assert.equal(await new Promise(done => raw.on('close', done)), 0)
  ok('batches, bad UTF-8, a 6 MB line, early calls, 2000 requests and a cut-off message are all handled')

  // Another program on this PC without the secret gets nothing.
  const port = Number(readFileSync(`${dir}/state/mcp-endpoint`, 'utf8').split(' ')[2])
  for (const line of ['{"jsonrpc":"2.0","id":1,"method":"tools/list"}\n', 'GET / HTTP/1.1\r\n']) {
    const seen = await new Promise((done, failed) => {
      let data = ''
      const s = connect(port, '127.0.0.1', () => s.write(line))
      s.on('data', d => { data += d }); s.on('close', () => done(data)); s.on('error', failed)
    })
    assert.equal(seen, '')
  }
  ok('a connection without the secret is closed without a word')

  // A second copy of the app is refused and changes nothing.
  const endpoint = readFileSync(`${dir}/state/mcp-endpoint`, 'utf8')
  const second = spawnSync(exe, ['serve', dir], { encoding: 'utf8', timeout: 20000 })
  assert.match(second.stdout, /refused another copy of this app is already running/)
  assert.equal(readFileSync(`${dir}/state/mcp-endpoint`, 'utf8'), endpoint)
  ok('a second copy of the app is refused')

  // The app dies: the bridge says so, and a new bridge says it isn't running.
  const client = new sdkClient.Client({ name: 'last', version: '1' })
  await client.connect(transport(sdkStdio))
  app.kill()
  await app.gone
  await assert.rejects(client.callTool({ name: 'notes-load', arguments: { path: 'a.md' } }), /app closed the connection/)
  await client.close()
  const after = new sdkClient.Client({ name: 'after', version: '1' })
  await assert.rejects(after.connect(transport(sdkStdio)), /The app is not running/)
  await after.close()
  ok('a killed app is reported, also with its endpoint file left behind')

  app = startApp()
  await appSays(/ready/)
  writeFileSync(`${dir}/quit`, '')
  await app.gone
  assert.ok(!existsSync(`${dir}/state/mcp-endpoint`))
  ok('the next start takes the lock again and removes the endpoint file on exit')

  const log = readFileSync(`${dir}/audit.log`, 'utf8')
  assert.match(log, /"caller":"agent:same name"/); assert.ok(!log.includes('"caller":"ui"'))
  ok('the log names every call as the agent')
  console.log(`checks: ${checks}, failures: 0`)
} finally {
  // Only processes started here.
  for (const c of children) if (c.exitCode === null && c.signalCode === null) c.kill()
}
process.exit(0)
