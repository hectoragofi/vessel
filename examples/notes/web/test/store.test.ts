import { createClient } from "@vessel/api";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import type { Commands, Events } from "../src/commands";
import { previewHost } from "../src/preview";
import { AUTOSAVE_MS, NotesStore, fileName } from "../src/store";

let host: ReturnType<typeof previewHost>;
let store: NotesStore;
const settle = () => vi.advanceTimersByTimeAsync(AUTOSAVE_MS + 10);
const doc = (path = "ideas.md") => store.getState().docs.get(path)!;
const disk = (path = "ideas.md") => host.controls.read(path);

beforeEach(async () => {
  vi.useFakeTimers();
  host = previewHost("");
  store = new NotesStore(createClient<Commands, Events>({ transport: host.transport }));
  await store.load();
});
afterEach(() => vi.useRealTimers());

describe("notes store", () => {
  it("opens the newest note and autosaves edits", async () => {
    expect(store.getState().selected).toBe("ideas.md");
    store.edit("ideas.md", "mine");
    expect(store.hasUnsaved()).toBe(true);
    await settle();
    expect(disk()).toBe("mine");
    expect(store.hasUnsaved()).toBe(false);
  });

  it("keeps the text when a save fails, and saves it on retry", async () => {
    host.controls.failSaves(true);
    store.edit("ideas.md", "mine");
    await settle();
    expect(doc()).toMatchObject({ text: "mine", error: "The disk is full." });
    host.controls.failSaves(false);
    await store.save("ideas.md");
    expect(doc().error).toBeNull();
    expect(disk()).toBe("mine");
  });

  it("shows an outside change to a clean note", async () => {
    host.controls.change("ideas.md", "agent");
    await settle();
    expect(doc()).toMatchObject({ text: "agent", updated: true, conflict: null });
  });

  it("never overwrites an outside change during unsaved edits", async () => {
    store.edit("ideas.md", "mine");
    host.controls.change("ideas.md", "agent");
    await settle();
    store.edit("ideas.md", "mine, more");
    await settle();
    await store.save("ideas.md");
    expect(disk()).toBe("agent");
    expect(doc()).toMatchObject({ text: "mine, more", conflict: { theirs: "agent" } });
  });

  it("opens the conflict panel on a stale save, when no event came", async () => {
    store.edit("ideas.md", "mine");
    host.controls.change("ideas.md", "silent", false);
    await settle();
    expect(disk()).toBe("silent");
    expect(doc().conflict).toMatchObject({ theirs: "silent" });
  });

  it.each(["keepMine", "useTheirs", "keepBoth"] as const)("resolves a conflict: %s", async (choice) => {
    store.edit("ideas.md", "mine");
    host.controls.change("ideas.md", "agent");
    await settle();
    await store[choice]("ideas.md");
    await settle();
    expect(disk()).toBe(choice === "keepMine" ? "mine" : "agent");
    expect(disk("ideas (my edits).md")).toBe(choice === "keepBoth" ? "mine" : null);
    expect(doc().conflict).toBeNull();
  });

  it("deletes and restores, including unsaved text", async () => {
    store.edit("ideas.md", "mine");
    await store.remove("ideas.md");
    expect(disk()).toBeNull();
    expect(store.getState().selected).toBe("groceries.md");
    await store.undoDelete();
    expect(disk()).toBe("mine");
    expect(store.getState().selected).toBe("ideas.md");
  });

  it("restores beside a newer file with the same name", async () => {
    await store.remove("ideas.md");
    host.controls.change("ideas.md", "newer");
    await store.undoDelete();
    expect(disk()).toBe("newer");
    expect(disk("ideas (restored).md")).toContain("# Ideas");
  });

  it("does not delete a change the owner has not seen", async () => {
    host.controls.change("ideas.md", "unseen", false);
    await store.remove("ideas.md");
    expect(disk()).toBe("unseen");
    expect(doc().conflict).toMatchObject({ theirs: "unseen" });
  });

  it("creates without overwriting, whatever the case of the name", async () => {
    await store.create("IDEAS");
    expect(store.getState().selected).toBe("IDEAS 2.md");
    expect(disk()).toContain("# Ideas");
  });

  it("saves without reading first, sending the last hash", async () => {
    const sent = vi.spyOn(host.transport, "send");
    store.edit("ideas.md", "one");
    await settle();
    store.edit("ideas.md", "two");
    await settle();
    const requests = sent.mock.calls.map(([text]) => JSON.parse(text));
    expect(requests.map((r) => r.cmd)).toEqual(["notes.save", "notes.list", "notes.save", "notes.list"]);
    expect(requests[2].args.base_hash).not.toBe(requests[0].args.base_hash);
    expect(disk()).toBe("two");
  });

  it("asks again if the file changes again before Keep mine", async () => {
    store.edit("ideas.md", "mine");
    host.controls.change("ideas.md", "first");
    await settle();
    host.controls.change("ideas.md", "second", false);
    await store.keepMine("ideas.md");
    expect(disk()).toBe("second");
    expect(doc().conflict).toMatchObject({ theirs: "second" });
  });

  it("opens the panel when the file was deleted, and can recreate it", async () => {
    store.edit("ideas.md", "mine");
    const { hash } = doc();
    await host.transport.send(
      JSON.stringify({ v: 1, id: "x", cmd: "notes.delete", args: { path: "ideas.md", base_hash: hash } }),
    );
    await settle();
    expect(doc().conflict).toEqual({ theirs: null, hash: null });
    await store.keepMine("ideas.md");
    expect(disk()).toBe("mine");
  });

  it("builds on its own save when the reply was lost", async () => {
    const send = host.transport.send.bind(host.transport);
    // The host writes, but the reply never reaches the page.
    const lost = vi.spyOn(host.transport, "send").mockImplementationOnce((text) => {
      send(text.replace(/"id":"[^"]+"/, '"id":"elsewhere"'));
    });
    store.edit("ideas.md", "one");
    await vi.advanceTimersByTimeAsync(31_000);
    expect(doc().error).toContain("No reply");
    store.edit("ideas.md", "one two");
    await settle();
    await settle();
    lost.mockRestore();
    expect(doc()).toMatchObject({ conflict: null, error: null });
    expect(disk()).toBe("one two");
  });

  it("re-reads only what the changed paths name", async () => {
    const sent = vi.spyOn(host.transport, "send");
    const commands = () => sent.mock.calls.map(([text]) => JSON.parse(text).cmd);
    for (const data of [null, {}, { paths: "ideas.md" }, { paths: [1, "", "../secret", "__proto__"] }]) {
      host.transport.emit("vessel.changed", data);
    }
    host.transport.emit("notes.changed", { path: "ideas.md" });
    await settle();
    expect(commands()).toEqual([]);
    host.transport.emit("vessel.changed", { paths: ["other.md"] });
    await settle();
    expect(commands()).toEqual(["notes.list"]);
    sent.mockClear();
    host.transport.emit("vessel.changed", { paths: ["IDEAS.md"] });
    await settle();
    expect(commands()).toEqual(["notes.list", "notes.read"]);
  });

  it("saves what is unsaved when the window closes", async () => {
    store.edit("ideas.md", "typed just before closing");
    host.transport.emit("vessel.closing", null);
    await vi.advanceTimersByTimeAsync(1);
    expect(disk()).toBe("typed just before closing");
  });

  it("keeps a conflicting edit as a copy when the window closes", async () => {
    store.edit("ideas.md", "mine");
    host.controls.change("ideas.md", "agent");
    await settle();
    host.transport.emit("vessel.closing", null);
    await vi.advanceTimersByTimeAsync(1);
    expect(disk()).toBe("agent");
    expect(disk("ideas (my edits).md")).toBe("mine");
  });

  it("makes safe file names", () => {
    expect(fileName("../a/b.md")).toBe("a b");
    expect(fileName("  ..  ")).toBe("Untitled");
    expect(fileName('x<>:"|?*y')).toBe("x y");
  });
});
