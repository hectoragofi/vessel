import { afterEach, describe, expect, it, vi } from "vitest";
import {
  MAX_REQUEST_BYTES,
  VesselError,
  createClient,
  hasWebviewHost,
  memoryTransport,
  webviewTransport,
  type Transport,
} from "../src/index.js";

type Commands = {
  echo: { args: { n: number }; value: number };
  big: { args: { body: string }; value: null };
  __proto__x: { args: Record<string, never>; value: unknown };
};

/** A transport the test drives by hand. */
function wire() {
  const sent: { v: number; id: string; cmd: string; args: unknown }[] = [];
  let handler: ((text: string) => void) | undefined;
  const transport: Transport & { closed: boolean } = {
    closed: false,
    send: (text) => void sent.push(JSON.parse(text)),
    subscribe: (h) => {
      handler = h;
      return () => (handler = undefined);
    },
    close() {
      this.closed = true;
    },
  };
  const raw = (text: string) => handler?.(text);
  const push = (message: unknown) => raw(JSON.stringify(message));
  const ok = (index: number, value: unknown) => push({ v: 1, id: sent[index]!.id, ok: true, value });
  return { transport, sent, raw, push, ok };
}

function setup(options: { timeoutMs?: number } = {}) {
  const w = wire();
  const errors: unknown[] = [];
  const client = createClient<Commands>({ transport: w.transport, onError: (e) => errors.push(e), ...options });
  return { ...w, client, errors };
}

const codeOf = (promise: Promise<unknown>) =>
  promise.then(
    () => "resolved",
    (error: unknown) => (error instanceof VesselError ? error.code : error),
  );

afterEach(() => {
  vi.useRealTimers();
  vi.unstubAllGlobals();
});

describe("requests and replies", () => {
  it("sends a version 1 request with no caller", () => {
    const { client, sent } = setup();
    void client.invoke("echo", { n: 1 });
    expect(Object.keys(sent[0]!).sort()).toEqual(["args", "cmd", "id", "v"]);
    expect(sent[0]).toMatchObject({ v: 1, cmd: "echo", args: { n: 1 } });
  });

  it("sends {} when arguments are left out", () => {
    const { client, sent } = setup();
    void client.invoke("__proto__x");
    expect(sent[0]!.args).toEqual({});
  });

  it("matches replies in any order", async () => {
    const { client, ok } = setup();
    const calls = [1, 2, 3].map((n) => client.invoke("echo", { n }));
    ok(2, 30);
    ok(0, 10);
    ok(1, 20);
    expect(await Promise.all(calls)).toEqual([10, 20, 30]);
  });

  it("ignores duplicate and unknown ids", async () => {
    const { client, ok, push, errors } = setup();
    const call = client.invoke("echo", { n: 1 });
    push({ v: 1, id: "nobody", ok: true, value: 9 });
    push({ v: 1, id: "__proto__", ok: true, value: 9 });
    ok(0, 1);
    ok(0, 2);
    expect(await call).toBe(1);
    expect(errors).toEqual([]);
  });

  it("uses different ids in different clients", () => {
    const a = setup();
    const b = setup();
    void a.client.invoke("echo", { n: 1 });
    void b.client.invoke("echo", { n: 1 });
    expect(a.sent[0]!.id).not.toBe(b.sent[0]!.id);
  });

  it.each(["not json", "", "null", "5", '"x"', "[]", "{}", '{"v":1}', '{"v":2,"event":"e","data":1}'])(
    "survives the message %j",
    async (text) => {
      const { client, raw, ok, errors } = setup();
      const call = client.invoke("echo", { n: 1 });
      raw(text);
      ok(0, 1);
      expect(await call).toBe(1);
      expect(errors).toHaveLength(1);
    },
  );

  it("rejects a reply with the wrong version", async () => {
    const { client, sent, push } = setup();
    const call = codeOf(client.invoke("echo", { n: 1 }));
    push({ v: 2, id: sent[0]!.id, ok: true, value: 1 });
    expect(await call).toBe("failed");
  });

  it.each([
    [{ ok: true }, "failed"],
    [{ ok: "yes", value: 1 }, "failed"],
    [{ ok: false }, "failed"],
    [{ ok: false, error: { code: "made_up", message: "m" } }, "failed"],
    [{ ok: false, error: { code: "timeout", message: "m" } }, "failed"],
  ])("handles the bad reply %j", async (reply, code) => {
    const { client, sent, push } = setup();
    const call = codeOf(client.invoke("echo", { n: 1 }));
    push({ v: 1, id: sent[0]!.id, ...reply });
    expect(await call).toBe(code);
  });

  it.each([
    "bad_request",
    "unknown_command",
    "bad_args",
    "denied",
    "needs_approval",
    "stale",
    "outside_scope",
    "not_found",
    "failed",
    "too_large",
  ])("passes on the host code %s", async (code) => {
    const { client, sent, push } = setup();
    const call = client.invoke("echo", { n: 1 });
    push({ v: 1, id: sent[0]!.id, ok: false, error: { code, message: "why" } });
    await expect(call).rejects.toMatchObject({ name: "VesselError", code, message: "why" });
  });
});

