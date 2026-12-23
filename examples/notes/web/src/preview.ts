// The stand-in backend used in an ordinary browser. Nothing is written to disk.
import { VesselError, memoryTransport } from "@vessel/api";
import type { NoteInfo } from "./commands";

const HOUR = 3_600_000;

/** Stands in for the host's content hash (FNV-1a). */
function hashOf(body: string): string {
  let hash = 0x811c9dc5;
  for (let i = 0; i < body.length; i++) hash = Math.imul(hash ^ body.charCodeAt(i), 0x01000193);
  return (hash >>> 0).toString(16);
}

const SAMPLES: [path: string, hoursAgo: number, body: string][] = [
  [
    "ideas.md",
    0.2,
    "# Ideas\n\nThings to try when there is a free afternoon.\n\n- A window that remembers where you left it\n- Search that looks inside notes\n- Export a folder as one page\n",
  ],
  ["groceries.md", 5, "# Groceries\n\n- Oat milk\n- Lemons\n- Rye bread\n- Coffee beans\n"],
  [
    "meeting-notes.md",
    27,
    "# Meeting notes\n\nAgreed to ship the small version first.\nNext check is on Friday.\n",
  ],
  ["reading.md", 24 * 9, "# Reading list\n\nOne chapter a night is enough.\n"],
];

export function previewHost(search: string) {
  const files = new Map<string, { body: string; modified_ms: number }>();
  const now = Date.now();
  // ?state=empty, error or slow shows those states in a browser.
  let mode = new URLSearchParams(search).get("state");
  if (mode !== "empty") {
    for (const [path, hours, body] of SAMPLES) files.set(path, { body, modified_ms: now - hours * HOUR });
  }
  let failSaves = false;

  const info = (path: string): NoteInfo => {
    const file = files.get(path)!;
    const first = file.body.split("\n").find((line) => line.trim()) ?? "";
    const title = first.replace(/^#+\s*/, "").trim() || path.replace(/\.md$/i, "");
    return { path, title, modified_ms: file.modified_ms };
  };

  const transport = memoryTransport(async (command, args) => {
    if (mode === "slow") await new Promise((done) => setTimeout(done, 4000));
    const { path = "", body = "", base_hash = null } = args as { path?: string; body?: string; base_hash?: string | null };
    switch (command) {
      case "notes.list":
        if (mode === "error") {
          mode = null;
          throw new VesselError("failed", "The notes folder could not be read.");
        }
        return [...files.keys()].map(info);
      case "notes.read": {
        const file = files.get(path);
        if (!file) throw new VesselError("not_found", `${path} does not exist.`);
        return { path, body: file.body, hash: hashOf(file.body) };
      }
      case "notes.save": {
        if (failSaves) throw new VesselError("failed", "The disk is full.");
        const file = files.get(path);
        if ((file ? hashOf(file.body) : null) !== base_hash) {
          throw new VesselError("stale", `${path} changed since it was read.`);
        }
        files.set(path, { body, modified_ms: Date.now() });
        return { ...info(path), hash: hashOf(body) };
      }
      case "notes.delete": {
        const file = files.get(path);
        if (!file) throw new VesselError("not_found", `${path} does not exist.`);
        if (hashOf(file.body) !== base_hash) throw new VesselError("stale", `${path} changed since it was read.`);
        files.delete(path);
        return true;
      }
      default:
        throw new VesselError("unknown_command", `No command ${command}.`);
    }
  });

  /** For trying things from the console: what an agent or another program would do. */
  const controls = {
    change(path: string, body: string, notify = true) {
      files.set(path, { body, modified_ms: Date.now() });
      if (notify) transport.emit("vessel.changed", { paths: [path] });
    },
    failSaves(on: boolean) {
      failSaves = on;
    },
    read: (path: string) => files.get(path)?.body ?? null,
  };

  return { transport, controls };
}
