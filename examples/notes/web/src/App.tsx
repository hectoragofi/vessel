import { useEffect, useRef, useState, useSyncExternalStore, type KeyboardEvent } from "react";
import type { NoteInfo } from "./commands";
import { isUnsaved, type Doc, type NotesStore } from "./store";

const time = new Intl.DateTimeFormat(undefined, { hour: "2-digit", minute: "2-digit" });
const day = new Intl.DateTimeFormat(undefined, { day: "numeric", month: "short" });

function when(ms: number) {
  return new Date(ms).toDateString() === new Date().toDateString() ? time.format(ms) : day.format(ms);
}

const Icon = ({ d }: { d: string }) => (
  <svg viewBox="0 0 20 20" width="18" height="18" aria-hidden="true">
    <path d={d} fill="none" stroke="currentColor" strokeWidth="1.6" strokeLinecap="round" strokeLinejoin="round" />
  </svg>
);
const PLUS = "M10 4v12M4 10h12";
const TRASH = "M4 6h12M8 6V4.5h4V6M6 6l.6 10h6.8L14 6";
const BACK = "M12 4l-6 6 6 6";
const CLOSE = "M5 5l10 10M15 5L5 15";

export function App({ store, preview }: { store: NotesStore; preview: boolean }) {
  const state = useSyncExternalStore(store.subscribe, store.getState);
  const doc = state.selected ? state.docs.get(state.selected) : undefined;
  const note = state.notes.find((n) => n.path === state.selected);
  const [naming, setNaming] = useState(false);
  // Only matters in a narrow window, which shows one pane at a time.
  const [view, setView] = useState<"list" | "editor">("list");
  const list = useRef<HTMLUListElement>(null);
  const editor = useRef<HTMLTextAreaElement>(null);
  const newButton = useRef<HTMLButtonElement>(null);
  const undoButton = useRef<HTMLButtonElement>(null);
  const focusEditor = useRef(false);

  const focusList = () => {
    setView("list");
    requestAnimationFrame(() => {
      const current = list.current?.querySelector<HTMLElement>('[aria-current="true"]');
      (current ?? newButton.current)?.focus();
    });
  };

  const open = (path: string, intoEditor: boolean) => {
    setView("editor");
    focusEditor.current = intoEditor;
    void store.select(path);
  };

  // Runs after the note has loaded, which is when the field can take focus.
  useEffect(() => {
    if (focusEditor.current && doc?.phase === "ready" && editor.current) {
      focusEditor.current = false;
      editor.current.focus();
      editor.current.setSelectionRange(doc.text.length, doc.text.length);
    }
  });

  const remove = async (path: string) => {
    await store.remove(path);
    if (store.getState().deleted.at(-1)?.path !== path) return;
    setView("list");
    requestAnimationFrame(() => undoButton.current?.focus());
  };

  const create = async (name: string) => {
    if (!(await store.create(name))) return;
    setNaming(false);
    setView("editor");
    focusEditor.current = true;
  };

  useEffect(() => {
    const onKey = (event: globalThis.KeyboardEvent) => {
      if (!(event.ctrlKey || event.metaKey) || event.altKey) return;
      const key = event.key.toLowerCase();
      if (key === "s") {
        event.preventDefault();
        const selected = store.getState().selected;
        if (selected) void store.save(selected);
      } else if (key === "n") {
        event.preventDefault();
        setView("list");
        setNaming(true);
      }
    };
    addEventListener("keydown", onKey);
    return () => removeEventListener("keydown", onKey);
  }, [store]);

  const listKeys = (event: KeyboardEvent<HTMLUListElement>) => {
    const items = [...event.currentTarget.querySelectorAll<HTMLButtonElement>("button")];
    const at = items.indexOf(event.target as HTMLButtonElement);
    const to = { ArrowDown: at + 1, ArrowUp: at - 1, Home: 0, End: items.length - 1 }[event.key];
    if (to !== undefined) {
      event.preventDefault();
      items[to]?.focus();
    } else if (event.key === "Delete" && state.notes[at]) {
      event.preventDefault();
      void remove(state.notes[at].path);
    }
  };

  const empty = state.status === "ready" && state.notes.length === 0;
  const lastDeleted = state.deleted.at(-1);
  // One tab stop for the whole list; arrows move inside it.
  const tabStop = state.notes.some((n) => n.path === state.selected) ? state.selected : state.notes[0]?.path;

  return (
    <div className="app" data-view={view}>
      <nav className="sidebar" aria-label="Notes">
        <header className="bar">
          {naming ? (
            <NameForm
              onSubmit={create}
              onCancel={() => {
                setNaming(false);
                requestAnimationFrame(() => newButton.current?.focus());
              }}
            />
          ) : (
            <>
              <h1>Notes</h1>
              <button
                ref={newButton}
                className="icon push"
                onClick={() => setNaming(true)}
                disabled={state.status !== "ready"}
                aria-label="New note"
                title="New note (Ctrl+N)"
              >
                <Icon d={PLUS} />
              </button>
            </>
          )}
        </header>

        <div className="scroll">
          {state.status === "loading" && (
            <div className="skeleton" role="status" aria-label="Loading notes">
              <i /> <i /> <i />
            </div>
          )}
          {state.status === "error" && (
            <div className="empty" role="alert">
              <strong>Couldn't load your notes</strong>
              <p>{state.loadError}</p>
              <button className="button" onClick={() => void store.load()}>
                Try again
              </button>
            </div>
          )}
          {empty && (
            <div className="empty">
              <strong>No notes yet</strong>
              <p>Each note is a plain Markdown file in this app's folder.</p>
              <button className="button primary" onClick={() => setNaming(true)}>
                New note
              </button>
            </div>
          )}
          {state.status === "ready" && (
            <ul ref={list} onKeyDown={listKeys}>
              {state.notes.map((n) => (
                <Item
                  key={n.path}
                  note={n}
                  doc={state.docs.get(n.path)}
                  current={n.path === state.selected}
                  tabStop={n.path === tabStop}
                  onOpen={(keyboard) => open(n.path, keyboard)}
                />
              ))}
            </ul>
          )}
        </div>

        {preview && (
          <p className="preview">
            <strong>Browser preview.</strong> Sample notes, kept in memory until you reload.
          </p>
        )}
      </nav>

      <main className="editor" onKeyDown={(e) => e.key === "Escape" && focusList()}>
        <header className="bar">
          <button className="icon back" onClick={focusList} aria-label="Back to notes">
            <Icon d={BACK} />
          </button>
          {doc && (
            <>
              <div className="heading">
                <h2>{note?.title ?? doc.path}</h2>
                <span>{doc.path}</span>
              </div>
              <Status doc={doc} />
              <button
                className="icon"
                onClick={() => void remove(doc.path)}
                disabled={doc.conflict !== null || doc.phase === "loading" || doc.phase === "deleting"}
                aria-label="Delete note"
                title={doc.conflict ? "Choose a version before deleting" : "Delete note"}
              >
                <Icon d={TRASH} />
              </button>
            </>
          )}
        </header>

        {!doc ? (
          state.status === "ready" && <p className="nothing">{empty ? "Your notes will open here." : "No note open."}</p>
        ) : doc.phase === "unreadable" ? (
          <div className="empty" role="alert">
            <strong>Couldn't open this note</strong>
            <p>{doc.error}</p>
            <button className="button" onClick={() => void store.select(doc.path)}>
              Try again
            </button>
          </div>
        ) : (
          <textarea
            // A new field per note, so undo history never crosses notes.
            key={doc.path}
            ref={editor}
            value={doc.text}
            readOnly={doc.phase !== "ready"}
            aria-label={`Text of ${doc.path}`}
            aria-busy={doc.phase === "loading"}
            spellCheck
            onChange={(e) => store.edit(doc.path, e.target.value)}
          />
        )}

        {doc?.conflict ? (
          <Conflict doc={doc} store={store} />
        ) : (
          doc?.phase === "ready" &&
          doc.error && (
            <section className="dock" role="alert">
              <div>
                <strong>Your changes aren't saved</strong>
                <p>{doc.error} Your text is still here.</p>
              </div>
              <div className="actions">
                <button className="button primary" onClick={() => void store.save(doc.path)}>
                  Try again
                </button>
              </div>
            </section>
          )
        )}
      </main>

      <div className={preview ? "toasts above" : "toasts"} aria-live="polite">
        {(state.notice || lastDeleted) && (
          <div className="toast">
            <span>{state.notice ?? `Deleted “${lastDeleted!.title}”`}</span>
            {!state.notice && (
              <button ref={undoButton} className="button" onClick={() => void store.undoDelete()}>
                Undo
              </button>
            )}
            <button className="icon" onClick={() => store.dismissNotice()} aria-label="Dismiss">
              <Icon d={CLOSE} />
            </button>
          </div>
        )}
      </div>
    </div>
  );
}