describe("timeouts, closing and limits", () => {
  it("times out, then ignores the late reply", async () => {
    vi.useFakeTimers();
    const { client, ok, errors } = setup({ timeoutMs: 100 });
    const call = codeOf(client.invoke("echo", { n: 1 }));
    await vi.advanceTimersByTimeAsync(100);
    expect(await call).toBe("timeout");
    ok(0, 1);
    expect(errors).toEqual([]);
  });

  it("lets one call wait longer, or forever", async () => {
    vi.useFakeTimers();
    const { client, ok } = setup({ timeoutMs: 100 });
    const longer = client.invoke("echo", { n: 1 }, { timeoutMs: 1000 });
    const forever = client.invoke("echo", { n: 2 }, { timeoutMs: Infinity });
    await vi.advanceTimersByTimeAsync(999);
    ok(0, 1);
    ok(1, 2);
    expect(await Promise.all([longer, forever])).toEqual([1, 2]);
    expect(vi.getTimerCount()).toBe(0);
  });

  it("close() rejects every waiting call, once, and leaves no timers", async () => {
    vi.useFakeTimers();
    const { client, transport, sent } = setup();
    const calls = [codeOf(client.invoke("echo", { n: 1 })), codeOf(client.invoke("echo", { n: 2 }))];
    client.close();
    client.close();
    expect(await Promise.all(calls)).toEqual(["closed", "closed"]);
    expect(transport.closed).toBe(true);
    expect(vi.getTimerCount()).toBe(0);
    expect(await codeOf(client.invoke("echo", { n: 3 }))).toBe("closed");
    expect(sent).toHaveLength(2);
  });

  it("refuses a request over 4 MiB without sending it", async () => {
    const { client, sent } = setup();
    expect(await codeOf(client.invoke("big", { body: "a".repeat(MAX_REQUEST_BYTES) }))).toBe("too_large");
    // Under 4 Mi characters but over 4 MiB of UTF-8.
    expect(await codeOf(client.invoke("big", { body: "€".repeat(1_500_000) }))).toBe("too_large");
    expect(sent).toHaveLength(0);
  });

  it("rejects arguments that are not JSON", async () => {
    const { client } = setup();
    expect(await codeOf(client.invoke("echo", { n: 1n as unknown as number }))).toBe("bad_args");
  });

  it("rejects when send() throws", async () => {
    const client = createClient<Commands>({
      transport: {
        send: () => {
          throw new Error("broken pipe");
        },
        subscribe: () => () => {},
      },
    });
    expect(await codeOf(client.invoke("echo", { n: 1 }))).toBe("failed");
  });

  it.each(["__proto__", "constructor", "toString", "hasOwnProperty"])("treats %s as an ordinary name", async (name) => {
    const seen: string[] = [];
    const transport = memoryTransport((command) => {
      seen.push(command);
      throw new VesselError("unknown_command", command);
    });
    const client = createClient<any>({ transport });
    const events: unknown[] = [];
    const stop = client.on(name, (data) => events.push(data));
    expect(await codeOf(client.invoke(name as never))).toBe("unknown_command");
    expect(seen).toEqual([name]);
    transport.emit(name, 1);
    await Promise.resolve();
    stop();
    transport.emit(name, 2);
    await Promise.resolve();
    expect(events).toEqual([1]);
    expect(({} as { handler?: unknown }).handler).toBeUndefined();
  });
});

describe("vessel.waiting", () => {
  const waiting = (id: unknown) => ({ v: 1, event: "vessel.waiting", data: { id } });

  it("keeps waiting past the timeout, for that call only", async () => {
    vi.useFakeTimers();
    const { client, sent, push, ok } = setup({ timeoutMs: 100 });
    const held = client.invoke("echo", { n: 1 });
    const other = codeOf(client.invoke("echo", { n: 2 }));
    push(waiting(sent[0]!.id));
    push(waiting(sent[0]!.id));
    await vi.advanceTimersByTimeAsync(10 * 60_000);
    expect(await other).toBe("timeout");
    ok(0, 7);
    expect(await held).toBe(7);
    expect(vi.getTimerCount()).toBe(0);
  });

  it("still rejects on close()", async () => {
    vi.useFakeTimers();
    const { client, sent, push } = setup({ timeoutMs: 100 });
    const held = codeOf(client.invoke("echo", { n: 1 }));
    push(waiting(sent[0]!.id));
    await vi.advanceTimersByTimeAsync(1000);
    client.close();
    expect(await held).toBe("closed");
  });

  it("ignores finished, timed-out, unknown and malformed ids", async () => {
    vi.useFakeTimers();
    const { client, sent, push, ok, errors } = setup({ timeoutMs: 100 });
    const done = client.invoke("echo", { n: 1 });
    ok(0, 1);
    const late = codeOf(client.invoke("echo", { n: 2 }));
    await vi.advanceTimersByTimeAsync(100);
    const open = codeOf(client.invoke("echo", { n: 3 }));
    for (const id of [sent[0]!.id, sent[1]!.id, "nobody", "__proto__", 5]) push(waiting(id));
    push({ v: 1, event: "vessel.waiting", data: null });
    push({ v: 1, event: "vessel.waiting" });
    push({ v: 2, event: "vessel.waiting", data: { id: sent[2]!.id } });
    await vi.advanceTimersByTimeAsync(100);
    expect([await done, await late, await open]).toEqual([1, "timeout", "timeout"]);
    expect(errors).toHaveLength(1); // only the wrong version
  });
});

