/* Shared by the two Win32 files. Internal. */
#ifndef VESSEL_WIN_INTERNAL_H
#define VESSEL_WIN_INTERNAL_H

#include <stdbool.h>
#include <windows.h>

/* Strict UTF-8 -> UTF-16. malloc'd; NULL on failure. */
wchar_t *vw_wide(const char *utf8);
/* false if a window is open and this is not its thread. */
bool vw_thread_ok(void);

/* approve.c, as seen by the message loop */
bool va_active(void);             /* a request is unanswered, or its answer not yet read */
bool va_thread_ok(void);          /* false if requests exist and belong to another thread */
const char *va_peek(void);        /* the oldest answer not yet read, or NULL */
void va_pop(void);
bool va_filter(MSG *msg);         /* keyboard handling of the approval window */
void va_deny_all(void);
void va_clear(void);              /* drops everything, with no answers */
/* The activation context of the current common controls, or INVALID_HANDLE_VALUE. */
HANDLE va_modern_controls(void);

#ifdef VESSEL_TEST_HIDDEN
/* ---- only in the hidden-window test build; the shipped library has none of this ---- */
/* Called each time a hidden approval window has been set up. */
extern void (*vwt_on_dialog)(HWND dialog);
HWND vwt_window(void);
/* URLs that would have been opened in the default browser, one per line. */
const char *vwt_externals(void);
void vwt_pump(int ms);
/* DevTools protocol call on the page; returns the malloc'd JSON result or NULL. */
char *vwt_cdp(const char *method, const char *params);
/* The security settings read back from WebView2. */
void vwt_settings(char *out, size_t cap);
#endif

#endif
