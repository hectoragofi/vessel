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

#define VESSEL_WIN_MESSAGE 1 /* a string from the page */
#define VESSEL_WIN_CLOSED 2  /* the window was closed; 0 bytes */
#define VESSEL_WIN_READY 3   /* the page finished loading (again after a reload); 0 bytes */
#define VESSEL_WIN_ANSWER 4  /* {"id":"...","approved":true|false}, from the approval window */

/* config: {"title","width","height","web_dir","dev_url"?,"data_dir","devtools":bool}.
 * Returns 0, or -1: EINVAL, ENOENT (web_dir), EBUSY (already open), ENOSYS (no WebView2), EIO. */
int32_t vessel_win_open(const uint8_t *config, size_t len);

/* Blocks until an event. Returns its byte count (0 for CLOSED and READY), or -1:
 * ERANGE (cap too small, the event stays queued), EBADF (not open or already closed),
 * EIO (WebView2 failed), EPERM (wrong thread), EINVAL. With no window open or after CLOSED
 * it still delivers approval answers, and is EBADF only when none can come. */
int64_t vessel_win_next(uint8_t *out, size_t cap, int32_t *kind);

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

/* Closes the app window and any approval windows. No more events. */
void vessel_win_close(void);

#ifdef __cplusplus
}
#endif
#endif
