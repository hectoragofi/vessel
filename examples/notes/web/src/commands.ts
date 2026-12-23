export type NoteInfo = { path: string; title: string; modified_ms: number };

/** The backend's commands. A generator will produce this from the Blood code. */
export type Commands = {
  "notes.list": { args: Record<string, never>; value: NoteInfo[] };
  "notes.read": { args: { path: string }; value: { path: string; body: string; hash: string } };
  /** `base_hash` is the hash last read, or `null` for a new note. A mismatch fails with `stale`. */
  "notes.save": {
    args: { path: string; body: string; base_hash: string | null };
    value: NoteInfo & { hash: string };
  };
  "notes.delete": { args: { path: string }; value: null };
};

/** Sent as `{ paths: string[] }`, but typed `unknown` because the app checks it. */
export type Events = { "vessel.changed": unknown };