describe("events", () => {
  it("delivers to each subscription and unsubscribes one at a time", () => {
    const { client, push } = setup();
    const handler = vi.fn();
    const first = client.on("e", handler);
    client.on("e", handler);
    push({ v: 1, event: "e", data: 1 });
    expect(handler).toHaveBeenCalledTimes(2);
    first();
    first();
    push({ v: 1, event: "e", data: 2 });
    expect(handler).toHaveBeenCalledTimes(3);
  });

  it("keeps going when a handler throws", () => {
    const { client, push, errors } = setup();
    const second = vi.fn();
    client.on("e", () => {
      throw new Error("oops");
    });
    client.on("e", second);
    push({ v: 1, event: "e", data: null });
    expect(second).toHaveBeenCalledWith(null);
    expect(errors).toHaveLength(1);
  });

  it("delivers nothing after close()", () => {
    const { client, push } = setup();
    const handler = vi.fn();
    client.on("e", handler);
    client.close();
    client.on("e", handler);
    push({ v: 1, event: "e", data: 1 });
    expect(handler).not.toHaveBeenCalled();
  });
});

describe("memoryTransport", () => {
  const client = (handler: Parameters<typeof memoryTransport>[0]) =>
    createClient<Commands>({ transport: memoryTransport(handler) });

  it("replies with values and errors", async () => {
    expect(await client((_, args) => (args as { n: number }).n * 2).invoke("echo", { n: 2 })).toBe(4);
    expect(await client(async () => undefined).invoke("big", { body: "" })).toBeNull();
    const stale = client(() => {
      throw new VesselError("stale", "old");
    });
    expect(await codeOf(stale.invoke("echo", { n: 1 }))).toBe("stale");
    const broken = client(() => {
      throw new Error("boom");
    });
    expect(await codeOf(broken.invoke("echo", { n: 1 }))).toBe("failed");
  });

  it("answers bad_request to junk", async () => {
    const transport = memoryTransport(() => 1);
    const replies: string[] = [];
    transport.subscribe((text) => replies.push(text));
    transport.send("junk");
    transport.send('{"v":2,"id":"a","cmd":"x"}');
    await vi.waitFor(() => expect(replies).toHaveLength(2));
    expect(replies.map((r) => JSON.parse(r).error.code)).toEqual(["bad_request", "bad_request"]);
  });
});

describe("webviewTransport", () => {
  it("fails with no_host outside a window", async () => {
    expect(hasWebviewHost()).toBe(false);
    const client = createClient<Commands>();
    expect(await codeOf(client.invoke("echo", { n: 1 }))).toBe("no_host");
    client.close();
  });

  it("posts strings and reads string messages", async () => {
    const listeners = new Set<(event: { data: unknown }) => void>();
    const posted: unknown[] = [];
    vi.stubGlobal("chrome", {
      webview: {
        postMessage: (message: unknown) => posted.push(message),
        addEventListener: (_: string, l: (event: { data: unknown }) => void) => listeners.add(l),
        removeEventListener: (_: string, l: (event: { data: unknown }) => void) => listeners.delete(l),
      },
    });
    expect(hasWebviewHost()).toBe(true);
    const client = createClient<Commands>({ transport: webviewTransport() });
    const call = client.invoke("echo", { n: 1 });
    expect(typeof posted[0]).toBe("string");
    const { id } = JSON.parse(posted[0] as string);
    const reply = { v: 1, id, ok: true, value: 7 };
    for (const l of listeners) l({ data: reply }); // not a string: ignored
    for (const l of listeners) l({ data: JSON.stringify(reply) });
    expect(await call).toBe(7);
    client.close();
    expect(listeners.size).toBe(0);
  });
});

describe("the page cannot approve", () => {
  it("has only invoke, on and close", () => {
    expect(Object.keys(setup().client).sort()).toEqual(["close", "invoke", "on"]);
  });
});
