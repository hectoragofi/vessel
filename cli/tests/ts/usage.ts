// Type-checks the generated command map against js/. It is never run.
import { createClient, memoryTransport } from "./js/index.js";
import type { Commands } from "./commands.js";

const vessel = createClient<Commands>({ transport: memoryTransport(() => undefined as never) });

export async function good(): Promise<void> {
  const saved = await vessel.invoke("notes.save", { path: "a.md", body: "hi", base_hash: null });
  const size: number = saved.size;
  const maybe: string | null = saved.maybe;
  const rank: number | undefined = saved.items[0]?.rank;
  if (typeof saved.kind !== "string") {
    const tag: string = saved.kind.Tagged.tag;
    void tag;
  }
  const none: null = await vessel.invoke("notes.wipe", { path: "a.md" });
  const pong: boolean = await vessel.invoke("notes.ping");
  await vessel.invoke("notes.__proto__");
  await vessel.invoke("notes.Note.open", {});
  const from: string = await vessel.invoke("notes.match", { from: "x" });
  const n: number = await vessel.invoke("notes.constructor", { toString: 1 });
  void [size, maybe, rank, none, pong, from, n];
}

export async function bad(): Promise<void> {
  // @ts-expect-error unknown command
  await vessel.invoke("notes.nope");
  // @ts-expect-error missing field
  await vessel.invoke("notes.save", { path: "a.md", body: "hi" });
  // @ts-expect-error wrong type
  await vessel.invoke("notes.load", { path: 1 });
  // @ts-expect-error extra field
  await vessel.invoke("notes.load", { path: "a", x: 1 });
  // @ts-expect-error args required
  await vessel.invoke("notes.load");
  // @ts-expect-error no arguments taken
  await vessel.invoke("notes.ping", { x: 1 });
  // @ts-expect-error wrong result type
  const s: string = await vessel.invoke("notes.ping");
  void s;
}
