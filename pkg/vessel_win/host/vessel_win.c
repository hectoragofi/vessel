/* The window and WebView2. No policy decisions here beyond calling policy.c.
 * One window, one thread: the one that called vessel_win_open. */
#define COBJMACROS
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include <shellapi.h>
#include <WebView2.h>

#include "core.h"
#include "draw.h"
#include "vessel_win.h"
#include "win.h"

#define APP_ORIGIN "https://app.vessel.example"
#define APP_HOST L"app.vessel.example"
#define WM_OPEN_EXTERNAL (WM_APP + 1)
#define CLOSE_TIMER 1
#define MENU_UNDO 0x0010 /* a system menu id: below 0xF000, low four bits zero */
#define MENU_HISTORY 0x0020
#define CLOSE_GRACE_MS 500 /* for the page to save what it still holds */

static struct {
    bool open;       /* between open and close */
    bool closed;     /* the window is gone */
    bool content;    /* a document of the app is loaded */
    bool devtools, dev, com;
    bool closing, closing_unread; /* the owner closed the window; the page has a moment */
    bool undo_asked;
    int failed;      /* errno of a fatal WebView2 failure */
    unsigned gen;    /* callbacks from an earlier open are ignored */
    DWORD thread;
    HWND hwnd;
    ICoreWebView2Environment *env;
    ICoreWebView2Controller *controller;
    ICoreWebView2 *web;
    char origin[VC_ORIGIN_CAP];
    wchar_t *web_dir, *data_dir, *url;
    UINT64 first_navigation;
    bool first_seen;
    vq_queue queue;
} g;

#ifdef VESSEL_TEST_HIDDEN
static char externals[4096];
#endif

/* ---- strings ---- */

wchar_t *vw_wide(const char *utf8) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = malloc((size_t)n * sizeof *w);
    if (w && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, w, n)) {
        free(w);
        return NULL;
    }
    return w;
}

/* NULL for lone surrogates or if longer than max bytes. */
static char *narrow(const wchar_t *w, size_t max) {
    if (!w || wcslen(w) > max) return NULL;
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0 || (size_t)n - 1 > max) return NULL;
    char *s = malloc((size_t)n);
    if (s && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, s, n, NULL, NULL)) {
        free(s);
        return NULL;
    }
    return s;
}

/* Takes a CoTaskMem string from WebView2 and frees it. */
static char *take(wchar_t *w, size_t max) {
    char *s = narrow(w, max);
    CoTaskMemFree(w);
    return s;
}

/* ---- COM callback objects ---- */

typedef struct {
    const void *vtbl;
    LONG refs;
    unsigned gen;
    const IID *iid;
} handler;

static HRESULT STDMETHODCALLTYPE h_query(void *self, REFIID iid, void **out) {
    handler *h = self;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, h->iid)) {
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&h->refs);
    *out = self;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE h_addref(void *self) {
    return (ULONG)InterlockedIncrement(&((handler *)self)->refs);
}

static ULONG STDMETHODCALLTYPE h_release(void *self) {
    LONG n = InterlockedDecrement(&((handler *)self)->refs);
    if (!n) free(self);
    return (ULONG)n;
}

static void *make_handler(const void *vtbl, const IID *iid) {
    handler *h = malloc(sizeof *h);
    if (h) *h = (handler){vtbl, 1, g.gen, iid};
    return h;
}

static bool stale(const void *self) {
    return !g.open || ((const handler *)self)->gen != g.gen;
}

#define HANDLER(name, iface, ...)                                                  \
    static HRESULT STDMETHODCALLTYPE name##_invoke(iface *self, __VA_ARGS__);      \
    static const struct { void *q, *a, *r, *i; } name##_vtbl = {                   \
        (void *)h_query, (void *)h_addref, (void *)h_release, (void *)name##_invoke}; \
    static HRESULT STDMETHODCALLTYPE name##_invoke(iface *self, __VA_ARGS__)

/* ---- the window ---- */

static void shut_webview(void) {
    if (g.controller) {
        ICoreWebView2Controller_Close(g.controller);
        ICoreWebView2Controller_Release(g.controller);
        g.controller = NULL;
    }
    if (g.web) { ICoreWebView2_Release(g.web); g.web = NULL; }
    if (g.env) { ICoreWebView2Environment_Release(g.env); g.env = NULL; }
    g.content = false;
}

static void fail(int why) {
    if (!g.failed) g.failed = why;
}

static void window_gone(void) {
    va_deny_all(); /* the app is going away: nothing gets approved */
    vh_close();
    g.hwnd = NULL;
    g.closed = true;
    shut_webview();
    vq_push_control(&g.queue, VESSEL_WIN_CLOSED);
}

/* The title bar and what shows before the page has drawn follow Windows' colours, so that a
 * dark desktop gets no white flash. */
static COLORREF backdrop(void) {
    vd_palette p;
    vd_palette_load(&p, 0);
    return p.paper;
}