function NameForm({ onSubmit, onCancel }: { onSubmit(name: string): Promise<void>; onCancel(): void }) {
  const [name, setName] = useState("");
  const [busy, setBusy] = useState(false);
  return (
    <form
      className="name"
      onSubmit={async (event) => {
        event.preventDefault();
        if (busy) return;
        setBusy(true);
        await onSubmit(name);
        setBusy(false);
      }}
      onKeyDown={(e) => e.key === "Escape" && onCancel()}
    >
      <input autoFocus value={name} onChange={(e) => setName(e.target.value)} placeholder="Name" aria-label="Note name" />
      <button className="button primary" type="submit" disabled={busy}>
        Create
      </button>
      <button className="icon" type="button" onClick={onCancel} aria-label="Cancel">
        <Icon d={CLOSE} />
      </button>
    </form>
  );
}

function Item(props: {
  note: NoteInfo;
  doc: Doc | undefined;
  current: boolean;
  tabStop: boolean;
  onOpen(keyboard: boolean): void;
}) {
  const { note, doc } = props;
  const mark = doc?.conflict ? "File changed" : doc?.error ? "Not saved" : doc && isUnsaved(doc) ? "Edited" : null;
  return (
    <li>
      <button
        className="item"
        aria-current={props.current}
        tabIndex={props.tabStop ? 0 : -1}
        // A click with detail 0 came from the keyboard.
        onClick={(e) => props.onOpen(e.detail === 0)}
      >
        <span className="title">{note.title}</span>
        <span className="meta">
          <time>{when(note.modified_ms)}</time>
          <span className={mark && mark !== "Edited" ? "mark warn" : "mark"}>{mark ?? note.path}</span>
        </span>
      </button>
    </li>
  );
}

