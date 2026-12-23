// The stand-in backend used in an ordinary browser. Nothing is written to disk.
import { VesselError, memoryTransport } from "@vessel/api";
import type { NoteInfo } from "./commands";

const HOUR = 3_600_000;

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
    const { path = "", body = "" } = args as { path?: string; body?: string };
    switch (command) {
      case "notes.list":
        if (mode === "error") {
          mode = null;
          throw new VesselError("failed", "The notes folder could not be read.");
        }
        return [...files.keys()].map(info);
      case "notes.read": {
        const file = files.get(path);
        if (!file) throw new VesselError("failed", `${path} does not exist.`);
        return { path, body: file.body };
      }
      case "notes.save":
        if (failSaves) throw new VesselError("failed", "The disk is full.");
        files.set(path, { body, modified_ms: Date.now() });
        return info(path);
      case "notes.delete":
        if (!files.delete(path)) throw new VesselError("failed", `${path} does not exist.`);
        return null;
      default:
        throw new VesselError("unknown_command", `No command ${command}.`);
    }
  });

  /** For trying things from the console: what an agent or another program would do. */
  const controls = {
    change(path: string, body: string) {
      files.set(path, { body, modified_ms: Date.now() });
      transport.emit("notes.changed", { path });
    },
    failSaves(on: boolean) {
      failSaves = on;
    },
    read: (path: string) => files.get(path)?.body ?? null,
  };

  return { transport, controls };
}
