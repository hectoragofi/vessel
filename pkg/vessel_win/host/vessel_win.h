/* Vessel Windows host: a window, WebView2, JSON messages and a native approval dialog.
 * All strings are UTF-8 as pointer + size. All calls must come from the thread that
 * called vessel_win_open. Failures set errno. There are no callbacks: poll with next. */
#ifndef VESSEL_WIN_H
#define VESSEL_WIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VESSEL_WIN_TIMEOUT 0 /* nothing happened in time; 0 bytes */
#define VESSEL_WIN_MESSAGE 1 /* a string from the page */
#define VESSEL_WIN_CLOSED 2  /* the window was closed; 0 bytes */
#define VESSEL_WIN_READY 3   /* the page finished loading (again after a reload); 0 bytes */
#define VESSEL_WIN_ANSWER 4  /* {"id":"...","approved":true|false}, from the approval window */
/* The owner closed the window; 0 bytes. Waiting approvals are denied, the window is hidden and
 * the page is sent {"v":1,"event":"vessel.closing","data":null}. Its messages still arrive for
 * a moment (500 ms), then CLOSED follows. A second close, or no loaded page, goes straight to
 * CLOSED. */
#define VESSEL_WIN_CLOSING 5
/* The owner chose "Undo last agent change" in the title bar's menu; 0 bytes. */
#define VESSEL_WIN_UNDO 6
/* The owner asked for something about the history: {"do":"open"|"select"|"undo"|"clear"|
 * "refresh","id":"..."}. "open" is the title bar's menu item "Agent changes"; the rest come from
 * that window. */
#define VESSEL_WIN_HISTORY 7

/* config: {"title","width","height","web_dir","dev_url"?,"data_dir","devtools":bool}.
 * "dev_url" and "devtools": true work only in a development build (compiled with VESSEL_DEV, as
 * `vessel dev` does); any other build refuses them with EINVAL. A dev_url is http on 127.0.0.1,
 * localhost or [::1] with its port written out.
 * Returns 0, or -1: EINVAL, ENOENT (web_dir), EBUSY (already open), ENOSYS (no WebView2), EIO. */
int32_t vessel_win_open(const uint8_t *config, size_t len);

/* The page address `vessel dev` set in VESSEL_DEV_URL. Returns its byte count (0 if unset) in a
 * development build, and -1 with ENOSYS in any other: a released program never reads it. */
int64_t vessel_win_dev_url(uint8_t *out, size_t cap);

/* Waits for an event for at most timeout_ms milliseconds; 0 looks at what is there now and a
 * negative value waits for ever. When the time runs out, returns 0 with *kind TIMEOUT.
 * Returns the event's byte count (0 for TIMEOUT, CLOSING, UNDO, CLOSED and READY), or -1:
 * ERANGE (cap too small, the event stays queued), EBADF (not open or already closed),
 * EIO (WebView2 failed), EPERM (wrong thread), EINVAL. With no window open or after CLOSED
 * it still delivers approval answers, and is EBADF only when none can come. */
int64_t vessel_win_next(uint8_t *out, size_t cap, int32_t *kind, int64_t timeout_ms);

/* Byte size of the next queued event, or 0 (also 0 for CLOSED and READY). Never blocks. */
int64_t vessel_win_pending(void);

/* Sends a string to the page. Returns 0, or -1: EBADF, EAGAIN (no page yet), EMSGSIZE
 * (over 4 MiB), EILSEQ (not UTF-8), EINVAL (empty or has NUL), EPERM, EIO. */
int32_t vessel_win_send(const uint8_t *json, size_t len);

/* Opens the native approval window and returns at once; the window works while next runs.
 * request: {"id","caller","command","summary","details","preview":bool,
 *           "changes":[{"path","kind","old","new"}]}, all required; kind is create, edit,
 * delete, rename, rename_from or rename_to.
 * Returns 0: exactly one ANSWER event with this id will follow (unless cancelled or closed).
 * Returns -1: not taken, no event follows, treat as denied: EINVAL, EMSGSIZE (over 16 MiB),
 * EEXIST (id in use), ENOBUFS (16 already waiting behind the one shown), ENOMEM, EPERM.
 * One window at a time. Works with or without an open app window. */
int32_t vessel_win_ask(const uint8_t *request, size_t len);

/* Drops a request and its window; no ANSWER follows, even if the owner had just decided
 * and the event was not yet read. Returns 0, or -1: ENOENT, EPERM. */
int32_t vessel_win_ask_cancel(const uint8_t *id, size_t len);

/* Opens the "Agent changes" window, or brings an open one up to date. It is not modal.
 * {"open":bool,"entries":[{"id","time","caller","changed","more"}],
 *  "files":[{"entry","path","kind"}],"selected":"<id>","diff"?:[{"path","kind","old","new"}],
 *  "notice":"...","stored":bool}
 * "open": false does nothing unless the window is open. "diff" is what the selected entry did and
 * is left out when the window already has it. "changed" is "" for an entry that can be undone,
 * else the file that changed since. Returns 0, or -1: ENOENT (not open and "open" is false),
 * EINVAL, EMSGSIZE, ENOMEM, EPERM, EIO. */
int32_t vessel_win_history(const uint8_t *json, size_t len);

/* Closes the app window and any approval and history windows. No more events. */
void vessel_win_close(void);

/* A plain native message with an OK button, for what the owner has to know outside the app's
 * window. Returns when it is dismissed: 0, or -1 (EINVAL). Test builds print it instead. */
int32_t vessel_win_tell(const uint8_t *title, size_t title_len, const uint8_t *text, size_t text_len);

/* The folder of the running program as UTF-8. Returns its byte count, or -1: ERANGE, EIO. */
int64_t vessel_win_exe_folder(uint8_t *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