static void apply_theme(void) {
    vd_palette p;
    vd_palette_load(&p, 0);
    typedef HRESULT(WINAPI * attribute_fn)(HWND, DWORD, LPCVOID, DWORD);
    HMODULE library = LoadLibraryExW(L"dwmapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    attribute_fn attribute = library ? (attribute_fn)(void *)GetProcAddress(library, "DwmSetWindowAttribute") : NULL;
    BOOL dark = p.dark;
    if (attribute) attribute(g.hwnd, 20 /* dark title bar */, &dark, sizeof dark);
    ICoreWebView2Controller2 *c2 = NULL;
    if (g.controller &&
        SUCCEEDED(ICoreWebView2Controller_QueryInterface(g.controller, &IID_ICoreWebView2Controller2, (void **)&c2))) {
        COREWEBVIEW2_COLOR colour = {255, GetRValue(p.paper), GetGValue(p.paper), GetBValue(p.paper)};
        ICoreWebView2Controller2_put_DefaultBackgroundColor(c2, colour);
        ICoreWebView2Controller2_Release(c2);
    }
    InvalidateRect(g.hwnd, NULL, TRUE);
}

static void fit(void) {
    RECT r;
    if (g.controller && GetClientRect(g.hwnd, &r)) ICoreWebView2Controller_put_Bounds(g.controller, r);
}

/* The page gets a short time to save: it is told, and the window stays, hidden. A second
 * close, or a page that never loaded, closes at once. */
static bool begin_close(HWND hwnd) {
    if (g.closing || !g.content || !g.web || g.failed) return false;
    if (!SetTimer(hwnd, CLOSE_TIMER, CLOSE_GRACE_MS, NULL)) return false;
    g.closing = g.closing_unread = true;
    va_deny_all(); /* the app is going away: nothing gets approved */
    vh_close();
    ICoreWebView2_PostWebMessageAsString(g.web, L"{\"v\":1,\"event\":\"vessel.closing\",\"data\":null}");
    ShowWindow(hwnd, SW_HIDE);
    return true;
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (hwnd == g.hwnd) switch (msg) {
    case WM_SIZE:
        fit();
        return 0;
    case WM_ERASEBKGND: {
        RECT all;
        GetClientRect(hwnd, &all);
        vd_fill((HDC)wp, &all, backdrop());
        return 1;
    }
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
        apply_theme();
        break;
    case WM_MOVE:
        if (g.controller) ICoreWebView2Controller_NotifyParentWindowPositionChanged(g.controller);
        return 0;
#ifndef VESSEL_TEST_HIDDEN
    case WM_SETFOCUS:
        if (g.controller)
            ICoreWebView2Controller_MoveFocus(g.controller, COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        return 0;
#endif
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_OPEN_EXTERNAL: {
        wchar_t *url = (wchar_t *)lp;
#ifdef VESSEL_TEST_HIDDEN
        char *s = narrow(url, 1000);
        if (s && strlen(externals) + strlen(s) + 2 < sizeof externals) {
            strcat(externals, s);
            strcat(externals, "\n");
        }
        free(s);
#else
        ShellExecuteW(NULL, L"open", url, NULL, NULL, SW_SHOWNORMAL);
#endif
        free(url);
        return 0;
    }
    case WM_SYSCOMMAND: /* the title bar's menu: the page and agents can't reach it */
        if ((wp & 0xFFF0) == MENU_UNDO) {
            g.undo_asked = true;
            return 0;
        }
        if ((wp & 0xFFF0) == MENU_HISTORY) {
            vh_asked();
            return 0;
        }
        break;
    case WM_CLOSE:
        if (begin_close(hwnd)) return 0;
        break;
    case WM_TIMER:
        if (wp == CLOSE_TIMER) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_DESTROY:
        window_gone();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- WebView2 events ---- */

/* Opening a browser can pump messages, so it is done outside the event callback. */
static void open_external(const wchar_t *url) {
    wchar_t *copy = _wcsdup(url);
    if (copy && !PostMessageW(g.hwnd, WM_OPEN_EXTERNAL, 0, (LPARAM)copy)) free(copy);
}

static bool source_is_app(void) {
    wchar_t *w = NULL;
    if (!g.web || FAILED(ICoreWebView2_get_Source(g.web, &w))) return false;
    char *s = take(w, 65536);
    bool yes = s && vp_is_origin(s, g.origin);
    free(s);
    return yes;
}

HANDLER(navigating, ICoreWebView2NavigationStartingEventHandler, ICoreWebView2 *sender,
        ICoreWebView2NavigationStartingEventArgs *args) {
    (void)sender;
    wchar_t *w = NULL;
    BOOL user = FALSE;
    UINT64 id = 0;
    if (stale(self) || FAILED(ICoreWebView2NavigationStartingEventArgs_get_Uri(args, &w))) {
        ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
        return S_OK;
    }
    ICoreWebView2NavigationStartingEventArgs_get_IsUserInitiated(args, &user);
    char *url = narrow(w, 65536);
    vp_decision d = url ? vp_navigate(g.origin, url, user != FALSE) : VP_BLOCK;
    if (d != VP_ALLOW) ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
    if (d == VP_EXTERNAL) open_external(w);
    if (d == VP_ALLOW && !g.first_seen &&
        SUCCEEDED(ICoreWebView2NavigationStartingEventArgs_get_NavigationId(args, &id))) {
        g.first_navigation = id;
        g.first_seen = true;
    }
    free(url);
    CoTaskMemFree(w);
    return S_OK;
}

HANDLER(frame_navigating, ICoreWebView2NavigationStartingEventHandler, ICoreWebView2 *sender,
        ICoreWebView2NavigationStartingEventArgs *args) {
    (void)sender;
    wchar_t *w = NULL;
    char *url = NULL;
    if (SUCCEEDED(ICoreWebView2NavigationStartingEventArgs_get_Uri(args, &w))) url = take(w, 65536);
    if (stale(self) || !url || !vp_frame_allowed(g.origin, url))
        ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
    free(url);
    return S_OK;
}

HANDLER(new_window, ICoreWebView2NewWindowRequestedEventHandler, ICoreWebView2 *sender,
        ICoreWebView2NewWindowRequestedEventArgs *args) {
    (void)sender;
    /* never a second WebView2 window: it would not have these handlers */
    ICoreWebView2NewWindowRequestedEventArgs_put_Handled(args, TRUE);
    wchar_t *w = NULL;
    BOOL user = FALSE;
    if (stale(self) || FAILED(ICoreWebView2NewWindowRequestedEventArgs_get_Uri(args, &w))) return S_OK;
    ICoreWebView2NewWindowRequestedEventArgs_get_IsUserInitiated(args, &user);
    char *url = narrow(w, 65536);
    if (url && vp_navigate(g.origin, url, user != FALSE) == VP_EXTERNAL) open_external(w);
    free(url);
    CoTaskMemFree(w);
    return S_OK;
}

HANDLER(content_loading, ICoreWebView2ContentLoadingEventHandler, ICoreWebView2 *sender,
        ICoreWebView2ContentLoadingEventArgs *args) {
    (void)sender;
    BOOL error_page = TRUE;
    ICoreWebView2ContentLoadingEventArgs_get_IsErrorPage(args, &error_page);
    if (!stale(self)) g.content = !error_page && source_is_app();
    return S_OK;
}

HANDLER(navigated, ICoreWebView2NavigationCompletedEventHandler, ICoreWebView2 *sender,
        ICoreWebView2NavigationCompletedEventArgs *args) {
    (void)sender;
    BOOL ok = FALSE;
    UINT64 id = 0;
    if (stale(self)) return S_OK;
    ICoreWebView2NavigationCompletedEventArgs_get_IsSuccess(args, &ok);
    ICoreWebView2NavigationCompletedEventArgs_get_NavigationId(args, &id);
    if (ok && g.content && source_is_app()) vq_push_control(&g.queue, VESSEL_WIN_READY);
    else if (!ok && g.first_seen && id == g.first_navigation) fail(EIO); /* the app's page didn't load */
    return S_OK;
}

HANDLER(message, ICoreWebView2WebMessageReceivedEventHandler, ICoreWebView2 *sender,
        ICoreWebView2WebMessageReceivedEventArgs *args) {
    (void)sender;
    /* only the top-level document raises this event; iframes have their own, unused */
    wchar_t *w = NULL;
    if (stale(self) || FAILED(ICoreWebView2WebMessageReceivedEventArgs_get_Source(args, &w))) return S_OK;
    char *source = take(w, 65536);
    bool app = source && vp_is_origin(source, g.origin) && source_is_app();
    free(source);
    w = NULL;
    if (!app || FAILED(ICoreWebView2WebMessageReceivedEventArgs_TryGetWebMessageAsString(args, &w)))
        return S_OK;
    char *text = take(w, VC_MAX_MESSAGE); /* NULL if too big or not a valid string */
    if (text) vq_push_message(&g.queue, (const uint8_t *)text, strlen(text));
    free(text);
    return S_OK;
}

HANDLER(permission, ICoreWebView2PermissionRequestedEventHandler, ICoreWebView2 *sender,
        ICoreWebView2PermissionRequestedEventArgs *args) {
    (void)self;
    (void)sender;
    ICoreWebView2PermissionRequestedEventArgs_put_State(args, COREWEBVIEW2_PERMISSION_STATE_DENY);
    return S_OK;
}

HANDLER(external_scheme, ICoreWebView2LaunchingExternalUriSchemeEventHandler, ICoreWebView2 *sender,
        ICoreWebView2LaunchingExternalUriSchemeEventArgs *args) {
    (void)self;
    (void)sender;
    ICoreWebView2LaunchingExternalUriSchemeEventArgs_put_Cancel(args, TRUE);
    return S_OK;
}

HANDLER(download, ICoreWebView2DownloadStartingEventHandler, ICoreWebView2 *sender,
        ICoreWebView2DownloadStartingEventArgs *args) {
    (void)self;
    (void)sender;
    ICoreWebView2DownloadStartingEventArgs_put_Cancel(args, TRUE);
    ICoreWebView2DownloadStartingEventArgs_put_Handled(args, TRUE);
    return S_OK;
}

HANDLER(screen_capture, ICoreWebView2ScreenCaptureStartingEventHandler, ICoreWebView2 *sender,
        ICoreWebView2ScreenCaptureStartingEventArgs *args) {
    (void)self;
    (void)sender;
    ICoreWebView2ScreenCaptureStartingEventArgs_put_Cancel(args, TRUE);
    ICoreWebView2ScreenCaptureStartingEventArgs_put_Handled(args, TRUE);
    return S_OK;
}

HANDLER(process_failed, ICoreWebView2ProcessFailedEventHandler, ICoreWebView2 *sender,
        ICoreWebView2ProcessFailedEventArgs *args) {
    (void)sender;
    COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
    ICoreWebView2ProcessFailedEventArgs_get_ProcessFailedKind(args, &kind);
    if (!stale(self) && (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED ||
                         kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED))
        fail(EIO);
    return S_OK;
}

/* A cancelled navigation can still send its request before the cancel arrives, which leaks
 * the URL and can leave an error page over the app. So any document that is not the app's is
 * answered here, without touching the network: 204 keeps the current page. */
HANDLER(document_request, ICoreWebView2WebResourceRequestedEventHandler, ICoreWebView2 *sender,
        ICoreWebView2WebResourceRequestedEventArgs *args) {
    (void)sender;
    if (stale(self)) return S_OK;
    ICoreWebView2WebResourceRequest *request = NULL;
    wchar_t *w = NULL;
    char *url = NULL;
    if (SUCCEEDED(ICoreWebView2WebResourceRequestedEventArgs_get_Request(args, &request))) {
        if (SUCCEEDED(ICoreWebView2WebResourceRequest_get_Uri(request, &w))) url = take(w, 65536);
        ICoreWebView2WebResourceRequest_Release(request);
    }
    if (!url || !vp_is_origin(url, g.origin)) {
        ICoreWebView2WebResourceResponse *response = NULL;
        if (FAILED(ICoreWebView2Environment_CreateWebResourceResponse(g.env, NULL, 204, L"No Content",
                                                                      L"", &response)) ||
            FAILED(ICoreWebView2WebResourceRequestedEventArgs_put_Response(args, response)))
            fail(EIO);
        if (response) ICoreWebView2WebResourceResponse_Release(response);
    }
    free(url);
    return S_OK;
}

/* ---- start-up ---- */

/* Every setting and handler here is a rule, so any failure is fatal. */
static bool secure(void) {
    ICoreWebView2Settings *s = NULL;
    ICoreWebView2Settings3 *s3 = NULL;
    ICoreWebView2Settings4 *s4 = NULL;
    if (FAILED(ICoreWebView2_get_Settings(g.web, &s))) return false;
    BOOL dev = g.devtools;
    bool ok = SUCCEEDED(ICoreWebView2Settings_put_AreDevToolsEnabled(s, dev)) &&
              SUCCEEDED(ICoreWebView2Settings_put_AreDefaultContextMenusEnabled(s, dev)) &&
              SUCCEEDED(ICoreWebView2Settings_put_AreHostObjectsAllowed(s, FALSE)) &&
              SUCCEEDED(ICoreWebView2Settings_put_IsStatusBarEnabled(s, FALSE)) &&
              SUCCEEDED(ICoreWebView2Settings_QueryInterface(s, &IID_ICoreWebView2Settings3, (void **)&s3)) &&
              SUCCEEDED(ICoreWebView2Settings3_put_AreBrowserAcceleratorKeysEnabled(s3, dev));
#ifdef VESSEL_TEST_HIDDEN
    /* alert() would put a real window on the screen */
    ok = ok && SUCCEEDED(ICoreWebView2Settings_put_AreDefaultScriptDialogsEnabled(s, FALSE));
#endif
    if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(s, &IID_ICoreWebView2Settings4, (void **)&s4))) {
        ICoreWebView2Settings4_put_IsPasswordAutosaveEnabled(s4, FALSE);
        ICoreWebView2Settings4_put_IsGeneralAutofillEnabled(s4, FALSE);
        ICoreWebView2Settings4_Release(s4);
    }
    if (s3) ICoreWebView2Settings3_Release(s3);
    ICoreWebView2Settings_Release(s);
    return ok;
}

#define ON(target, add, name, iface)                                  \
    do {                                                              \
        iface *h_ = make_handler(&name##_vtbl, &IID_##iface);         \
        EventRegistrationToken t_;                                    \
        if (!h_ || FAILED(add(target, h_, &t_))) ok = false;          \
        if (h_) h_release(h_);                                        \
    } while (0)

static bool subscribe(void) {
    bool ok = true;
    ON(g.web, ICoreWebView2_add_NavigationStarting, navigating, ICoreWebView2NavigationStartingEventHandler);
    ON(g.web, ICoreWebView2_add_FrameNavigationStarting, frame_navigating, ICoreWebView2NavigationStartingEventHandler);
    ON(g.web, ICoreWebView2_add_NewWindowRequested, new_window, ICoreWebView2NewWindowRequestedEventHandler);
    ON(g.web, ICoreWebView2_add_ContentLoading, content_loading, ICoreWebView2ContentLoadingEventHandler);
    ON(g.web, ICoreWebView2_add_NavigationCompleted, navigated, ICoreWebView2NavigationCompletedEventHandler);
    ON(g.web, ICoreWebView2_add_WebMessageReceived, message, ICoreWebView2WebMessageReceivedEventHandler);
    ON(g.web, ICoreWebView2_add_PermissionRequested, permission, ICoreWebView2PermissionRequestedEventHandler);
    ON(g.web, ICoreWebView2_add_ProcessFailed, process_failed, ICoreWebView2ProcessFailedEventHandler);

    ON(g.web, ICoreWebView2_add_WebResourceRequested, document_request, ICoreWebView2WebResourceRequestedEventHandler);
    ICoreWebView2_22 *w22 = NULL; /* needed to see the requests of iframes too */
    if (FAILED(ICoreWebView2_QueryInterface(g.web, &IID_ICoreWebView2_22, (void **)&w22)) ||
        FAILED(ICoreWebView2_22_AddWebResourceRequestedFilterWithRequestSourceKinds(
            w22, L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT,
            COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL)))
        ok = false;
    if (w22) ICoreWebView2_22_Release(w22);

    ICoreWebView2_4 *w4 = NULL;
    ICoreWebView2_18 *w18 = NULL;
    ICoreWebView2_27 *w27 = NULL;
    if (FAILED(ICoreWebView2_QueryInterface(g.web, &IID_ICoreWebView2_4, (void **)&w4)) ||
        FAILED(ICoreWebView2_QueryInterface(g.web, &IID_ICoreWebView2_18, (void **)&w18)))
        ok = false;
    if (w4) {
        ON(w4, ICoreWebView2_4_add_DownloadStarting, download, ICoreWebView2DownloadStartingEventHandler);
        ICoreWebView2_4_Release(w4);
    }
    if (w18) {
        ON(w18, ICoreWebView2_18_add_LaunchingExternalUriScheme, external_scheme,
           ICoreWebView2LaunchingExternalUriSchemeEventHandler);
        ICoreWebView2_18_Release(w18);
    }
    /* newer runtimes only; older ones ask through PermissionRequested */
    if (SUCCEEDED(ICoreWebView2_QueryInterface(g.web, &IID_ICoreWebView2_27, (void **)&w27))) {
        ON(w27, ICoreWebView2_27_add_ScreenCaptureStarting, screen_capture,
           ICoreWebView2ScreenCaptureStartingEventHandler);
        ICoreWebView2_27_Release(w27);
    }
    return ok;
}

static bool load(void) {
    if (!g.dev) {
        ICoreWebView2_3 *w3 = NULL;
        if (FAILED(ICoreWebView2_QueryInterface(g.web, &IID_ICoreWebView2_3, (void **)&w3))) return false;
        HRESULT hr = ICoreWebView2_3_SetVirtualHostNameToFolderMapping(
            w3, APP_HOST, g.web_dir, COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
        ICoreWebView2_3_Release(w3);
        if (FAILED(hr)) return false;
    }
    return SUCCEEDED(ICoreWebView2_Navigate(g.web, g.url));
}

HANDLER(controller_ready, ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT result,
        ICoreWebView2Controller *controller) {
    if (stale(self) || g.closed) {
        if (controller) ICoreWebView2Controller_Close(controller);
        return S_OK;
    }
    if (FAILED(result) || !controller) { fail(EIO); return S_OK; }
    g.controller = controller;
    ICoreWebView2Controller_AddRef(controller);
    if (FAILED(ICoreWebView2Controller_get_CoreWebView2(controller, &g.web)) || !secure() ||
        !subscribe() || !load()) {
        fail(EIO);
        return S_OK;
    }
    apply_theme();
    fit();
    return S_OK;
}

HANDLER(environment_ready, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT result,
        ICoreWebView2Environment *env) {
    if (stale(self) || g.closed) return S_OK;
    if (FAILED(result) || !env) { fail(EIO); return S_OK; }
    g.env = env;
    ICoreWebView2Environment_AddRef(env);
    ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *h = make_handler(
        &controller_ready_vtbl, &IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler);
    if (!h || FAILED(ICoreWebView2Environment_CreateCoreWebView2Controller(env, g.hwnd, h))) fail(EIO);
    if (h) h_release(h);
    return S_OK;
}

static wchar_t *full_path(const char *utf8) {
    wchar_t *w = vw_wide(utf8), *full = NULL;
    DWORD n = w ? GetFullPathNameW(w, 0, NULL, NULL) : 0;
    if (n && (full = malloc(n * sizeof *full)) && !GetFullPathNameW(w, n, full, NULL)) {
        free(full);
        full = NULL;
    }
    free(w);
    return full;
}

static bool make_window(const wchar_t *title, int width, int height) {
    HINSTANCE module = GetModuleHandleW(NULL);
    WNDCLASSEXW wc = {.cbSize = sizeof wc, .lpfnWndProc = window_proc, .hInstance = module,
                      .lpszClassName = L"VesselWindow", .hCursor = LoadCursorW(NULL, IDC_ARROW),
                      .hIcon = LoadIconW(NULL, IDI_APPLICATION)};
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
#ifdef VESSEL_TEST_HIDDEN
    DWORD ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
#else
    DWORD ex = 0;
#endif
    HWND hwnd = CreateWindowExW(ex, wc.lpszClassName, title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, NULL, NULL, module, NULL);
    if (!hwnd) return false;
    g.hwnd = hwnd;
    HMENU menu = GetSystemMenu(hwnd, FALSE);
    if (!menu || !AppendMenuW(menu, MF_SEPARATOR, 0, NULL) ||
        !AppendMenuW(menu, MF_STRING, MENU_UNDO, L"Undo last agent change") ||
        !AppendMenuW(menu, MF_STRING, MENU_HISTORY, L"Agent changes"))
        return false;
    /* width and height are the page area in 96-DPI units */
    UINT dpi = GetDpiForWindow(hwnd);
    RECT r = {0, 0, MulDiv(width, (int)dpi, 96), MulDiv(height, (int)dpi, 96)};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, ex, dpi);
    /* never larger than the screen, and wholly on it: at 150 % the page area is 1440 x 1020 */
    RECT at;
    MONITORINFO mi = {.cbSize = sizeof mi};
    if (!GetWindowRect(hwnd, &at) || !GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi))
        return false;
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w > mi.rcWork.right - mi.rcWork.left) w = mi.rcWork.right - mi.rcWork.left;
    if (h > mi.rcWork.bottom - mi.rcWork.top) h = mi.rcWork.bottom - mi.rcWork.top;
    int x = at.left + w > mi.rcWork.right ? mi.rcWork.right - w : at.left;
    int y = at.top + h > mi.rcWork.bottom ? mi.rcWork.bottom - h : at.top;
    SetWindowPos(hwnd, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    apply_theme();
#ifndef VESSEL_TEST_HIDDEN
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
#endif
    return true;
}

static void reset(void) {
    g.gen++;
    g.open = false;
    shut_webview();
    if (g.hwnd) {
        HWND hwnd = g.hwnd;
        g.hwnd = NULL; /* so WM_DESTROY is not reported as an event */
        DestroyWindow(hwnd);
    }
    vq_clear(&g.queue);
    free(g.web_dir);
    free(g.data_dir);
    free(g.url);
    if (g.com) CoUninitialize();
    unsigned gen = g.gen;
    memset(&g, 0, sizeof g);
    g.gen = gen;
}

int32_t vessel_win_open(const uint8_t *config, size_t len) {
    if (g.open) { errno = EBUSY; return -1; }
    if (!config || len > VC_MAX_CONFIG) { errno = EINVAL; return -1; }
    enum { TITLE, WIDTH, HEIGHT, WEB_DIR, DEV_URL, DATA_DIR, DEVTOOLS, COUNT };
    vj_field f[COUNT] = {
        [TITLE] = {.key = "title", .type = VJ_STRING, .required = true},
        [WIDTH] = {.key = "width", .type = VJ_INT, .required = true},
        [HEIGHT] = {.key = "height", .type = VJ_INT, .required = true},
        [WEB_DIR] = {.key = "web_dir", .type = VJ_STRING, .required = true},
        [DEV_URL] = {.key = "dev_url", .type = VJ_STRING},
        [DATA_DIR] = {.key = "data_dir", .type = VJ_STRING, .required = true},
        [DEVTOOLS] = {.key = "devtools", .type = VJ_BOOL, .required = true},
    };
    if (!vj_parse(config, len, f, COUNT)) { errno = EINVAL; return -1; }
    int err = EINVAL;
    wchar_t *title = NULL;
    g.open = true;
    g.thread = GetCurrentThreadId();
    g.devtools = f[DEVTOOLS].boolean;
    g.dev = f[DEV_URL].present;
#ifndef VESSEL_DEV
    /* A released app shows its own page only. Nothing outside the program can change that. */
    if (g.dev || g.devtools) goto bad;
#endif
    if (f[WIDTH].num < 100 || f[WIDTH].num > 10000 || f[HEIGHT].num < 100 || f[HEIGHT].num > 10000 ||
        !f[DATA_DIR].len)
        goto bad;
    if (g.dev) {
        if (!vp_dev_url(f[DEV_URL].str) || !vp_origin(f[DEV_URL].str, g.origin) ||
            vp_navigate(g.origin, f[DEV_URL].str, false) != VP_ALLOW)
            goto bad;
        g.url = vw_wide(f[DEV_URL].str);
    } else {
        strcpy(g.origin, APP_ORIGIN);
        g.url = _wcsdup(L"https://app.vessel.example/index.html");
        g.web_dir = full_path(f[WEB_DIR].str);
        DWORD attr = g.web_dir ? GetFileAttributesW(g.web_dir) : INVALID_FILE_ATTRIBUTES;
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            err = ENOENT;
            goto bad;
        }
    }
    g.data_dir = full_path(f[DATA_DIR].str);
    title = vw_wide(f[TITLE].str);
    if (!g.url || !g.data_dir || !title) goto bad;

    /* these variables can switch on remote debugging or swap the browser */
    if (!g.devtools) {
        SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", NULL);
        SetEnvironmentVariableW(L"WEBVIEW2_BROWSER_EXECUTABLE_FOLDER", NULL);
        SetEnvironmentVariableW(L"WEBVIEW2_USER_DATA_FOLDER", NULL);
    }
#ifdef VESSEL_TEST_HIDDEN
    {
        wchar_t port[8], args[64];
        DWORD n = GetEnvironmentVariableW(L"VESSEL_TEST_DEBUG_PORT", port, 8);
        if (n && n < 8) {
            _snwprintf(args, 64, L"--remote-debugging-port=%ls", port);
            args[63] = 0;
            SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", args);
        }
    }
#endif
    err = EIO;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) goto bad; /* e.g. the thread is already multithreaded */
    g.com = true;
    if (!make_window(title, (int)f[WIDTH].num, (int)f[HEIGHT].num)) goto bad;

    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *h = make_handler(
        &environment_ready_vtbl, &IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler);
    if (!h) { err = ENOMEM; goto bad; }
    hr = CreateCoreWebView2EnvironmentWithOptions(NULL, g.data_dir, NULL, h);
    h_release(h);
    if (FAILED(hr)) {
        err = hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ? ENOSYS : EIO;
        goto bad;
    }
    free(title);
    vj_free(f, COUNT);
    return 0;
bad:
    free(title);
    vj_free(f, COUNT);
    reset();
    errno = err;
    return -1;
}

