import { PROTOCOL_VERSION, VesselError, isHostErrorCode, isTooLarge } from "./protocol.js";

/** Moves protocol messages, one JSON object per string, to and from a host. */
export interface Transport {
  send(text: string): void;
  /** Returns a function that removes the handler. */
  subscribe(handler: (text: string) => void): () => void;
  close?(): void;
}

interface WebView {
  postMessage(message: string): void;
  addEventListener(type: "message", listener: (event: { data: unknown }) => void): void;
  removeEventListener(type: "message", listener: (event: { data: unknown }) => void): void;
}

function findWebview(): WebView | undefined {
  return (globalThis as { chrome?: { webview?: WebView } }).chrome?.webview;
}

/** True inside a WebView2 window. False in an ordinary browser and in Node. */
export function hasWebviewHost(): boolean {
  return findWebview() !== undefined;
}

/** The WebView2 transport. Without a host, every call fails with `no_host`. */
export function webviewTransport(): Transport {
  const webview = findWebview();
  return {
    send(text) {
      if (!webview) throw new VesselError("no_host", "This page is not running inside a Vessel window.");
      webview.postMessage(text);
    },
    subscribe(handler) {
      if (!webview) return () => {};
      const listener = (event: { data: unknown }) => {
        if (typeof event.data === "string") handler(event.data);
      };
      webview.addEventListener("message", listener);
      return () => webview.removeEventListener("message", listener);
    },
  };
}

/**
 * Answers one command in memory. Return the value, or throw a `VesselError` with
 * a host code. Any other thrown value becomes `failed`. `command` can be any
 * string, so look it up with a `Map` or `switch`, not a plain object.
 */
export type MemoryHandler = (command: string, args: unknown) => unknown;

export interface MemoryTransport extends Transport {
  /** Sends an event to the page, as a host would. */
  emit(event: string, data: unknown): void;
}

/** A host that lives in the page, for tests and browser previews. */
export function memoryTransport(handler: MemoryHandler): MemoryTransport {
  const subscribers = new Set<(text: string) => void>();
  let closed = false;

  // Delivery is always asynchronous, as with a real host.
  const deliver = (message: object) => {
    const text = JSON.stringify(message);
    queueMicrotask(() => {
      for (const subscriber of [...subscribers]) subscriber(text);
    });
  };

  const fail = (id: unknown, error: unknown) => {
    const code = error instanceof VesselError && isHostErrorCode(error.code) ? error.code : "failed";
    const message = error instanceof Error ? error.message : String(error);
    deliver({ v: PROTOCOL_VERSION, id, ok: false, error: { code, message } });
  };

  const answer = async (text: string) => {
    let id: unknown = "";
    try {
      const request = JSON.parse(text) as { v?: unknown; id?: unknown; cmd?: unknown; args?: unknown } | null;
      if (typeof request?.id === "string") id = request.id;
      if (isTooLarge(text)) throw new VesselError("too_large", "The request is over 4 MiB.");
      if (request?.v !== PROTOCOL_VERSION || typeof request.id !== "string" || typeof request.cmd !== "string") {
        throw new VesselError("bad_request", "Not a version 1 request.");
      }
      const value = await handler(request.cmd, request.args);
      deliver({ v: PROTOCOL_VERSION, id, ok: true, value: value === undefined ? null : value });
    } catch (error) {
      fail(id, error instanceof SyntaxError ? new VesselError("bad_request", "Not JSON.") : error);
    }
  };

  return {
    send(text) {
      if (closed) throw new VesselError("closed", "The transport is closed.");
      queueMicrotask(() => void answer(text));
    },
    subscribe(subscriber) {
      subscribers.add(subscriber);
      return () => void subscribers.delete(subscriber);
    },
    emit(event, data) {
      if (!closed) deliver({ v: PROTOCOL_VERSION, event, data });
    },
    close() {
      closed = true;
      subscribers.clear();
    },
  };
}
