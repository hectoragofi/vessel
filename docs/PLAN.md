# Vessel: plan and contract

Vessel is a desktop app framework for Blood. The frontend is a web page (React first), the backend is
Blood, and every backend command is also a tool that an AI agent can use safely.

This file is the contract between builders. If the code needs something different, change this file
first and say why. Do not quietly build something else.

## What makes it different

1. **Agents rehearse before they act.** An agent's change runs on an overlay first. The owner sees the
   exact changes and approves them. Vessel then applies those recorded changes. It does not run the
   command a second time.
2. **Permissions come from the compiler.** Each command's `needs` row is read from Blood's own
   signature output, so the permission list can't drift from the code.
3. **The same app also runs as a link.** The backend compiles to WebAssembly with an in-memory disk.

## Status

Update this section only with results that were actually run.

- 23 Dec 2026, step 0 done: Blood 0.0.19 (Windows archive from Blood's own CI run 51186235186 on `dev`,
  checksum verified) runs natively here. `blood new`, `check`, `test` and `build` pass. Hello is 78,848 bytes.
- 23 Dec 2026, JavaScript side built: `js/` passes 51 tests and `examples/notes/web/` passes 18, both rerun by
  the manager. The app has only run in a headless browser with an in-memory host, never in WebView2.

- 23 Dec 2026, safety core: 70 tests pass, including a simulated crash after every disk operation, and
  `locks/check.sh` proves both locks. Lint passes. Tested on Windows only, and never with a real killed process.
- 23 Dec 2026, `@derive(vessel.Command)` and `vessel gen`: `cli/tests/run.sh` gives 58 ok and 0 failures against
  that core, including an agent's save that waits for approval. All rerun by the manager.

- 23 Dec 2026, agent access: 76 core and 12 `vessel_mcp` tests pass. Official MCP clients pass 38 checks against a
  test app with an automatic yes or no. Real crash test: 60 kills, and every file was whole after recovery.
  Rerun by the manager. No kill happened to land after a change was finished, so only the simulated tests cover that.

- 23 Dec 2026, Windows host: 2243 checks without a window and 111 with hidden windows pass, rerun by the manager.
  Windows Sandbox doesn't start on this PC, so the real screen had to wait for GitHub's runner (below).

- 23 Dec 2026, notes app: window, core, generated commands, page and agent access joined in `examples/notes`.
  `examples/notes/test/e2e.mjs` passes 26 checks, twice in a row, with a real MCP client, real files and 12 kills.
  All other suites pass too (core 78, MCP 12, host 2276 and 198). Rerun by the manager. notes.exe is 1.4 MB and uses
  18 MB of memory, about 350 MB with WebView2. The page loads in about half a second.

- 23 Dec 2026, `vessel new`, `dev`, `build` and `doctor`: `cli/tests/app.mjs` passes 23 checks, twice in a row, in a
  folder with spaces and an accent. All other suites pass too. Rerun by the manager. A new app takes under a second
  to make and about 23 s to build the first time. A Blood change under `vessel dev` takes about 20 s, a page change
  well under a second.

- 23 Dec 2026, real screen: `.github/workflows/ci.yml` runs every suite on GitHub's clean Windows Server 2025 runner, and
  `examples/notes/test/desktop.mjs` drives the released app there with a real mouse and keyboard, in light, dark, 150 %
  and high contrast. All jobs pass. The manager read the changes and looked at the pictures.

- 23 Dec 2026, history window, read limits, time slice and rotated logs: pkg/vessel passes 88 tests, vessel_mcp 13,
  the host 2310 checks without a window, and all CI jobs pass, including the history window on the runner's real
  screen. On that runner, with 3 agents flooding `notes-list` on 50 notes, the median page round trip went from about
  20 ms to about 2 ms (idle 1.4 ms). On a slower PC it went from about
  440 ms to about 105 ms.

Open: not tried on a clean Windows 10 or 11, a second monitor or with a screen reader speaking.

Rules added while joining the parts:

