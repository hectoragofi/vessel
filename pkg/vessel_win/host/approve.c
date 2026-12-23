/* The native approval window. It is not modal: ask returns at once and the answer comes back
 * as an event. One window at a time, the others wait in line. Every path that is not a
 * deliberate click on an armed Approve button answers false. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include "core.h"
#include "vessel_win.h"
#include "win.h"

enum { ID_DENY = 100, ID_APPROVE, ID_TEXT, ID_HEADER, ID_PREVIEW };
#define ARM_TIMER 1
#define WM_DECIDED (WM_APP + 2)
#define WIDTH 680
#define HEIGHT 540

#ifdef VESSEL_TEST_HIDDEN
void (*vwt_on_dialog)(HWND dialog);
#endif

typedef struct {
    enum { FREE, WAITING, SHOWN, ANSWERED } state;
    uint64_t order; /* of asking while waiting, of answering once answered */
    char *id;
    wchar_t *text;
    size_t size; /* bytes of the request, while unanswered */
    bool preview;
    char *answer;
} request;

static request requests[VC_MAX_ASKS];
static uint64_t order;
static DWORD asking_thread;

static struct {
    HWND hwnd;
    request *item;
    bool decided, approved;
    DWORD armed_at;
    HFONT plain, bold, mono;
} shown;

static void show_next(void);

static HWND item(HWND hwnd, int id) { return GetDlgItem(hwnd, id); }

/* Approve goes grey for 700 ms; also again each time the dialog becomes active. */
static void arm(HWND hwnd) {
    EnableWindow(item(hwnd, ID_APPROVE), FALSE);
    shown.armed_at = GetTickCount();
    SetTimer(hwnd, ARM_TIMER, VC_ARM_MS + 20, NULL);
}

static void layout(HWND hwnd, UINT dpi) {
#define S(v) MulDiv((v), (int)dpi, 96)
    HFONT old[3] = {shown.plain, shown.bold, shown.mono};
    NONCLIENTMETRICSW m = {.cbSize = sizeof m};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0, dpi);
    shown.plain = CreateFontIndirectW(&m.lfMessageFont);
    m.lfMessageFont.lfWeight = FW_BOLD;
    shown.bold = CreateFontIndirectW(&m.lfMessageFont);
    shown.mono = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY,
                          FIXED_PITCH | FF_MODERN, L"Consolas");
    RECT c;
    GetClientRect(hwnd, &c);
    int w = c.right, h = c.bottom, gap = S(12);
    const struct { int id, x, y, cx, cy; HFONT font; } place[] = {
        {ID_HEADER, gap, gap, w - 2 * gap, S(36), shown.plain},
        {ID_PREVIEW, gap, S(52), w - 2 * gap, S(36), shown.bold},
        {ID_TEXT, gap, S(92), w - 2 * gap, h - S(92) - S(56), shown.mono},
        {ID_APPROVE, w - gap - S(230), h - S(44), S(110), S(32), shown.plain},
        {ID_DENY, w - gap - S(110), h - S(44), S(110), S(32), shown.plain},
    };
    for (size_t i = 0; i < sizeof place / sizeof *place; i++) {
        MoveWindow(item(hwnd, place[i].id), place[i].x, place[i].y, place[i].cx, place[i].cy, TRUE);
        SendMessageW(item(hwnd, place[i].id), WM_SETFONT, (WPARAM)place[i].font, TRUE);
    }
    for (int i = 0; i < 3; i++)
        if (old[i]) DeleteObject(old[i]);
#undef S
}

static void free_fonts(void) {
    if (shown.plain) DeleteObject(shown.plain);
    if (shown.bold) DeleteObject(shown.bold);
    if (shown.mono) DeleteObject(shown.mono);
}

static void release(request *r) {
    free(r->id);
    free(r->text);
    free(r->answer);
    *r = (request){0};
}

static void answer(request *r, bool approved) {
    free(r->text);
    r->text = NULL;
    r->size = 0;
    r->state = ANSWERED;
    r->order = ++order;
    r->answer = vt_answer_json(r->id, approved);
}

