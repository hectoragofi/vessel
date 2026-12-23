# Vessel

Vessel is a desktop app framework for [Blood](https://github.com/anomalyco/blood). The page is a web
page (React), the backend is Blood, and every app is also an MCP server: each backend command is a
tool an AI agent can use. An agent reads freely, but its changes are tried out first, and you approve
them in a window of the app's own.

![The notes app, with its approval window: claude wants to change 1 note](docs/images/real-window.png)

It is Windows only and early. Blood itself is pre-alpha. Read [Known limits](#known-limits) before
relying on it.

## Set it up with your AI agent

Paste this into Claude Code, Codex or another agent that can run commands on your Windows PC:

```text
Set up Vessel on this Windows PC and make my first app with it.

Read https://raw.githubusercontent.com/hectoragofi/vessel/main/docs/SETUP.md and follow it step by step.
Before you install anything, tell me what is missing and ask me. Don't approve your own changes in the
app: that's my job. When it works, open the app, connect yourself to it, and show me how approving and
undoing a change works.
```

It checks what you have, asks before installing the rest, and ends with a small to-do app that the agent
can use through MCP. [docs/SETUP.md](docs/SETUP.md) is what it follows.

## Set it up yourself

Steps 1 to 3 of [docs/SETUP.md](docs/SETUP.md) list the tools and how to get them, Blood for Windows
included. Then, in PowerShell, in this folder:

```powershell
blood pkg fetch                            # once: Blood's test package, from GitHub
blood build vessel_cli.main -o bin\vessel.exe
bin\vessel.exe doctor                      # says what is missing
$vessel = "$PWD\bin\vessel.exe"
cd ~\code                                  # any folder outside this one
& $vessel new my-list
cd my-list
& $vessel dev                              # the app, reloading as you edit
& $vessel build                            # dist\my-list.exe and dist\web
```

If `blood` isn't on your PATH, use its full path for the first two lines. The first install of the page's
packages needs the network.

![The page of the notes app, in its browser preview](docs/images/notes.png)

`examples/notes` is a bigger app: `bin\vessel.exe dev examples\notes`.

## Commands

| Command | What it does |
|---|---|
| `vessel new <name>` | A new app in the folder `<name>`, with its own copy of Vessel. Overwrites nothing |
| `vessel dev [folder]` | Runs the app with hot reload; rebuilds when Blood files change. Ctrl+C stops it |
| `vessel build [folder]` | `dist/<folder name>.exe` and `dist/web`. Keep them together |
| `vessel doctor` | Checks the tools. Installs nothing |
| `vessel gen <commands folder>` | The code joining commands to the page. `dev` and `build` run it |

`vessel dev` keeps its data in `%LOCALAPPDATA%\Vessel-dev\<name>`, apart from the installed app's,
and builds its program in `.vessel/`. Only that development build can load the page from a server or
open the developer tools; a released program has no switch for either.

## Commands in an app

```blood
@derive(vessel.Command)
pub fn add(text: str) -> Vec<Item>
    needs { vessel.ReadFiles, vessel.WriteFiles } fails { vessel.FileError } { ... }
```

The page calls `vessel.invoke("todo.add", { text })`, typed from the Blood code. An agent sees the
tool `todo-add`. Paths are inside the app's data folder.

A command that only needs `vessel.ReadFiles`, or nothing, is a `read`. Anything else is a `write`.
`@derive(vessel.Danger)` marks a command that needs approval even from the page.

## Approval

- The page's own calls run directly (except `danger` ones).
- An agent's write runs first on an overlay: it sees the real files, and its changes stay in memory.
- A native window shows who is asking and each change. The page and agents can't answer it.
- After a yes, Vessel applies the recorded changes; it doesn't run the command again. If a file the
  command read or would change is different by then, nothing is applied.
- An unanswered request expires after 10 minutes.
- "Undo last agent change" in the window's title bar menu takes back the newest one.

## Agent changes and undo

"Agent changes" in the same menu opens a window that lists what agents did, newest first: when, who,
what, and whether it can still be undone. Selecting one shows the same view of the files as the
approval window, from the contents recorded at the time. "Undo this change" takes back that one,
even if newer ones came after it, as long as its files haven't changed since. If one has, the window
says which, and nothing changes.

The history holds old and new file contents. It stays on the PC, keeps the last 20 changes for at
most 30 days, and "Clear history" deletes it. The page and agents can't open or answer this window.

## Limits on agents, and the logs

A connection can make 300 calls at once and then 5 a second; all connections together 600 and then
10 a second. So an agent can read a folder of a few hundred files at once; a larger one goes on at
5 a second after the first 300. A call over the limit isn't run, and the reply says when to try
again. While one agent floods the app, the others share the same total and can be told to wait too. The app also answers agents in slices of about 10 ms, so the page stays
responsive while one floods it.

The logs are in the app's state folder and are rotated by size, so they stay bounded:

| File | Holds | Size |
|---|---|---|
| `audit.log` | Changes, approvals, refused changes, and the page's own calls | 4 MiB, 4 older ones |
| `audit-reads.log` | Agents' reads | 1 MiB, 2 older ones |
| `audit-refused.log` | Agents' refused reads, unknown commands and the limit | 1 MiB, 2 older ones |

So no amount of reading can push a change or an approval out of the log.

## Connecting an agent

Start the app. Then give the agent this MCP server:

```json
{ "mcpServers": { "my-list": { "command": "C:\\full\\path\\to\\dist\\my-list.exe", "args": ["--mcp"] } } }
```

`my-list.exe --mcp` only passes messages to the running app. If the app isn't running, it says so.
For an app under `vessel dev`, use the command line that `vessel dev` prints.

## The two locks

A Blood function that may use the real file system could provide it to itself and slip past the
overlay. Two things prevent this, and both are needed:

1. A command's `needs` may only name Vessel's services, `vessel.ReadFiles` and `vessel.WriteFiles`.
   The derive refuses any other.
2. Commands live in their own package with `caps: []` and no FFI. The app's `main` is in another.

The compiler enforces both. `vessel gen`, and so `dev` and `build`, refuses a commands package that
lacks the second.

## Known limits

Safety:

- Vessel limits what commands an agent can call. **It is not a sandbox for hostile native code**, and
  Blood is pre-alpha with known gaps in its ownership checker.
- **An agent that can also run programs on your PC can get around it.** Another program of the same
  Windows user can edit the files directly, and can probably click Approve by sending input to the
  window. Vessel protects what goes through the app, not the whole PC.
- Such a program can also read the app's secret and connect as an agent. It still can't approve
  through that connection.
- The page is only kept from other sites by its Content-Security-Policy. `vessel new` creates one.
- Another program can change a file in the moment between Vessel's last check and its replacement.
- Hard links aren't detected. File permissions and attributes aren't restored.
- The hash used to detect changes is Blood's BLAKE3, which is unaudited.

Behaviour:

- The history window hasn't been tried with a screen reader speaking.
- The limits count calls, not their size. One very slow read still makes the page wait for it.
- Refused reads are only in their own log, where enough of them push out older ones.
- Waiting approvals are lost on restart; the agent has to ask again.
- Undo covers agent changes only. The last 20 are kept, for at most 30 days, and there is no redo.
- Changes by other programs don't tell the page.
- After you close the window the page has half a second to save; a slower save is lost.
- One copy of an app runs at a time.
- A request over 4 MiB is refused. An agent connection has limits: 8 at once, 4 waiting calls each.

Building commands (Blood 0.0.19):

- Only file services exist; commands can't use the network or start programs yet.
- List services one by one. Failures must be structs. Nested types need `@derive(std.Json)` without
  renames. Integers beyond 2^53-1 are refused, so send large ids as text.

Not there, or not tested:

- Windows only. There is no installer, signing or update mechanism, and the running-as-a-link
  (WebAssembly) version isn't built.
- The app has run on a real screen only on a clean Windows Server 2025 test machine so far.

## Updating an app

An app holds its own copy of Vessel in `vessel/`. To update, get the newer Vessel, rebuild
`vessel.exe`, run `vessel new update` in an empty temporary folder, replace the app's `vessel/` folder
with `update/vessel/`, and run `vessel build`.

## Licence

[MIT](LICENSE). `pkg/vessel_win/host/webview2/` holds Microsoft's WebView2 SDK files under
[their own licence](pkg/vessel_win/host/webview2/LICENSE.txt). `vessel new` copies both into your app's
`vessel/` folder; your own code is yours.

## Working on Vessel

The plan and rules are in [docs/PLAN.md](docs/PLAN.md), the toolchain in
[docs/TOOLCHAIN.md](docs/TOOLCHAIN.md). Tests of `new`, `build` and `dev`:
`node cli\tests\app.mjs <folder outside the repo> <folder with @modelcontextprotocol/sdk>`.