- `pkg/vessel_win` holds the run loop. `vessel_win_next` takes a timeout and returns kind 0 when it runs out.
- Closing the window hides it and sends `vessel.closing`. The page then has 500 ms to save; a slower save is lost.
- `ApprovalView` holds file text and arguments unchanged. The window writes hidden characters out as codes and marks
  them. Another host must do the same or use `vessel.visible`.
- `notes.delete` needs `base_hash`. The hash from `notes.read` is of the text it returned.
- A new C file goes in both `pkg/vessel_win/package.blood` and `build.ps1`.
- Only a build made with `VESSEL_DEV` may load a page from an address or open the developer tools. The address comes
  from `VESSEL_DEV_URL`, must be http on this PC with a port, and the build needs `--data` and `--state`. A released
  program must not even contain the name of that variable.
- Each app carries its own copy of Vessel in `vessel/` and is updated by hand. See the README.
- Built programs link the Visual C++ runtime in, so they need no `VCRUNTIME140.dll`.

## Layout

| Folder | Holds | Rules |
|---|---|---|
| `pkg/vessel/` | Core: protocol, commands, gate, overlay, history, audit log | Pure Blood. No FFI. Must build for Windows and wasm32 |
| `pkg/vessel_mcp/` | Agent access: the endpoint in the app and the `--mcp` bridge | Pure Blood. No FFI. Never approves anything |
| `pkg/vessel_win/` | Windows host: window, WebView2, approval dialog | The only place with C. No policy decisions here |
| `js/` | `@vessel/api`: typed `invoke`, events, transports | TypeScript, no runtime dependencies |
| `cli/` | `vessel new`, `dev`, `build`, `doctor` and `gen` | Blood |
| `template/` | What `vessel new` copies | Blood, React and TypeScript |
| `examples/notes/` | Notes app: React and Blood | Uses only public APIs |
| `skills/vessel/` | Guide for coding agents | Every example in it must compile |

## Wire protocol, version 1

UTF-8 JSON, one object per message.

```text
request   {"v":1,"id":"<string>","cmd":"notes.save","args":{...}}
success   {"v":1,"id":"<same>","ok":true,"value":<json>}
failure   {"v":1,"id":"<same>","ok":false,"error":{"code":"<code>","message":"<text>"}}
event     {"v":1,"event":"<name>","data":<json>}
```

Codes: `bad_request`, `unknown_command`, `bad_args`, `denied`, `needs_approval`, `stale`,
`outside_scope`, `not_found`, `failed`, `too_large`. A request over 4 MiB is refused with `too_large`.

Two events belong to Vessel itself:

- `vessel.waiting`, data `{"id":"<request id>"}`: this call is waiting for the owner's approval. The client
  stops its timeout for that call. The reply comes after the owner decides, or is `denied` on expiry.
- `vessel.changed`, data `{"paths":["<path inside the app's folder>"]}`: sent after an agent's approved
  changes or an undo is applied. Paths use `/` and are relative to the app's data folder, the same base
  that commands use. An app may send its own events too. Edits by other programs don't send this event yet.

A client that stops waiting does not cancel the command.

The caller is **never** part of the message. The transport sets it, because a page or an agent could lie.

## Commands

A command is a plain public function, not a service operation. Blood's `std.meta.FnSig.needs` is filled
in for a function being derived, but it is always empty for service operations (`std/meta.blood`).

```blood
@derive(vessel.Command)
pub fn save(path: str, body: str, base_hash: Option<str>) -> NoteInfo
    needs { vessel.ReadFiles, vessel.WriteFiles } fails { vessel.FileError } { ... }
```

The derive generates `save.spec()` (name, risk, services, JSON schemas, TypeScript line) and `save.call(json)`
(strict decoding, the call, the encoded reply).

**Commands never touch `std.*` services.** A function that declares `needs { std.sys.Fs }` can provide the real
disk inside its own body and escape a read-only or in-memory layer. The manager reproduced this. Two
locks, both checked by the compiler and both required:

