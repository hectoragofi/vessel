import { PROTOCOL_VERSION, VesselError, isHostErrorCode, isTooLarge } from "./protocol.js";
import { webviewTransport, type Transport } from "./transport.js";

/**
 * The shape of a command map: command name to its arguments and result.
 *
 *     type Commands = {
 *       "notes.list": { args: Record<string, never>; value: NoteInfo[] };
 *       "notes.save": { args: { path: string; body: string }; value: NoteInfo };
 *     };
 */
export type CommandMap<C> = { [K in keyof C]: { args: object; value: unknown } };

export interface InvokeOptions {
  /** Overrides the client's timeout. `Infinity` waits until a reply or `close()`. */
  timeoutMs?: number;
}

/** `args` may be left out when the command has no required field. */
export type InvokeArgs<A> = Record<never, never> extends A
  ? [args?: A, options?: InvokeOptions]
  : [args: A, options?: InvokeOptions];

export interface Client<C extends CommandMap<C>, E = Record<string, unknown>> {
  /** Rejects with a `VesselError`. */
  invoke<K extends keyof C & string>(command: K, ...rest: InvokeArgs<C[K]["args"]>): Promise<C[K]["value"]>;
  /** Returns a function that unsubscribes. */
  on<K extends keyof E & string>(event: K, handler: (data: E[K]) => void): () => void;
  /** Rejects every waiting call with `closed`. */
  close(): void;
}

export interface ClientOptions {
  /** Defaults to `webviewTransport()`. */
  transport?: Transport;
  /**
   * How long a call waits, 30 seconds by default. A `timeout` does not mean the
   * command did not run: the host may still finish it.
   */
  timeoutMs?: number;
  /** Told about messages that were ignored and event handlers that threw. */
  onError?: (error: unknown) => void;
}

interface Pending {
  resolve(value: unknown): void;
  reject(error: VesselError): void;
  timer: ReturnType<typeof setTimeout> | undefined;
}

const LONGEST_TIMER = 2 ** 31 - 1;

export function createClient<C extends CommandMap<C> = Record<never, never>, E = Record<string, unknown>>(
  options: ClientOptions = {},
): Client<C, E> {
  const transport = options.transport ?? webviewTransport();
  const defaultTimeout = options.timeoutMs ?? 30_000;
  const onError = options.onError ?? ((error: unknown) => console.error(error));

  // Maps, never plain objects: names and ids come from outside and may be "__proto__".
  const pending = new Map<string, Pending>();
  const listeners = new Map<string, Set<{ handler: (data: never) => void }>>();

  // Random per client, so a late reply meant for an earlier page load matches nothing.
  const prefix = Math.random().toString(36).slice(2, 10);
  let counter = 0;
  let closed = false;

  const take = (id: string): Pending | undefined => {
    const call = pending.get(id);
    if (call) {
      pending.delete(id);
      clearTimeout(call.timer);
    }
    return call;
  };

  const ignore = (reason: string) => onError(new VesselError("bad_request", `Ignored a message: ${reason}.`));

  const receive = (text: string) => {
    let message: unknown;
    try {
      message = JSON.parse(text);
    } catch {
      return ignore("it is not JSON");
    }
    if (typeof message !== "object" || message === null || Array.isArray(message)) {
      return ignore("it is not an object");
    }
    const { v, id, ok, value, error, event, data } = message as Record<string, unknown>;

    if (typeof id === "string" && ok !== undefined) {
      const call = take(id);
      // Unknown, duplicate or timed-out ids are expected and harmless.
      if (!call) return;
      if (v !== PROTOCOL_VERSION) {
        call.reject(new VesselError("failed", `The host replied with protocol version ${String(v)}, not 1.`));
      } else if (ok === true && "value" in message) {
        call.resolve(value);
      } else if (ok === false && typeof error === "object" && error !== null) {
        const { code, message: reason } = error as { code?: unknown; message?: unknown };
        const detail = typeof reason === "string" ? reason : "The command failed.";
        call.reject(
          isHostErrorCode(code)
            ? new VesselError(code, detail)
            : new VesselError("failed", `${detail} (unknown error code ${String(code)})`),
        );
      } else {
        call.reject(new VesselError("failed", "The host sent a malformed reply."));
      }
      return;
    }

    if (v !== PROTOCOL_VERSION) return ignore("its protocol version is not 1");
    if (typeof event !== "string") return ignore("it is neither a reply nor an event");
    // The owner is being asked to approve this call, so it may take far longer than usual.
    if (event === "vessel.waiting") {
      const waiting = (data as { id?: unknown } | null | undefined)?.id;
      if (typeof waiting === "string") clearTimeout(pending.get(waiting)?.timer);
    }
    for (const listener of [...(listeners.get(event) ?? [])]) {
      // A handler removed by an earlier one must not run.
      if (!listeners.get(event)?.has(listener)) continue;
      try {
        listener.handler(data as never);
      } catch (thrown) {
        onError(thrown);
      }
    }
  };

  const unsubscribe = transport.subscribe(receive);

  const send = (command: string, args: unknown, timeoutMs: number) =>
    new Promise<unknown>((resolve, reject) => {
      if (closed) return reject(new VesselError("closed", "The client is closed."));
      const id = `${prefix}-${++counter}`;
      let text: string;
      try {
        text = JSON.stringify({ v: PROTOCOL_VERSION, id, cmd: command, args });
      } catch (error) {
        return reject(new VesselError("bad_args", `The arguments are not JSON: ${String(error)}`));
      }
      if (isTooLarge(text)) return reject(new VesselError("too_large", "The request is over 4 MiB."));

      const timer =
        timeoutMs === Infinity
          ? undefined
          : setTimeout(
              () => take(id)?.reject(new VesselError("timeout", `No reply to ${command} in ${timeoutMs} ms.`)),
              Math.min(timeoutMs, LONGEST_TIMER),
            );
      // Registered before sending, so a reply that arrives inside send() is not lost.
      pending.set(id, { resolve, reject, timer });
      try {
        transport.send(text);
      } catch (error) {
        take(id)?.reject(error instanceof VesselError ? error : new VesselError("failed", String(error)));
      }
    });

  return {
    invoke(command, ...rest) {
      const [args, callOptions] = rest;
      return send(command, args ?? {}, callOptions?.timeoutMs ?? defaultTimeout);
    },
    on(event, handler) {
      if (closed) return () => {};
      // One entry per subscription, so the same function can subscribe twice.
      const listener = { handler: handler as (data: never) => void };
      const set = listeners.get(event) ?? new Set();
      listeners.set(event, set.add(listener));
      return () => {
        set.delete(listener);
        if (set.size === 0 && listeners.get(event) === set) listeners.delete(event);
      };
    },
    close() {
      if (closed) return;
      closed = true;
      unsubscribe();
      listeners.clear();
      for (const id of [...pending.keys()]) {
        take(id)?.reject(new VesselError("closed", "The client was closed."));
      }
      transport.close?.();
    },
  };
}