int64_t vessel_win_dev_url(uint8_t *out, size_t cap) {
#ifdef VESSEL_DEV
    wchar_t url[256];
    DWORD n = GetEnvironmentVariableW(L"VESSEL_DEV_URL", url, 256);
    if (!n || n >= 256) return 0;
    char *utf8 = narrow(url, 1024);
    size_t len = utf8 ? strlen(utf8) : 0;
    if (len && len <= cap) memcpy(out, utf8, len);
    free(utf8);
    return len <= cap ? (int64_t)len : 0;
#else
    (void)out;
    (void)cap;
    errno = ENOSYS;
    return -1;
#endif
}

/* ---- the calls ---- */

static bool usable(void) {
    if (!g.open) { errno = EBADF; return false; }
    if (GetCurrentThreadId() != g.thread) { errno = EPERM; return false; }
    return true;
}

bool vw_thread_ok(void) { return !g.open || GetCurrentThreadId() == g.thread; }

/* next and pending also work with no window, as long as an approval is on its way. */
static bool waitable(void) {
    if (!vw_thread_ok() || !va_thread_ok()) { errno = EPERM; return false; }
    if (!g.open && !va_active()) { errno = EBADF; return false; }
    return true;
}

static void dispatch(MSG *msg) {
    if (va_filter(msg) || vh_filter(msg)) return;
    TranslateMessage(msg);
    DispatchMessageW(msg);
}