function Status({ doc }: { doc: Doc }) {
  const [text, warn] = doc.conflict
    ? ["File changed", true]
    : doc.error
      ? ["Not saved", true]
      : doc.phase !== "ready"
        ? ["", false]
        : doc.saving
          ? ["Saving…", false]
          : doc.text !== doc.base
            ? ["Edited", false]
            : doc.updated
              ? ["Updated", false]
              : ["Saved", false];
  return (
    <span className={warn ? "status warn" : "status"} data-testid="status">
      {text}
    </span>
  );
}

function Conflict({ doc, store }: { doc: Doc; store: NotesStore }) {
  const theirs = doc.conflict!.theirs;
  return (
    <section className="dock" role="alert">
      <div>
        <strong>{theirs === null ? "This file was deleted elsewhere" : "This file changed elsewhere"}</strong>
        <p>Your unsaved text is above. Nothing is overwritten until you choose.</p>
      </div>
      {theirs !== null && (
        <details>
          <summary>Show the new version</summary>
          <pre tabIndex={0}>{theirs}</pre>
        </details>
      )}
      <div className="actions">
        <button className="button primary" onClick={() => void store.keepMine(doc.path)}>
          Keep mine
        </button>
        {theirs !== null && (
          <button className="button" onClick={() => void store.keepBoth(doc.path)}>
            Keep both
          </button>
        )}
        <button className="button" onClick={() => void store.useTheirs(doc.path)}>
          {theirs === null ? "Discard mine" : "Use new version"}
        </button>
      </div>
    </section>
  );
}
