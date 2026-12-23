import { createClient } from "@vessel/api";
import { useEffect, useState } from "react";
// The names, arguments and results of your commands, made from the Blood code.
import type { Commands } from "./commands.gen";

type Item = Commands["todo.list"]["value"][number];

const vessel = createClient<Commands, { "vessel.changed": unknown }>();

export function App() {
  const [items, setItems] = useState<Item[]>([]);
  const [text, setText] = useState("");
  const [error, setError] = useState("");

  // Every command answers with the new list, or fails with a message.
  const show = (reply: Promise<Item[]>) =>
    reply.then(
      (next) => (setItems(next), setError(""), true),
      (problem: Error) => (setError(problem.message), false),
    );
  const load = () => show(vessel.invoke("todo.list"));

  useEffect(() => {
    void load();
    // Sent after the owner approves an agent's change.
    return vessel.on("vessel.changed", () => void load());
  }, []);

  const add = async () => {
    if (text.trim() && (await show(vessel.invoke("todo.add", { text })))) setText("");
  };
  const toggle = async (item: Item) => {
    const args = { number: item.number, text: item.text, done: !item.done };
    if (!(await show(vessel.invoke("todo.check", args)))) void load();
  };

  return (
    <main>
      <h1>{{title}}</h1>
      <form
        onSubmit={(event) => {
          event.preventDefault();
          void add();
        }}
      >
        <input aria-label="New item" placeholder="Add an item" value={text} onChange={(e) => setText(e.target.value)} />
        <button type="submit" disabled={!text.trim()}>
          Add
        </button>
      </form>
      {error && <p role="alert">{error}</p>}
      {items.length === 0 ? (
        <p className="empty">Nothing here yet.</p>
      ) : (
        <ul>
          {items.map((item) => (
            <li key={item.number}>
              <label>
                <input type="checkbox" checked={item.done} onChange={() => void toggle(item)} />
                <span className={item.done ? "done" : ""}>{item.text}</span>
              </label>
            </li>
          ))}
        </ul>
      )}
    </main>
  );
}
