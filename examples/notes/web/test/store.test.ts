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

  it("notices a change that sent no event before it saves", async () => {
    store.edit("ideas.md", "mine");
    const emit = vi.spyOn(host.transport, "emit").mockImplementation(() => {});
    host.controls.change("ideas.md", "silent");
    emit.mockRestore();
    await settle();
    expect(disk()).toBe("silent");
    expect(doc().conflict).toEqual({ theirs: "silent" });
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
    const emit = vi.spyOn(host.transport, "emit").mockImplementation(() => {});
    host.controls.change("ideas.md", "unseen");
    emit.mockRestore();
    await store.remove("ideas.md");
    expect(disk()).toBe("unseen");
    expect(doc().conflict).toEqual({ theirs: "unseen" });
  });

  it("creates without overwriting, whatever the case of the name", async () => {
    await store.create("IDEAS");
    expect(store.getState().selected).toBe("IDEAS 2.md");
    expect(disk()).toContain("# Ideas");
  });

  it("makes safe file names", () => {
    expect(fileName("../a/b.md")).toBe("a b");
    expect(fileName("  ..  ")).toBe("Untitled");
    expect(fileName('x<>:"|?*y')).toBe("x y");
  });
});
