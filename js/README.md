# @vessel/api

The page's side of Vessel. No runtime dependencies.

```ts
import { createClient, VesselError } from "@vessel/api";

type NoteInfo = { path: string; title: string; modified_ms: number };

// The command map: name -> arguments and result. A generator will write this from Blood code.
type Commands = {
  "notes.list": { args: Record<string, never>; value: NoteInfo[] };
  "notes.save": { args: { path: string; body: string }; value: NoteInfo };
};
// Optional second map: event name -> data.
type Events = { "notes.changed": { path?: string } };

const vessel = createClient<Commands, Events>();

const notes = await vessel.invoke("notes.list");
await vessel.invoke("notes.save", { path: "ideas.md", body: "Hello" }, { timeoutMs: 5000 });
const stop = vessel.on("notes.changed", (data) => console.log(data.path));
```

Rules for a command map:

- Use `type`, with `args` an object type. A command with no arguments uses `Record<string, never>`.
- `args` may be omitted when no field is required.

`invoke` rejects with `VesselError { code, message }`. Codes are the host codes in
`docs/PLAN.md`, plus `timeout`, `closed` and `no_host`, which only the client produces.
A `timeout` does not mean the command did not run. When the host sends `vessel.waiting` for a call
(it is waiting for the owner's approval), the client stops that call's timeout and waits for the reply.

## Transports

A transport is `{ send(text), subscribe(handler) -> remove, close?() }`.

- `webviewTransport()` (default) uses `window.chrome.webview`, strings both ways.
- `memoryTransport(handler)` answers in the page, for tests and previews. `emit()` sends events.

The page cannot approve an agent's action. There is no function or message for it.
