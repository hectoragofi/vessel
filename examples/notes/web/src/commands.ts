export type NoteInfo = { path: string; title: string; modified_ms: number };

/** The backend's commands. A generator will produce this from the Blood code. */
export type Commands = {
  "notes.list": { args: Record<string, never>; value: NoteInfo[] };
  "notes.read": { args: { path: string }; value: { path: string; body: string } };
  "notes.save": { args: { path: string; body: string }; value: NoteInfo };
  "notes.delete": { args: { path: string }; value: null };
};

/** The data is not relied on: any `notes.changed` makes the app re-read what it shows. */
export type Events = { "notes.changed": unknown };
