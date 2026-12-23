/** Wire protocol, version 1. See docs/PLAN.md. */
export const PROTOCOL_VERSION = 1;

/** A request larger than this, in UTF-8 bytes, is refused with `too_large`. */
export const MAX_REQUEST_BYTES = 4 * 1024 * 1024;

const HOST_CODES = [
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
] as const;

/** Codes a host may send. */
export type HostErrorCode = (typeof HOST_CODES)[number];

/** Host codes, plus the three that only the client produces. */
export type ErrorCode = HostErrorCode | "timeout" | "closed" | "no_host";

export function isHostErrorCode(code: unknown): code is HostErrorCode {
  return (HOST_CODES as readonly unknown[]).includes(code);
}

export class VesselError extends Error {
  readonly code: ErrorCode;

  constructor(code: ErrorCode, message: string) {
    super(message);
    this.name = "VesselError";
    this.code = code;
  }
}

/** True when `text` is longer than a request may be. */
export function isTooLarge(text: string): boolean {
  // A UTF-16 unit is at most 3 UTF-8 bytes, so most requests need no encoding.
  if (text.length * 3 <= MAX_REQUEST_BYTES) return false;
  if (text.length > MAX_REQUEST_BYTES) return true;
  return new TextEncoder().encode(text).length > MAX_REQUEST_BYTES;
}