1. Commands use only Vessel's services. The derive refuses every other name in `needs`.
2. Commands live in their own package with `caps: []` and no FFI. The app's `main` lives in another package.

`vessel check` fails if either lock is missing.

| Service | Operations |
|---|---|
| `vessel.ReadFiles` | read, list, exists, info, hash |
| `vessel.WriteFiles` | write, remove, rename, make_dir |

Network and process services come later and count as `write` that can't be rehearsed.

Limits of the derive in Blood 0.0.19: list services one by one, because bundles don't compile. Failures must be
structs. Nested types need `@derive(std.Json)` without renames. Integers beyond 2^53-1 are refused, so send
large ids as text. Commands can't be collected automatically: `vessel gen` writes the dispatch `match`, the
spec list, the whole `vessel.App` layer (`commands`, `probe`, `run`) and the TypeScript map from `blood --json map --sig`, and fails if a command is missing.

## Callers and risk

`Caller` is `.Ui` or `.Agent(name)`. Each command has one risk:

| Risk | From the page | From an agent |
|---|---|---|
| `read` | runs | runs, on a file system that refuses writes |
| `write` | runs | rehearsed, then needs approval |
| `danger` | needs approval | rehearsed where possible, always needs approval |

- Risk comes from `needs`. Only `vessel.ReadFiles` or nothing means `read`. Anything else means `write`.
- `@derive(vessel.Danger)` raises a command to `danger`. Nothing can lower a risk.
- A command that needs network, processes or FFI can't be rehearsed. The approval then shows the exact
  arguments and says plainly that there is no preview.

- Saving over a file takes the hash the caller last read (`base_hash`) and fails with `stale` if the file
  has changed since. The check and the write happen in one command. Deleting takes `base_hash` too. If the
  file is gone, both fail with `not_found`.
- Something the page can undo itself, such as deleting a note, is `write`, not `danger`.

## Rehearsal

1. Run the command on overlay layers for `ReadFiles` and `WriteFiles`: reads fall through, writes stay in memory.
2. Record each change: path, kind (create, edit, delete, rename), old content hash, old and new bytes.
3. Create an approval holding the command, the arguments and the recorded changes. It works once and
   expires after 10 minutes.
4. On approval, check every old hash again, and the hash of every file the command read. If one changed since,
   fail with `stale` and apply nothing.
5. Save the old bytes for undo, then apply the recorded changes. If one fails halfway, restore the rest.
6. Write the audit entry.

**Waiting never blocks.** The approval window is native but not modal for the core: the page and other calls
keep working while the owner decides. The core hands out the request, and gets the answer later by id.

**A crash never leaves half a change.** Each change set is first written to a history file in the app's state
folder, outside the folders that commands can reach, and flushed to disk. It is marked finished only after every
file is in place. On the next start, an unfinished one is rolled back. A file that matches neither the old nor
the new version was edited by someone else: leave it alone and report it.

**Files are replaced one at a time, whole.** Write the new bytes to a temporary file beside the target, check the
target's hash again, then swap it in. If a check fails partway, put back the files already changed.

**Undo survives a restart,** because it reads the same history files. They hold old file contents, so they stay
on this PC, are limited by count, size and age (30 days), and the owner can clear them.

**Undo is for agent changes.** The core keeps the last 20 applied agent change sets. The page's own saves never
push one out. Undo is refused with `stale` if a file changed since, and the message names the file.