int64_t vessel_win_next(uint8_t *out, size_t cap, int32_t *kind, int64_t timeout_ms) {
    if (!waitable()) return -1;
    if (!kind || (!out && cap)) { errno = EINVAL; return -1; }
    ULONGLONG start = GetTickCount64();
    int after = 0; /* messages handled since the time ran out, so a flood can't hold us */
    for (;;) {
        /* answers come only from the approval window, never from the page's queue */
        const char *answer = va_peek();
        if (answer) {
            size_t len = strlen(answer);
            if (len > cap) { errno = ERANGE; return -1; }
            memcpy(out, answer, len);
            *kind = VESSEL_WIN_ANSWER;
            va_pop();
            return (int64_t)len;
        }
        if (g.failed) { errno = g.failed; return -1; }
        if (g.closing_unread) {
            g.closing_unread = false;
            *kind = VESSEL_WIN_CLOSING;
            return 0;
        }
        if (g.undo_asked) {
            g.undo_asked = false;
            *kind = VESSEL_WIN_UNDO;
            return 0;
        }
        const char *asked = vh_peek();
        if (asked) {
            size_t len = strlen(asked);
            if (len > cap) { errno = ERANGE; return -1; }
            memcpy(out, asked, len);
            *kind = VESSEL_WIN_HISTORY;
            vh_pop();
            return (int64_t)len;
        }
        const vq_event *e = vq_peek(&g.queue);
        if (e) {
            if (e->len > cap) { errno = ERANGE; return -1; }
            int64_t n = (int64_t)e->len;
            if (n) memcpy(out, e->data, e->len);
            *kind = e->kind;
            vq_pop(&g.queue);
            return n;
        }
        if ((!g.open || g.closed) && !va_active()) { errno = EBADF; return -1; }
        ULONGLONG waited = GetTickCount64() - start;
        bool over = timeout_ms >= 0 && waited >= (ULONGLONG)timeout_ms;
        MSG msg;
        if ((!over || after++ < 64) && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { /* someone posted it */
                HWND hwnd = g.hwnd;
                if (hwnd) DestroyWindow(hwnd);
                va_deny_all();
            } else {
                dispatch(&msg);
            }
            continue;
        }
        if (over) {
            *kind = VESSEL_WIN_TIMEOUT;
            return 0;
        }
        DWORD wait = INFINITE;
        if (timeout_ms >= 0) {
            ULONGLONG left = (ULONGLONG)timeout_ms - waited;
            wait = left < INFINITE ? (DWORD)left : INFINITE - 1;
        }
        if (MsgWaitForMultipleObjectsEx(0, NULL, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) {
            errno = EIO;
            return -1;
        }
    }
}

int64_t vessel_win_pending(void) {
    if (!waitable()) return 0;
    const char *answer = va_peek();
    if (answer) return (int64_t)strlen(answer);
    if (vh_peek()) return (int64_t)strlen(vh_peek());
    const vq_event *e = vq_peek(&g.queue);
    return e ? (int64_t)e->len : 0;
}

int32_t vessel_win_send(const uint8_t *json, size_t len) {
    if (!usable()) return -1;
    if (g.closed) { errno = EBADF; return -1; }
    if (len > VC_MAX_MESSAGE) { errno = EMSGSIZE; return -1; }
    if (!json || !len || memchr(json, 0, len)) { errno = EINVAL; return -1; }
    if (!vt_utf8_valid(json, len)) { errno = EILSEQ; return -1; }
    if (!g.content || !source_is_app()) { errno = EAGAIN; return -1; }
    char *copy = malloc(len + 1);
    if (!copy) { errno = ENOMEM; return -1; }
    memcpy(copy, json, len);
    copy[len] = 0;
    wchar_t *w = vw_wide(copy);
    free(copy);
    bool ok = w && SUCCEEDED(ICoreWebView2_PostWebMessageAsString(g.web, w));
    free(w);
    if (!ok) { errno = EIO; return -1; }
    return 0;
}

void vessel_win_close(void) {
    if (!vw_thread_ok() || !va_thread_ok()) return;
    va_clear();
    vh_close();
    if (g.open) reset();
}

int32_t vessel_win_tell(const uint8_t *title, size_t title_len, const uint8_t *text, size_t text_len) {
    if (!title || !text || title_len > 1024 || text_len > VC_MAX_CONFIG || memchr(title, 0, title_len) ||
        memchr(text, 0, text_len)) {
        errno = EINVAL;
        return -1;
    }
    char *t = malloc(title_len + 1), *b = malloc(text_len + 1);
    wchar_t *wt = NULL, *wb = NULL;
    if (t && b) {
        memcpy(t, title, title_len);
        t[title_len] = 0;
        memcpy(b, text, text_len);
        b[text_len] = 0;
        wt = vw_wide(t);
        wb = vw_wide(b);
    }
    bool ok = wt && wb;
    if (ok) {
#ifdef VESSEL_TEST_HIDDEN
        fprintf(stderr, "TOLD %s: %s\n", t, b); /* a message box would be a real window */
        fflush(stderr);
#else
        /* it can come before any window of ours, so say here that we scale ourselves */
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        HANDLE context = va_modern_controls();
        ULONG_PTR cookie = 0;
        bool active = context != INVALID_HANDLE_VALUE && ActivateActCtx(context, &cookie);
        ok = MessageBoxW(NULL, wb, wt, MB_OK | MB_ICONWARNING | MB_SETFOREGROUND) != 0;
        if (active) DeactivateActCtx(0, cookie);
#endif
    }
    free(t);
    free(b);
    free(wt);
    free(wb);
    if (ok) return 0;
    errno = EINVAL;
    return -1;
}

int64_t vessel_win_exe_folder(uint8_t *out, size_t cap) {
    wchar_t path[2048];
    DWORD n = GetModuleFileNameW(NULL, path, 2048);
    if (!n || n >= 2048) { errno = EIO; return -1; }
    wchar_t *cut = wcsrchr(path, L'\\');
    if (cut) *cut = 0;
    char *utf8 = narrow(path, 2048);
    if (!utf8) { errno = EILSEQ; return -1; }
    size_t len = strlen(utf8);
    if (len > cap) {
        free(utf8);
        errno = ERANGE;
        return -1;
    }
    memcpy(out, utf8, len);
    free(utf8);
    return (int64_t)len;
}

#ifdef VESSEL_TEST_HIDDEN
HWND vwt_window(void) { return g.hwnd; }
const char *vwt_externals(void) { return externals; }

void vwt_pump(int ms) {
    ULONGLONG end = GetTickCount64() + (ULONGLONG)ms;
    MSG msg;
    while (GetTickCount64() < end) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) dispatch(&msg);
        MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
}