/* Takes the window down without saying anything about its request. */
static void close_window(void) {
    HWND hwnd = shown.hwnd;
    if (!hwnd) return;
    shown.hwnd = NULL; /* window_proc now ignores it */
    shown.item = NULL;
    DestroyWindow(hwnd);
    free_fonts();
    memset(&shown, 0, sizeof shown);
}

/* The window only records the choice; it is carried out from the message loop, not from
 * inside the button's own notification. */
static void decide(HWND hwnd, bool approved) {
    if (shown.decided) return;
    shown.decided = true;
    shown.approved = approved;
    PostMessageW(hwnd, WM_DECIDED, 0, 0);
}

static LRESULT CALLBACK dialog_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (hwnd == shown.hwnd) switch (msg) {
    case DM_GETDEFID: /* Enter presses Deny, wherever the focus is */
        return MAKELRESULT(ID_DENY, DC_HASDEFID);
    case WM_COMMAND:
        if (LOWORD(wp) == ID_APPROVE && HIWORD(wp) == BN_CLICKED && (HWND)lp == item(hwnd, ID_APPROVE) &&
            IsWindowEnabled((HWND)lp) && vt_may_approve(shown.armed_at, (DWORD)GetMessageTime()))
            decide(hwnd, true);
        else if (LOWORD(wp) == ID_DENY || LOWORD(wp) == IDCANCEL)
            decide(hwnd, false);
        return 0;
    case WM_DECIDED: {
        request *r = shown.item;
        bool approved = shown.decided && shown.approved;
        close_window();
        answer(r, approved);
        show_next();
        return 0;
    }
    case WM_TIMER:
        if (wp == ARM_TIMER) {
            KillTimer(hwnd, ARM_TIMER);
            EnableWindow(item(hwnd, ID_APPROVE), TRUE);
        }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) arm(hwnd);
        return 0;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        layout(hwnd, HIWORD(wp));
        return 0;
    }
    case WM_CLOSE:
        decide(hwnd, false);
        return 0;
    case WM_DESTROY: { /* destroyed by someone else */
        request *r = shown.item;
        shown.hwnd = NULL;
        free_fonts();
        memset(&shown, 0, sizeof shown);
        answer(r, false);
        show_next();
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool control(HWND parent, const wchar_t *cls, const wchar_t *text, DWORD style, DWORD ex, int id) {
    return CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, parent,
                           (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL) != NULL;
}

static size_t count(int state) {
    size_t n = 0;
    for (size_t i = 0; i < VC_MAX_ASKS; i++) n += state < 0 ? requests[i].state != FREE : requests[i].state == state;
    return n;
}

static void set_title(void) {
    wchar_t title[64];
    size_t waiting = count(WAITING);
    if (waiting) swprintf(title, 64, L"Approval needed (%zu more waiting)", waiting);
    else wcscpy(title, L"Approval needed");
    SetWindowTextW(shown.hwnd, title);
}

static bool show(request *r) {
    HINSTANCE module = GetModuleHandleW(NULL);
    WNDCLASSEXW wc = {.cbSize = sizeof wc, .lpfnWndProc = dialog_proc, .hInstance = module,
                      .lpszClassName = L"VesselApproval", .hCursor = LoadCursorW(NULL, IDC_ARROW),
                      .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1),
                      .hIcon = LoadIconW(NULL, IDI_WARNING)};
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
#ifdef VESSEL_TEST_HIDDEN
    DWORD ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
#else
    DWORD ex = WS_EX_TOPMOST | WS_EX_APPWINDOW; /* the page's window can't cover it */
#endif
    /* no owner: it stays up when the app's window is minimised, and is not part of it */
    HWND hwnd = CreateWindowExW(ex, wc.lpszClassName, L"Approval needed", style, CW_USEDEFAULT,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, NULL, NULL, module, NULL);
    if (!hwnd) return false;

    /* creation order is the Tab order: Deny first */
    bool ok =
        control(hwnd, L"BUTTON", L"Deny", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, ID_DENY) &&
        control(hwnd, L"BUTTON", L"Approve", BS_PUSHBUTTON | WS_TABSTOP | WS_DISABLED, 0, ID_APPROVE) &&
        control(hwnd, L"EDIT", L"",
                ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP,
                WS_EX_CLIENTEDGE, ID_TEXT) &&
        control(hwnd, L"STATIC",
                L"An agent is asking for your approval. The text in the box comes from the agent. "
                L"Vessel has not checked that it is true.", SS_NOPREFIX, 0, ID_HEADER) &&
        control(hwnd, L"STATIC",
                r->preview ? L"Preview: the box below lists what will change."
                           : L"No preview is available. Approving runs this command without showing "
                             L"what it will change.", SS_NOPREFIX, 0, ID_PREVIEW);
    /* size and font first, so that a long text is laid out only once */
    UINT dpi = GetDpiForWindow(hwnd);
    RECT box = {0, 0, MulDiv(WIDTH, (int)dpi, 96), MulDiv(HEIGHT, (int)dpi, 96)};
    AdjustWindowRectExForDpi(&box, style, FALSE, ex, dpi);
    MONITORINFO mi = {.cbSize = sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
    int w = box.right - box.left, h = box.bottom - box.top;
    if (ok) {
        SetWindowPos(hwnd, NULL, (mi.rcWork.left + mi.rcWork.right - w) / 2,
                     (mi.rcWork.top + mi.rcWork.bottom - h) / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        layout(hwnd, dpi);
        SendMessageW(item(hwnd, ID_TEXT), EM_SETLIMITTEXT, 0x7ffffffe, 0);
        /* if the box can't hold all of it, the owner must not approve what they can't read */
        ok = SetWindowTextW(item(hwnd, ID_TEXT), r->text) &&
             (size_t)GetWindowTextLengthW(item(hwnd, ID_TEXT)) == wcslen(r->text);
    }
    if (!ok) {
        DestroyWindow(hwnd);
        free_fonts();
        memset(&shown, 0, sizeof shown);
        return false;
    }

    shown.hwnd = hwnd;
    shown.item = r;
    r->state = SHOWN;
    set_title();
#ifndef VESSEL_TEST_HIDDEN
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetFocus(item(hwnd, ID_DENY));
    UpdateWindow(hwnd);
#endif
    arm(hwnd);
#ifdef VESSEL_TEST_HIDDEN
    if (vwt_on_dialog) vwt_on_dialog(hwnd);
#endif
    return true;
}

/* Shows the request that has waited longest. One that can't be shown is refused. */
static void show_next(void) {
    while (!shown.hwnd) {
        request *next = NULL;
        for (size_t i = 0; i < VC_MAX_ASKS; i++)
            if (requests[i].state == WAITING && (!next || requests[i].order < next->order)) next = &requests[i];
        if (!next) return;
        if (!show(next)) answer(next, false);
    }
}

static request *find(const char *id, size_t len) {
    for (size_t i = 0; i < VC_MAX_ASKS; i++)
        if (requests[i].state != FREE && strlen(requests[i].id) == len && !memcmp(requests[i].id, id, len))
            return &requests[i];
    return NULL;
}

static request *first_answer(void) {
    request *first = NULL;
    for (size_t i = 0; i < VC_MAX_ASKS; i++)
        if (requests[i].state == ANSWERED && (!first || requests[i].order < first->order)) first = &requests[i];
    return first;
}

/* ---- for vessel_win.c ---- */

bool va_active(void) { return count(-1) > 0; }

bool va_thread_ok(void) { return !va_active() || GetCurrentThreadId() == asking_thread; }

const char *va_peek(void) {
    request *r = first_answer();
    if (!r) return NULL;
    /* out of memory when it was answered: try again, and never turn it into a yes */
    if (!r->answer) r->answer = vt_answer_json(r->id, false);
    return r->answer;
}

void va_pop(void) {
    request *r = first_answer();
    if (r) release(r);
}

bool va_filter(MSG *msg) {
    HWND hwnd = shown.hwnd;
    if (!hwnd || (msg->hwnd != hwnd && !IsChild(hwnd, msg->hwnd))) return false;
    if (msg->message == WM_KEYDOWN && msg->wParam == VK_ESCAPE) {
        decide(hwnd, false);
        return true;
    }
    return IsDialogMessageW(hwnd, msg);
}

void va_deny_all(void) {
    request *current = shown.item;
    close_window();
    if (current) answer(current, false);
    for (size_t i = 0; i < VC_MAX_ASKS; i++)
        if (requests[i].state == WAITING) answer(&requests[i], false);
}

void va_clear(void) {
    close_window();
    for (size_t i = 0; i < VC_MAX_ASKS; i++) release(&requests[i]);
}

/* ---- the calls ---- */

int32_t vessel_win_ask(const uint8_t *json, size_t len) {
    enum { ID, CALLER, COMMAND, SUMMARY, DETAILS, PREVIEW, CHANGES, COUNT };
    enum { PATH, KIND, OLD, NEW, SIDES };
    static const vj_field change[SIDES] = {
        [PATH] = {.key = "path", .type = VJ_STRING, .required = true},
        [KIND] = {.key = "kind", .type = VJ_STRING, .required = true},
        [OLD] = {.key = "old", .type = VJ_STRING, .required = true},
        [NEW] = {.key = "new", .type = VJ_STRING, .required = true},
    };
    vj_field f[COUNT] = {
        [ID] = {.key = "id", .type = VJ_STRING, .required = true},
        [CALLER] = {.key = "caller", .type = VJ_STRING, .required = true},
        [COMMAND] = {.key = "command", .type = VJ_STRING, .required = true},
        [SUMMARY] = {.key = "summary", .type = VJ_STRING, .required = true},
        [DETAILS] = {.key = "details", .type = VJ_STRING, .required = true},
        [PREVIEW] = {.key = "preview", .type = VJ_BOOL, .required = true},
        [CHANGES] = {.key = "changes", .type = VJ_OBJECTS, .required = true, .item = change,
                     .width = SIDES, .max = VC_MAX_CHANGES},
    };
    if (!va_thread_ok() || !vw_thread_ok()) { errno = EPERM; return -1; }
    if (len > VC_MAX_ASK) { errno = EMSGSIZE; return -1; }
    if (!json || !vj_parse(json, len, f, COUNT)) { errno = EINVAL; return -1; }

    int err = EINVAL;
    vt_change *changes = NULL;
    char *utf8 = NULL;
    request *r = NULL;
    size_t total = len;
    for (size_t i = 0; i < VC_MAX_ASKS; i++) {
        total += requests[i].size;
        if (!r && requests[i].state == FREE) r = &requests[i];
    }
    if (!f[ID].len || f[ID].len > VC_MAX_ID) goto done;
    if (find(f[ID].str, f[ID].len)) { err = EEXIST; goto done; }
    if (!r || total > VC_MAX_ASK_TOTAL) { err = ENOBUFS; goto done; }

    size_t n = f[CHANGES].count;
    changes = malloc((n ? n : 1) * sizeof *changes);
    if (!changes) { err = ENOMEM; goto done; }
    for (size_t i = 0; i < n; i++) {
        const vj_field *row = f[CHANGES].rows + i * SIDES;
        changes[i] = (vt_change){row[PATH].str, row[KIND].str, row[OLD].str, row[NEW].str};
    }
    utf8 = vt_approval_text(f[CALLER].str, f[COMMAND].str, f[SUMMARY].str, f[DETAILS].str, changes, n);
    if (!utf8) goto done; /* e.g. a kind of change we don't know */

    r->id = _strdup(f[ID].str);
    r->text = vw_wide(utf8);
    if (!r->id || !r->text) {
        release(r);
        err = ENOMEM;
        goto done;
    }
    r->state = WAITING;
    r->order = ++order;
    r->size = len;
    r->preview = f[PREVIEW].boolean;
    asking_thread = GetCurrentThreadId();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (shown.hwnd) set_title();
    else show_next();
    err = 0;
done:
    free(utf8);
    free(changes);
    vj_free(f, COUNT);
    if (!err) return 0;
    errno = err;
    return -1;
}

int32_t vessel_win_ask_cancel(const uint8_t *id, size_t len) {
    if (!va_thread_ok() || !vw_thread_ok()) { errno = EPERM; return -1; }
    request *r = id ? find((const char *)id, len) : NULL;
    if (!r) { errno = ENOENT; return -1; }
    if (r == shown.item) close_window();
    release(r);
    show_next();
    return 0;
}
