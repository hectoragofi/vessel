# {{title}}

A desktop app made with [Vessel](vessel/): a web page (React) in front, [Blood](https://github.com/anomalyco/blood)
behind. Windows only, and both Blood and Vessel are early software.

`vessel` below means the `vessel.exe` you made this app with. Type its full path if it isn't on your
PATH.

```powershell
vessel dev      # run it, and reload as you edit
vessel build    # make dist\{{name}}.exe (keep the web folder beside it)
vessel doctor   # check the tools it needs
blood test commands
```

## What is where

| Path | What it is |
|---|---|
| `commands/todo.blood` | What the app can do. The page calls these, and so can an AI agent |
| `web/src/App.tsx` | The page |
| `app/main.blood` | The window's title and the app's folders |
| `vessel/` | Vessel itself. Leave it alone |
| `web/src/commands.gen.ts`, `commands/vessel_gen.blood` | Written by `vessel`. Don't edit |

To add a command, write a `pub fn` in `commands/` with `@derive(vessel.Command)` above it, as the
others have. `vessel dev` then makes its TypeScript type, and you can call
`vessel.invoke("todo.<name>", ...)` from the page.

The installed app keeps `todo.md` in `Documents\Vessel {{title}}`. `vessel dev` uses a separate
folder and says where it is when it starts.

## Connect an AI agent

Start the app, then give your agent this MCP server:

```json
{ "mcpServers": { "{{name}}": { "command": "C:\\full\\path\\to\\dist\\{{name}}.exe", "args": ["--mcp"] } } }
```

It can read the list. A change waits until you approve it in a window the page and the agent can't
reach. An agent that can also run commands on your PC can get around this: Vessel only guards what
goes through the app.

## Updating Vessel

The app has its own copy of Vessel in `vessel/`, so it builds without the Vessel folder. To update,
get the newer Vessel, run `vessel new update` in an empty temporary folder, replace this app's
`vessel/` folder with `update/vessel/`, and run `vessel build`. If it fails, check what changed in
the new Vessel's notes.