static char *cdp_result;
static bool cdp_done;

HANDLER(cdp_completed, ICoreWebView2CallDevToolsProtocolMethodCompletedHandler, HRESULT result,
        LPCWSTR json) {
    (void)self;
    cdp_result = SUCCEEDED(result) ? narrow(json, 32 * 1024 * 1024) : NULL;
    cdp_done = true;
    return S_OK;
}

char *vwt_cdp(const char *method, const char *params) {
    if (!g.web) return NULL;
    wchar_t *m = vw_wide(method), *p = vw_wide(params);
    ICoreWebView2CallDevToolsProtocolMethodCompletedHandler *h = make_handler(
        &cdp_completed_vtbl, &IID_ICoreWebView2CallDevToolsProtocolMethodCompletedHandler);
    cdp_done = false;
    cdp_result = NULL;
    if (m && p && h && SUCCEEDED(ICoreWebView2_CallDevToolsProtocolMethod(g.web, m, p, h)))
        for (int i = 0; i < 500 && !cdp_done; i++) vwt_pump(20);
    if (h) h_release(h);
    free(m);
    free(p);
    return cdp_result;
}

void vwt_settings(char *out, size_t cap) {
    ICoreWebView2Settings *s = NULL;
    ICoreWebView2Settings3 *s3 = NULL;
    BOOL devtools = -1, menus = -1, objects = -1, keys = -1;
    if (g.web && SUCCEEDED(ICoreWebView2_get_Settings(g.web, &s))) {
        ICoreWebView2Settings_get_AreDevToolsEnabled(s, &devtools);
        ICoreWebView2Settings_get_AreDefaultContextMenusEnabled(s, &menus);
        ICoreWebView2Settings_get_AreHostObjectsAllowed(s, &objects);
        if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(s, &IID_ICoreWebView2Settings3, (void **)&s3))) {
            ICoreWebView2Settings3_get_AreBrowserAcceleratorKeysEnabled(s3, &keys);
            ICoreWebView2Settings3_Release(s3);
        }
        ICoreWebView2Settings_Release(s);
    }
    snprintf(out, cap, "devtools=%d menus=%d hostobjects=%d accelerators=%d", devtools, menus, objects, keys);
}
#endif
