// The command map is generated from the Blood code by `vessel gen`: see `commands.gen.ts`.
import type { Commands } from "./commands.gen";

export type { Commands };
export type NoteInfo = Commands["notes.list"]["value"][number];

/**
 * `vessel.changed` is sent as `{ paths: string[] }`, but typed `unknown` because the app checks it.
 * `vessel.closing` means the window was closed and there is a moment left to save.
 */
export type Events = { "vessel.changed": unknown; "vessel.closing": unknown };
