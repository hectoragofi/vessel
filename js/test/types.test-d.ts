// Checked by `pnpm typecheck` only, never run. Each @ts-expect-error fails the
// check if the line below it starts to compile.
import { createClient, type ErrorCode, VesselError } from "../src/index.js";

type Note = { path: string; body: string };
type Commands = {
  "notes.list": { args: Record<string, never>; value: Note[] };
  "notes.save": { args: { path: string; body: string }; value: Note };
};
type Events = { "notes.changed": { path: string } };

const client = createClient<Commands, Events>();

export async function typeTests(): Promise<void> {
  const note: Note = await client.invoke("notes.save", { path: "a.md", body: "" });
  const list: Note[] = await client.invoke("notes.list");
  await client.invoke("notes.list", {});
  await client.invoke("notes.list", {}, { timeoutMs: 1 });

  // @ts-expect-error unknown command
  await client.invoke("notes.savee", { path: "a.md", body: "" });
  // @ts-expect-error missing arguments
  await client.invoke("notes.save");
  // @ts-expect-error missing field
  await client.invoke("notes.save", { path: "a.md" });
  // @ts-expect-error wrong field type
  await client.invoke("notes.save", { path: 1, body: "" });
  // @ts-expect-error extra field
  await client.invoke("notes.save", { path: "a.md", body: "", extra: 1 });
  // @ts-expect-error arguments for a command that takes none
  await client.invoke("notes.list", { path: "a.md" });
  // @ts-expect-error wrong result type
  const wrong: string = await client.invoke("notes.save", { path: "a.md", body: "" });
  // @ts-expect-error a list is not one note
  const one: Note = await client.invoke("notes.list");

  client.on("notes.changed", (data) => {
    const path: string = data.path;
    // @ts-expect-error wrong event data
    const n: number = data.path;
    void [path, n];
  });
  // @ts-expect-error unknown event
  client.on("notes.gone", () => {});

  // @ts-expect-error without a command map there are no commands
  await createClient().invoke("anything", {});

  // @ts-expect-error there is no approve function
  client.approve("id");

  const code: ErrorCode = new VesselError("timeout", "").code;
  // @ts-expect-error not a code
  new VesselError("nope", "");
  void [note, list, wrong, one, code];
}
