import type { Client } from "@vessel/api";
import type { Commands, Events, NoteInfo } from "./commands";

export interface Doc {
  path: string;
  phase: "loading" | "ready" | "unreadable" | "deleting";
  /** What the file held when last seen. `null`: there is no file. */
  base: string | null;
  /** What the editor shows. */
  text: string;
  saving: boolean;
  /** Why the last save or read failed. */
  error: string | null;
  /** A body that was sent but not confirmed, so it is recognised as ours later. */
  attempted: string | null;
  /** Set when the file and the editor both changed. `theirs: null`: the file was deleted. */
  conflict: { theirs: string | null } | null;
  /** The text was just replaced by a change from outside. */
  updated: boolean;
}

export interface Deleted {
  path: string;
  title: string;
  body: string;
}

export interface State {
  status: "loading" | "ready" | "error";
  loadError: string | null;
  notes: NoteInfo[];
  selected: string | null;
  docs: ReadonlyMap<string, Doc>;
  deleted: Deleted[];
  notice: string | null;
}

export const AUTOSAVE_MS = 700;

export const isUnsaved = (doc: Doc) => doc.phase === "ready" && (doc.conflict !== null || doc.text !== doc.base);

const reason = (error: unknown) => (error instanceof Error ? error.message : String(error));

/** Turns a typed name into a file name without folders or characters Windows refuses. */
export function fileName(name: string): string {
  const clean = name
    .replace(/[<>:"/\\|?*\u0000-\u001f]/g, " ")
    .replace(/\s+/g, " ")
    .replace(/\.md\s*$/i, "")
    .replace(/^[ .]+|[ .]+$/g, "")
    .slice(0, 80);
  return clean || "Untitled";
}

/** `stem.md`, or `stem 2.md` and so on if taken. Windows paths ignore case. */
function freePath(stem: string, notes: NoteInfo[]): string {
  const taken = new Set(notes.map((n) => n.path.toLowerCase()));
  let path = `${stem}.md`;
  for (let i = 2; taken.has(path.toLowerCase()); i++) path = `${stem} ${i}.md`;
  return path;
}

export class NotesStore {
  private state: State = {
    status: "loading",
    loadError: null,
    notes: [],
    selected: null,
    docs: new Map(),
    deleted: [],
    notice: null,
  };
  private listeners = new Set<() => void>();
  private timers = new Map<string, ReturnType<typeof setTimeout>>();
  /** One operation at a time per file, so a read never overtakes a save. */
  private queues = new Map<string, Promise<unknown>>();
  private listRequest = 0;
  private client: Client<Commands, Events>;

  constructor(client: Client<Commands, Events>) {
    this.client = client;
    client.on("notes.changed", () => void this.outsideChange());
  }

  subscribe = (listener: () => void) => {
    this.listeners.add(listener);
    return () => void this.listeners.delete(listener);
  };

  getState = () => this.state;

  private set(patch: Partial<State>) {
    this.state = { ...this.state, ...patch };
    for (const listener of this.listeners) listener();
  }

  private doc(path: string) {
    return this.state.docs.get(path);
  }

  private patch(path: string, patch: Partial<Doc>) {
    const doc = this.doc(path);
    if (doc) this.set({ docs: new Map(this.state.docs).set(path, { ...doc, ...patch }) });
  }

  private drop(path: string) {
    this.cancelTimer(path);
    const docs = new Map(this.state.docs);
    docs.delete(path);
    this.set({ docs });
  }

  private queue<T>(path: string, task: () => Promise<T>): Promise<T> {
    const next = (this.queues.get(path) ?? Promise.resolve()).then(task, task);
    this.queues.set(path, next.catch(() => {}));
    return next;
  }

  private cancelTimer(path: string) {
    clearTimeout(this.timers.get(path));
    this.timers.delete(path);
  }

  private schedule(path: string) {
    this.cancelTimer(path);
    this.timers.set(
      path,
      setTimeout(() => void this.save(path), AUTOSAVE_MS),
    );
  }

  private async refreshList(): Promise<NoteInfo[]> {
    const request = ++this.listRequest;
    const notes = await this.client.invoke("notes.list");
    notes.sort((a, b) => b.modified_ms - a.modified_ms || a.path.localeCompare(b.path));
    if (request === this.listRequest) this.set({ notes, status: "ready", loadError: null });
    return notes;
  }

  /** The file's content, or `null` if it is gone. */
  private async readDisk(path: string): Promise<string | null> {
    try {
      return (await this.client.invoke("notes.read", { path })).body;
    } catch (error) {
      const notes = await this.client.invoke("notes.list");
      if (notes.some((n) => n.path === path)) throw error;
      return null;
    }
  }

  async load() {
    this.set({ status: "loading", loadError: null });
    try {
      const notes = await this.refreshList();
      if (!this.state.selected && notes[0]) await this.select(notes[0].path);
    } catch (error) {
      this.set({ status: "error", loadError: reason(error) });
    }
  }

  async select(path: string): Promise<void> {
    const previous = this.state.selected;
    this.set({ selected: path });
    if (previous && previous !== path) {
      const doc = this.doc(previous);
      if (doc && !isUnsaved(doc)) this.drop(previous);
      else if (doc) {
        this.patch(previous, { updated: false });
        void this.save(previous);
      }
    }
    const doc = this.doc(path);
    if (doc && doc.phase !== "unreadable") return;
    this.set({
      docs: new Map(this.state.docs).set(path, {
        path,
        phase: "loading",
        base: null,
        text: "",
        saving: false,
        error: null,
        attempted: null,
        conflict: null,
        updated: false,
      }),
    });
    await this.queue(path, async () => {
      try {
        const { body } = await this.client.invoke("notes.read", { path });
        this.patch(path, { phase: "ready", base: body, text: body });
      } catch (error) {
        this.patch(path, { phase: "unreadable", error: reason(error) });
      }
    });
  }

  edit(path: string, text: string) {
    const doc = this.doc(path);
    if (!doc || doc.phase !== "ready") return;
    this.patch(path, { text, updated: false });
    if (!doc.conflict) this.schedule(path);
  }

  /** Saves unless the file changed under the editor; then it records a conflict. */
  save(path: string): Promise<void> {
    this.cancelTimer(path);
    return this.queue(path, async () => {
      const doc = this.doc(path);
      if (!doc || doc.phase !== "ready" || doc.conflict) return;
      if (doc.text === doc.base) return this.patch(path, { error: null });
      this.patch(path, { saving: true });
      let body: string | null = null;
      try {
        // Read first: notes.save has no precondition, so this is the guard against overwriting.
        const disk = await this.readDisk(path);
        const now = this.doc(path);
        if (!now) return;
        if (disk !== now.base && disk !== now.attempted) {
          if (disk === now.text) return this.patch(path, { base: disk, saving: false, error: null, attempted: null });
          return this.patch(path, { conflict: { theirs: disk }, saving: false, error: null });
        }
        body = now.text;
        await this.client.invoke("notes.save", { path, body });
        this.patch(path, { base: body, saving: false, error: null, attempted: null });
        if (this.doc(path)?.text !== body) this.schedule(path);
        await this.refreshList().catch(() => {});
      } catch (error) {
        this.patch(path, { saving: false, error: reason(error), ...(body !== null && { attempted: body }) });
      }
    });
  }

  async outsideChange() {
    try {
      await this.refreshList();
    } catch (error) {
      this.set({ notice: `Couldn't refresh the list. ${reason(error)}` });
    }
    await Promise.all([...this.state.docs.keys()].map((path) => this.sync(path)));
  }

  private sync(path: string) {
    return this.queue(path, async () => {
      if (this.doc(path)?.phase !== "ready") return;
      let disk: string | null;
      try {
        disk = await this.readDisk(path);
      } catch (error) {
        this.set({ notice: `Couldn't check ${path} for changes. ${reason(error)}` });
        return;
      }
      const doc = this.doc(path);
      if (!doc) return;
      if (disk === doc.text) return this.patch(path, { base: disk, conflict: null, error: null });
      if (disk === doc.base || (disk !== null && disk === doc.attempted)) {
        const wasConflict = doc.conflict !== null;
        this.patch(path, { base: disk, conflict: null });
        if (wasConflict) this.schedule(path);
        return;
      }
      if (!doc.conflict && doc.text === doc.base) {
        if (disk !== null) return this.patch(path, { base: disk, text: disk, updated: true });
        this.drop(path);
        this.set({ notice: `${path} was deleted outside this window.` });
        if (this.state.selected === path) await this.selectNear(0);
        return;
      }
      this.cancelTimer(path);
      this.patch(path, { conflict: { theirs: disk } });
    });
  }

  private async selectNear(index: number) {
    const next = this.state.notes[Math.min(index, this.state.notes.length - 1)];
    if (next) await this.select(next.path);
    else this.set({ selected: null });
  }

  /** The owner chose their own text over the file's. */
  async keepMine(path: string) {
    const conflict = this.doc(path)?.conflict;
    if (!conflict) return;
    this.patch(path, { base: conflict.theirs, conflict: null });
    await this.save(path);
  }

  /** The owner chose the file's version. */
  async useTheirs(path: string) {
    const conflict = this.doc(path)?.conflict;
    if (!conflict) return;
    if (conflict.theirs !== null) {
      this.patch(path, { base: conflict.theirs, text: conflict.theirs, conflict: null, error: null });
      return;
    }
    this.drop(path);
    await this.refreshList().catch(() => {});
    if (this.state.selected === path) await this.selectNear(0);
  }

  /** Saves the owner's text as a second note, then shows the file's version. */
  async keepBoth(path: string) {
    const doc = this.doc(path);
    if (!doc?.conflict) return;
    try {
      const copy = freePath(`${path.replace(/\.md$/i, "")} (my edits)`, await this.refreshList());
      await this.client.invoke("notes.save", { path: copy, body: doc.text });
      await this.useTheirs(path);
      await this.refreshList();
      this.set({ notice: `Your edits are in ${copy}.` });
    } catch (error) {
      this.set({ notice: `Couldn't save a copy. ${reason(error)}` });
    }
  }

  async create(name: string): Promise<boolean> {
    try {
      const stem = fileName(name);
      const path = freePath(stem, await this.refreshList());
      await this.client.invoke("notes.save", { path, body: `# ${stem}\n\n` });
      await this.refreshList();
      this.set({ notice: null });
      await this.select(path);
      return true;
    } catch (error) {
      this.set({ notice: `Couldn't create the note. ${reason(error)}` });
      return false;
    }
  }

  remove(path: string): Promise<void> {
    this.cancelTimer(path);
    return this.queue(path, async () => {
      const before = this.doc(path);
      if (before?.conflict) return;
      const index = this.state.notes.findIndex((n) => n.path === path);
      const title = this.state.notes[index]?.title ?? path;
      if (before?.phase === "ready") this.patch(path, { phase: "deleting" });
      try {
        const disk = await this.readDisk(path);
        // A change the owner has not seen must not be deleted with the note.
        if (before?.phase === "ready" && disk !== before.base && disk !== before.text) {
          this.patch(path, { phase: "ready", conflict: { theirs: disk } });
          return;
        }
        const body = before?.phase === "ready" ? before.text : disk;
        if (disk !== null) await this.client.invoke("notes.delete", { path });
        this.drop(path);
        this.set({
          notes: this.state.notes.filter((n) => n.path !== path),
          deleted: body === null ? this.state.deleted : [...this.state.deleted, { path, title, body }],
          notice: null,
        });
        await this.refreshList().catch(() => {});
        if (this.state.selected === path) await this.selectNear(index);
      } catch (error) {
        if (before?.phase === "ready") {
          this.patch(path, { phase: "ready" });
          if (before.text !== before.base) this.schedule(path);
        }
        this.set({ notice: `Couldn't delete ${title}. ${reason(error)}` });
      }
    });
  }

  async undoDelete() {
    const last = this.state.deleted.at(-1);
    if (!last) return;
    this.set({ deleted: this.state.deleted.slice(0, -1) });
    try {
      const notes = await this.refreshList();
      const taken = notes.some((n) => n.path.toLowerCase() === last.path.toLowerCase());
      // Something new has the old name: restore beside it, never over it.
      const path = taken ? freePath(`${last.path.replace(/\.md$/i, "")} (restored)`, notes) : last.path;
      await this.client.invoke("notes.save", { path, body: last.body });
      await this.refreshList();
      this.set({ notice: null });
      await this.select(path);
    } catch (error) {
      this.set({
        deleted: [...this.state.deleted, last],
        notice: `Couldn't restore ${last.title}. ${reason(error)}`,
      });
    }
  }

  dismissNotice() {
    if (this.state.notice) this.set({ notice: null });
    else this.set({ deleted: [] });
  }

  /** Saves everything now, for when the window is hidden or closing. */
  flush() {
    for (const doc of this.state.docs.values()) if (isUnsaved(doc)) void this.save(doc.path);
  }

  hasUnsaved() {
    return [...this.state.docs.values()].some(isUnsaved);
  }
}