**The history window** ("Agent changes" in the app window's title bar menu) lists those change sets and undoes any
one of them. Each history file of an agent's change also keeps who made it, the kind of each file change and the
new contents, so it can be shown after the files moved on. The window is native and not modal, is never on top of
an approval, and has no protocol message. It shows what the core gives it and reports what the owner asks.

## Rules that must not break

- **The page can't approve anything.** Approval happens in a native dialog outside the web page.
- **Agents can't approve anything.** There is no approve tool in MCP and no protocol message for it.
- **Files stay inside the app's folders.** Check after resolving the real path. Refuse every `..`, every
  symlink and junction below an app folder, UNC and device paths, alternate data streams and reserved names.
- **Only the app's own page can send commands.** Check the origin of every message. Other links open in
  the normal browser. Developer tools are off in release builds.
- **Text from an agent is data.** The dialog shows it as plain text, marks it as coming from the agent,
  and makes hidden or direction-changing characters visible.
- **Unsure means no.** An unknown risk, caller or service is refused.

Known limit: Blood is pre-alpha and its ownership checker has known gaps. Vessel limits what commands an
agent can call. It is not a sandbox for hostile native code. Say this in the README.

More known limits, also for the README:

- Another program of the same Windows user can probably click Approve by sending input to the window. An agent
  that also has shell access is such a program. Vessel protects what goes through the app, not the whole PC.
- `fetch`, images and scripts in the page can reach other sites unless the app sets a Content-Security-Policy.
  `vessel new` must create one.

- Another program can still change a file in the moment between its own last check and its replacement. Vessel
  keeps this moment as short as Blood's file API allows, but can't remove it.
- Hard links aren't detected, and file permissions and attributes aren't restored.
- Waiting approvals are lost on restart. The agent has to ask again.

## Agent access

`notes.exe --mcp` is a thin bridge. It speaks MCP over stdio and passes messages to the app that is already
running. If the app isn't running it says so. Only the running app touches files, and only one copy can run at a
time, because it holds a lock in the state folder.

- **Channel:** a loopback socket. Both ends prove they know a random secret, new at each start, which is stored in the
  state folder and never sent. So the state folder must be inside the owner's profile, such as `%LOCALAPPDATA%`.
- **Tools:** `notes.save` becomes the tool `notes-save`, with its JSON schema and risk. `vessel_status` is the only
  other tool. Nothing in MCP can approve, undo, clear history or show another agent's work.
- **Writes** return `needs_approval` with an id and a summary. `vessel_status` reports what became of it.
- **Leaving:** when an agent disconnects, its waiting changes are withdrawn.
- **Limits:** 8 connections, and 4 waiting calls per connection. Command calls: a burst of 300 and then 5 a second
  per connection, 600 and 10 a second over all of them. Over that the call isn't run and the reply says when to try
  again. Every command call counts, so a change can't be used to get round it; `vessel_status` doesn't. One poll
  answers agents for at most about 10 ms, so the page is never far behind.

## Logs

In the state folder, rotated by size: `audit.log` (changes, approvals, refused changes, the page's calls: 4 MiB and
4 older files), `audit-reads.log` (agents' reads) and `audit-refused.log` (agents' refused reads, unknown commands,
the first turned-away call of a run) with 1 MiB and 2 older files each. Nothing an agent can do by reading writes to
`audit.log`, so reads never push a change out of it.

Another program running as the same Windows user can read the secret and connect as an agent. It still can't
approve through the channel, but it could already change the owner's files directly.

The owner can list and undo single agent changes by id. That is not in the protocol either.

## Steps

| Step | Done when |
|---|---|
| 0. Compiler | `blood new`, `test` and `build` work on this PC |
| 1. Window | A window shows a React page, and a button calls Blood and shows the reply |
| 2. Core | Protocol, gate, overlay, approval, undo and audit log pass tests on a fake disk |
| 3. Agents | An MCP client lists tools, reads freely, and can't change a file without approval |
| 4. Link | The same notes app runs in a browser with an in-memory disk |
| 5. Tools | Typed commands, `vessel new`, `dev` and `build` |

Steps 1 and 2 don't depend on each other. Step 3 needs step 2. Step 4 needs the core only.

## Working rules for builders

- Stay inside the folder you were given. Ask the manager before changing another one or this file.
- Never open a window on the owner's desktop. GUI tests run in Windows Sandbox through `claude-box`.
- Never copy code from other projects. Vapor (`gcole14/Vapor`) has no licence, so don't read it for code.
- Write the failing test first for every rule in "Rules that must not break".
- One build at a time. This PC is short on memory and disk.
- Report what you ran and what it printed. "Should work" is not a result.
