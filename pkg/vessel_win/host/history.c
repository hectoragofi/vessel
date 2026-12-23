/* The owner's "Agent changes" window: what agents did, what it looked like, and undo. It only
 * shows what it is given and reports what the owner asks for; the core decides everything. The
 * page and agents have no way to it. It is not modal: the app and approvals go on. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <windows.h>
#include <commctrl.h>

#include "core.h"
#include "draw.h"
#include "model.h"
#include "vessel_win.h"
#include "win.h"

enum {
    ID_ENTRIES = 200, ID_SENTENCE, ID_STATE, ID_CHANGES, ID_UNDO, ID_CLEAR, ID_NOTICE,
    ID_QUESTION, ID_KEEP, ID_FORGET, ID_EMPTY, ID_ABOUT, ID_ENTRIES_LABEL, ID_CHANGES_LABEL,
};
#define WM_PICK (WM_APP + 4) /* the selection moved; handled once it has settled */
#define WIDTH 920
#define HEIGHT 620
#define MIN_WIDTH 760
#define MIN_HEIGHT 460
#define MARGIN 24
#define SIDE 300     /* the list of changes */
#define ENTRY 74     /* one of them */
#define MAX_ENTRIES 64
#define MAX_EVENTS 8
#define ID_CAP 64

#ifdef VESSEL_TEST_HIDDEN
extern int vwt_theme; /* approve.c, hidden build only */
#define THEME vwt_theme
#else
#define THEME 0
#endif

typedef struct {
    char id[ID_CAP];
    char who[400], when[64];
    char did[1200];
    char changed[700]; /* "" = can be undone */
} entry;

static struct {
    HWND hwnd;
    entry *items;
    size_t count;
    int at;           /* the selected one, or -1 */
    vm *diff;         /* what the entry `diff_of` did */
    char diff_of[ID_CAP];
    char notice[700];
    bool stored;      /* there is history to clear */
    bool confirming, filling, looking;
    vd_fonts fonts;
    vd_palette palette;
    HBRUSH window_brush;
    RECT list_box, diff_box;
    WNDPROC list_proc, words_proc;
} shown;

static char *events[MAX_EVENTS];
static size_t event_count;

static HWND item(int id) { return GetDlgItem(shown.hwnd, id); }

/* ---- what the owner asks for ---- */

/* `id` is one of ours or empty, so it needs no escaping. */
static void push(const char *what, const char *id) {
    char text[64 + ID_CAP];
    snprintf(text, sizeof text, "{\"do\":\"%s\",\"id\":\"%s\"}", what, id);
    if (event_count && !strcmp(events[event_count - 1], text)) return;
    if (event_count == MAX_EVENTS) return;
    char *copy = _strdup(text);
    if (copy) events[event_count++] = copy;
}

const char *vh_peek(void) { return event_count ? events[0] : NULL; }

void vh_pop(void) {
    if (!event_count) return;
    free(events[0]);
    memmove(events, events + 1, --event_count * sizeof *events);
}

void vh_asked(void) { push("open", ""); }

static bool selecting(void) {
    for (size_t i = 0; i < event_count; i++)
        if (!strncmp(events[i], "{\"do\":\"select\"", 14)) return true;
    return false;
}

static const char *picked(void) { return shown.at >= 0 && (size_t)shown.at < shown.count ? shown.items[shown.at].id : ""; }

static bool diff_is_picked(void) { return shown.diff && !strcmp(shown.diff_of, picked()); }

/* ---- words ---- */

/* Plain words for a screen reader: the marks around codes are left out. */
static void append_plain(wchar_t *out, int cap, const char *utf8) {
    char plain[2600];
    size_t n = 0;
    for (const char *p = utf8; *p && n + 1 < sizeof plain; p++)
        if (*p != VM_CODE_ON && *p != VM_CODE_OFF) plain[n++] = *p;
    plain[n] = 0;
    int at = (int)wcslen(out);
    if (at + 1 < cap && !MultiByteToWideChar(CP_UTF8, 0, plain, -1, out + at, cap - at)) out[cap - 1] = 0;
}

static void set_words(int id, const char *utf8) {
    wchar_t text[2048] = L"", old[2048];
    append_plain(text, 2048, utf8);
    GetWindowTextW(item(id), old, 2048);
    if (wcscmp(old, text)) SetWindowTextW(item(id), text);
    InvalidateRect(item(id), NULL, TRUE);
}

/* "Today 14:03", "Yesterday 09:12", "12 Dec 14:03", on this PC's clock. */
static void when(int64_t seconds, char *out, int cap) {
    time_t then = (time_t)seconds, now = time(NULL), before = now - 86400;
    struct tm a, b, c;
    out[0] = 0;
    if (localtime_s(&a, &then) || localtime_s(&b, &now) || localtime_s(&c, &before)) return;
    SYSTEMTIME at = {.wYear = (WORD)(a.tm_year + 1900), .wMonth = (WORD)(a.tm_mon + 1), .wDay = (WORD)a.tm_mday,
                     .wHour = (WORD)a.tm_hour, .wMinute = (WORD)a.tm_min};
    wchar_t day[40] = L"", clock[20] = L"";
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) wcscpy(day, L"Today");
    else if (a.tm_year == c.tm_year && a.tm_yday == c.tm_yday) wcscpy(day, L"Yesterday");
    else GetDateFormatEx(L"en-GB", 0, &at, L"d MMM", day, 40, NULL);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &at, NULL, clock, 20);
    wchar_t both[64];
    swprintf(both, 64, L"%ls %ls", day, clock);
    if (!WideCharToMultiByte(CP_UTF8, 0, both, -1, out, cap, NULL, NULL)) out[0] = 0;
}

static void state_of(const entry *e, char *out, size_t cap) {
    if (*e->changed) snprintf(out, cap, "Can\xe2\x80\x99t be undone: %s changed since", e->changed);
    else snprintf(out, cap, "Can be undone");
}

/* ---- what is shown ---- */

/* The one column is as wide as what the list shows, which a scroll bar makes narrower. */
static void fit_column(HWND list) {
    RECT in;
    GetClientRect(list, &in);
    SendMessageW(list, LVM_SETCOLUMNWIDTH, 0, in.right);
}

/* The width of a button that is only words, so its words stand at the margin. */
static int link_width(int id) {
    wchar_t label[64] = L"";
    GetWindowTextW(item(id), label, 64);
    SIZE size = {0};
    HDC dc = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(dc, shown.fonts.note_strong);
    GetTextExtentPoint32W(dc, label, (int)wcslen(label), &size);
    SelectObject(dc, old);
    DeleteDC(dc);
    return size.cx + VD(22, shown.fonts.dpi);
}

/* A control that went away or can't be pressed must not keep the keyboard. */
static void keep_focus(HWND at) {
    if (!at || GetParent(at) != shown.hwnd) return;
    if ((GetWindowLongW(at, GWL_STYLE) & WS_VISIBLE) && IsWindowEnabled(at)) return;
    SetFocus(shown.count ? item(ID_ENTRIES) : shown.hwnd);
}

static void show_part(int id, bool on) { ShowWindow(item(id), on ? SW_SHOWNA : SW_HIDE); }

/* Which controls show, what they say and what can be pressed. Nothing moves here. */
static void update(void) {
    HWND focus = GetFocus(); /* disabling a control takes the focus away, so ask first */
    bool some = shown.count != 0;
    show_part(ID_EMPTY, !some);
    show_part(ID_ABOUT, !some);
    show_part(ID_ENTRIES_LABEL, some);
    show_part(ID_ENTRIES, some);
    show_part(ID_SENTENCE, some);
    show_part(ID_STATE, some);
    show_part(ID_CHANGES_LABEL, some && diff_is_picked());
    show_part(ID_CHANGES, some && diff_is_picked());
    show_part(ID_UNDO, some && !shown.confirming);
    show_part(ID_CLEAR, (some || shown.stored) && !shown.confirming);
    show_part(ID_NOTICE, !shown.confirming && *shown.notice);
    show_part(ID_QUESTION, shown.confirming);
    show_part(ID_KEEP, shown.confirming);
    show_part(ID_FORGET, shown.confirming);
    if (some && shown.at >= 0) {
        const entry *e = &shown.items[shown.at];
        char words[2000], state[800];
        snprintf(words, sizeof words, "%s: %s", e->who, e->did);
        set_words(ID_SENTENCE, words);
        state_of(e, state, sizeof state);
        set_words(ID_STATE, state);
    }
    set_words(ID_NOTICE, shown.notice);
    EnableWindow(item(ID_UNDO), some && diff_is_picked() && !*shown.items[shown.at].changed);
    keep_focus(focus);
    InvalidateRect(shown.hwnd, NULL, TRUE);
}

static void fill_changes(void) {
    HWND list = item(ID_CHANGES);
    if (!shown.diff) return;
    RECT in;
    GetClientRect(list, &in);
    int text = in.right - shown.fonts.gutter - VD(14, shown.fonts.dpi) - GetSystemMetricsForDpi(SM_CXVSCROLL, shown.fonts.dpi);
    int cols = text > 0 ? text / shown.fonts.cell : 1;
    vm_wrap(shown.diff, (unsigned)(cols < 400 ? cols : 400));
    SendMessageW(list, LVM_SETITEMCOUNT, vm_count(shown.diff), LVSICF_NOSCROLL);
    fit_column(list);
    InvalidateRect(list, NULL, TRUE);
}

static void layout(void) {
    UINT dpi = shown.fonts.dpi;
#define S(x) VD((x), dpi)
    RECT c;
    GetClientRect(shown.hwnd, &c);
    int w = c.right, h = c.bottom, m = S(MARGIN);
    int foot = h - S(16) - S(38), bottom = foot - S(10);
    shown.list_box = (RECT){m, S(20), m + S(SIDE), bottom};
    MoveWindow(item(ID_ENTRIES), m + S(1), S(20) + S(6), S(SIDE) - S(2), bottom - S(6) - S(20) - S(6), TRUE);
    int x = m + S(SIDE) + S(20), rw = w - m - x;
    MoveWindow(item(ID_SENTENCE), x, S(20), rw, S(46), TRUE);
    MoveWindow(item(ID_STATE), x, S(70), rw, S(20), TRUE);
    shown.diff_box = (RECT){x, S(100), w - m, bottom};
    MoveWindow(item(ID_CHANGES), x + S(1), S(108), rw - S(2), bottom - S(8) - S(108), TRUE);

    /* each button's window has 3 units around it for the focus ring */
    MoveWindow(item(ID_UNDO), w - m + S(3) - S(178), foot, S(178), S(40), TRUE);
    MoveWindow(item(ID_CLEAR), m - S(11), foot, link_width(ID_CLEAR), S(40), TRUE);
    MoveWindow(item(ID_NOTICE), x, foot + S(2), rw - S(190), S(36), TRUE);
    /* Keep stands where Clear did, so a second click there deletes nothing */
    MoveWindow(item(ID_KEEP), m - S(3), foot, S(112), S(40), TRUE);
    MoveWindow(item(ID_QUESTION), m + S(122), foot + S(2), w - 2 * m - S(122) - S(186), S(36), TRUE);
    MoveWindow(item(ID_FORGET), w - m + S(3) - S(178), foot, S(178), S(40), TRUE);

    MoveWindow(item(ID_EMPTY), m, h / 2 - S(48), w - 2 * m, S(32), TRUE);
    MoveWindow(item(ID_ABOUT), m, h / 2 - S(8), w - 2 * m, S(44), TRUE);

    fit_column(item(ID_ENTRIES));
    fill_changes();
    update();
#undef S
}

static void select_row(void) {
    if (shown.at < 0) return;
    shown.filling = true;
    LVITEMW focus = {.state = LVIS_FOCUSED | LVIS_SELECTED, .stateMask = LVIS_FOCUSED | LVIS_SELECTED};
    SendMessageW(item(ID_ENTRIES), LVM_SETITEMSTATE, (WPARAM)shown.at, (LPARAM)&focus);
    SendMessageW(item(ID_ENTRIES), LVM_ENSUREVISIBLE, (WPARAM)shown.at, FALSE);
    shown.filling = false;
}

static void pick(void) {
    int at = (int)SendMessageW(item(ID_ENTRIES), LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED);
    if (at < 0) { /* a click below the last one: keep what was selected */
        select_row();
        return;
    }
    if (at == shown.at) return;
    shown.at = at;
    shown.notice[0] = 0;
    update();
    InvalidateRect(item(ID_ENTRIES), NULL, FALSE);
    if (!diff_is_picked()) push("select", picked());
}

/* ---- drawing ---- */

static void draw_entry(const DRAWITEMSTRUCT *d) {
    if (d->itemID >= shown.count) return;
    const entry *e = &shown.items[d->itemID];
    const vd_palette *p = &shown.palette;
    UINT dpi = shown.fonts.dpi;
    bool selected = (int)d->itemID == shown.at;
    bool focused = selected && GetFocus() == d->hwndItem;
    COLORREF ink = p->ink, quiet = p->quiet, warn = p->warn, fill = p->paper;
    vd_fill(d->hDC, &d->rcItem, p->paper);
    RECT box = d->rcItem;
    InflateRect(&box, -VD(6, dpi), -VD(2, dpi));
    if (selected) {
        fill = p->contrast ? p->accent : p->hover;
        if (p->contrast) ink = quiet = warn = p->on_danger;
        vd_box(d->hDC, &box, VD(8, dpi), p->paper, fill, focused ? p->accent : fill, focused ? VD(2, dpi) : 0);
    }
    RECT r = box;
    InflateRect(&r, -VD(10, dpi), -VD(6, dpi));
    /* the time keeps its place; a long name gives way to it */
    RECT at = {r.left, r.top, r.right, r.top + VD(18, dpi)};
    SIZE size = {0};
    wchar_t time_words[64] = L"";
    append_plain(time_words, 64, e->when);
    HGDIOBJ old = SelectObject(d->hDC, shown.fonts.note);
    GetTextExtentPoint32W(d->hDC, time_words, (int)wcslen(time_words), &size);
    SelectObject(d->hDC, old);
    vd_text(d->hDC, &at, e->when, shown.fonts.note, quiet, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    RECT who = {r.left, r.top, r.right - size.cx - VD(8, dpi), r.top + VD(18, dpi)};
    vd_marked(d->hDC, p, &who, e->who, shown.fonts.note_strong, ink, VD(18, dpi), 1);
    /* one line: the sentence beside the list has it whole */
    RECT did = {r.left, r.top + VD(21, dpi), r.right, r.top + VD(39, dpi)};
    vd_marked(d->hDC, p, &did, e->did, shown.fonts.body, ink, VD(18, dpi), 1);
    RECT state = {r.left, r.bottom - VD(16, dpi), r.right, r.bottom};
    vd_text(d->hDC, &state, *e->changed ? "Can\xe2\x80\x99t be undone" : "Can be undone",
            *e->changed ? shown.fonts.note_strong : shown.fonts.note, *e->changed ? warn : quiet,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

static void draw_words(const DRAWITEMSTRUCT *d) {
    const vd_palette *p = &shown.palette;
    UINT dpi = shown.fonts.dpi;
    vd_fill(d->hDC, &d->rcItem, p->window);
    if (shown.at < 0) return;
    const entry *e = &shown.items[shown.at];
    if (d->CtlID == ID_SENTENCE) {
        char words[2000];
        snprintf(words, sizeof words, "%s: %s", e->who, e->did);
        vd_marked(d->hDC, p, &d->rcItem, words, shown.fonts.heading, p->ink, VD(23, dpi), 2);
    } else {
        char words[800];
        state_of(e, words, sizeof words);
        vd_marked(d->hDC, p, &d->rcItem, words, shown.fonts.body, *e->changed ? p->warn : p->quiet,
                  VD(20, dpi), 1);
    }
}

static void draw_button(const DRAWITEMSTRUCT *d) {
    wchar_t label[64];
    GetWindowTextW(d->hwndItem, label, 64);
    vd_button_kind kind = d->CtlID == ID_UNDO ? VD_PRIMARY : d->CtlID == ID_FORGET ? VD_DANGER
                          : d->CtlID == ID_CLEAR ? VD_LINK : VD_PLAIN;
    vd_button(d->hDC, &shown.palette, &shown.fonts, &d->rcItem, label, kind, shown.palette.window,
              (d->itemState & ODS_DISABLED) != 0, (d->itemState & ODS_SELECTED) != 0, GetFocus() == d->hwndItem);
}

static void draw_change(const DRAWITEMSTRUCT *d) {
    vm_row row;
    if (!shown.diff || !vm_get(shown.diff, d->itemID, &row)) return;
    bool focused = GetFocus() == d->hwndItem &&
                   (SendMessageW(d->hwndItem, LVM_GETITEMSTATE, d->itemID, LVIS_FOCUSED) & LVIS_FOCUSED);
    vd_row(d->hDC, &shown.palette, &shown.fonts, &d->rcItem, &row, focused);
}

static void paint(HDC dc) {
    UINT dpi = shown.fonts.dpi;
    const vd_palette *p = &shown.palette;
    RECT c;
    GetClientRect(shown.hwnd, &c);
    vd_fill(dc, &c, p->window);
    if (!shown.count) return;
    vd_box(dc, &shown.list_box, VD(10, dpi), p->window, p->paper, p->line, VD(1, dpi));
    vd_box(dc, &shown.diff_box, VD(10, dpi), p->window, p->paper, p->line, VD(1, dpi));
}

/* The spoken words of a list row, and the paper below the last one. */
static LRESULT notify(NMHDR *n) {
    bool entries = n->idFrom == ID_ENTRIES;
    if (!entries && n->idFrom != ID_CHANGES) return 0;
    size_t count = entries ? shown.count : shown.diff ? vm_count(shown.diff) : 0;
    if (n->code == NM_CUSTOMDRAW) {
        NMLVCUSTOMDRAW *d = (NMLVCUSTOMDRAW *)n;
        if (d->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYPOSTPAINT;
        if (d->nmcd.dwDrawStage != CDDS_POSTPAINT) return CDRF_DODEFAULT;
        RECT all, last = {.left = LVIR_BOUNDS};
        GetClientRect(n->hwndFrom, &all);
        if (count && SendMessageW(n->hwndFrom, LVM_GETITEMRECT, count - 1, (LPARAM)&last) && last.bottom < all.bottom) {
            if (last.bottom > all.top) all.top = last.bottom;
            vd_fill(d->nmcd.hdc, &all, shown.palette.paper);
        }
        return CDRF_DODEFAULT;
    }
    if (n->code == LVN_GETDISPINFOW) {
        NMLVDISPINFOW *d = (NMLVDISPINFOW *)n;
        size_t i = (size_t)d->item.iItem;
        if (!(d->item.mask & LVIF_TEXT) || d->item.cchTextMax <= 0 || i >= count) return 0;
        d->item.pszText[0] = 0;
        if (entries) {
            const entry *e = &shown.items[i];
            char words[2200], state[800];
            state_of(e, state, sizeof state);
            snprintf(words, sizeof words, "%s, %s. %s. %s.", e->who, e->when, e->did, state);
            append_plain(d->item.pszText, d->item.cchTextMax, words);
        } else {
            char spoken[2048];
            vm_spoken(shown.diff, i, spoken, sizeof spoken);
            append_plain(d->item.pszText, d->item.cchTextMax, spoken);
        }
        return 0;
    }
    if (entries) {
        if (n->code == LVN_ITEMCHANGED || n->code == NM_CLICK) {
            if (!shown.filling) PostMessageW(shown.hwnd, WM_PICK, 0, 0);
        }
        return 0;
    }
    int row = -1;
    if (n->code == NM_CLICK) row = ((NMITEMACTIVATE *)n)->iItem;
    else if (n->code == LVN_KEYDOWN) {
        WORD key = ((NMLVKEYDOWN *)n)->wVKey;
        if (key == VK_SPACE || key == VK_RIGHT)
            row = (int)SendMessageW(n->hwndFrom, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_FOCUSED);
    }
    if (row >= 0 && shown.diff && vm_open(shown.diff, (size_t)row)) {
        SendMessageW(n->hwndFrom, LVM_SETITEMCOUNT, vm_count(shown.diff), LVSICF_NOSCROLL);
        fit_column(n->hwndFrom);
        InvalidateRect(n->hwndFrom, NULL, FALSE);
    }
    return 0;
}

static void confirm(bool on) {
    shown.confirming = on;
    update();
#ifndef VESSEL_TEST_HIDDEN
    SetFocus(on ? item(ID_KEEP) : shown.count ? item(ID_ENTRIES) : shown.hwnd);
#endif
}

/* ---- the window ---- */

static void apply_theme(void) {
    vd_palette_load(&shown.palette, THEME);
    if (shown.window_brush) DeleteObject(shown.window_brush);
    shown.window_brush = CreateSolidBrush(shown.palette.window);
    typedef HRESULT(WINAPI * attribute_fn)(HWND, DWORD, LPCVOID, DWORD);
    attribute_fn attribute = (attribute_fn)(void *)vw_entry(L"dwmapi.dll", "DwmSetWindowAttribute");
    BOOL dark = shown.palette.dark;
    if (attribute) attribute(shown.hwnd, 20 /* dark title bar */, &dark, sizeof dark);
    typedef HRESULT(WINAPI * theme_fn)(HWND, LPCWSTR, LPCWSTR);
    theme_fn theme = (theme_fn)(void *)vw_entry(L"uxtheme.dll", "SetWindowTheme");
    int lists[] = {ID_ENTRIES, ID_CHANGES};
    for (int i = 0; i < 2; i++) {
        if (theme) theme(item(lists[i]), shown.palette.dark ? L"DarkMode_Explorer" : L"Explorer", NULL);
        SendMessageW(item(lists[i]), LVM_SETBKCOLOR, 0, shown.palette.paper);
    }
    RedrawWindow(shown.hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

static void fonts(void) {
    int body[] = {ID_STATE, ID_NOTICE, ID_QUESTION, ID_ABOUT};
    for (int i = 0; i < 4; i++) SendMessageW(item(body[i]), WM_SETFONT, (WPARAM)shown.fonts.body, FALSE);
    SendMessageW(item(ID_EMPTY), WM_SETFONT, (WPARAM)shown.fonts.title, FALSE);
}

/* A list learns its row height when it thinks it moved. */
static void measure(int id) {
    WINDOWPOS moved = {.hwnd = item(id), .flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE};
    SendMessageW(moved.hwnd, WM_WINDOWPOSCHANGED, 0, (LPARAM)&moved);
}

static void forget(void) {
    vd_fonts_free(&shown.fonts);
    if (shown.window_brush) DeleteObject(shown.window_brush);
    vm_free(shown.diff);
    free(shown.items);
    memset(&shown, 0, sizeof shown);
}

static void close_window(void) {
    HWND hwnd = shown.hwnd;
    if (!hwnd) return;
    shown.hwnd = NULL; /* the window proc ignores it from here */
    DestroyWindow(hwnd);
    forget();
}

void vh_close(void) {
    close_window();
    while (event_count) vh_pop();
}

static LRESULT CALLBACK history_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (hwnd == shown.hwnd) switch (msg) {
    case DM_GETDEFID: /* Enter presses nothing by itself */
        return MAKELRESULT(0, DC_HASDEFID);
    case WM_COMMAND:
        if (HIWORD(wp) != BN_CLICKED || (HWND)lp != item(LOWORD(wp))) {
            if (LOWORD(wp) == IDCANCEL) {
                if (shown.confirming) confirm(false);
                else close_window();
            }
            return 0;
        }
        if (!IsWindowEnabled((HWND)lp)) return 0;
        if (LOWORD(wp) == ID_UNDO && !shown.confirming) push("undo", picked());
        else if (LOWORD(wp) == ID_CLEAR && !shown.confirming) confirm(true);
        else if (LOWORD(wp) == ID_KEEP) confirm(false);
        else if (LOWORD(wp) == ID_FORGET && shown.confirming) {
            push("clear", "");
            confirm(false);
        }
        return 0;
    case WM_PICK:
        pick();
        return 0;
    case WM_ACTIVATE: /* files may have changed while the owner was elsewhere */
        if (LOWORD(wp) != WA_INACTIVE) push("refresh", "");
        return 0;
    case WM_ERASEBKGND:
        paint((HDC)wp);
        return 1;
    case WM_PRINTCLIENT:
        paint((HDC)wp);
        return 0;
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT *m = (MEASUREITEMSTRUCT *)lp;
        m->itemHeight = (UINT)(m->CtlID == ID_ENTRIES ? VD(ENTRY, shown.fonts.dpi) : shown.fonts.row);
        return TRUE;
    }
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT *d = (const DRAWITEMSTRUCT *)lp;
        if (wp == ID_ENTRIES) draw_entry(d);
        else if (wp == ID_CHANGES) draw_change(d);
        else draw_button(d);
        return TRUE;
    }
    case WM_CTLCOLORSTATIC: {
        int id = GetDlgCtrlID((HWND)lp);
        const vd_palette *p = &shown.palette;
        SetTextColor((HDC)wp, id == ID_EMPTY ? p->ink : id == ID_NOTICE ? p->warn : p->quiet);
        SetBkColor((HDC)wp, p->window);
        return (LRESULT)shown.window_brush;
    }
    case WM_NOTIFY:
        return notify((NMHDR *)lp);
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED && item(ID_ENTRIES)) layout();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize = (POINT){VD(MIN_WIDTH, shown.fonts.dpi), VD(MIN_HEIGHT, shown.fonts.dpi)};
        mm->ptMaxTrackSize = (POINT){32000, 32000};
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        vd_fonts_load(&shown.fonts, HIWORD(wp));
        fonts();
        measure(ID_ENTRIES);
        measure(ID_CHANGES);
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        apply_theme();
        return 0;
    case WM_CLOSE:
        close_window();
        return 0;
    case WM_DESTROY: /* destroyed by someone else */
        shown.hwnd = NULL;
        forget();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool control(const wchar_t *cls, const char *text, DWORD style, int id) {
    wchar_t w[256];
    if (!MultiByteToWideChar(CP_UTF8, 0, text, -1, w, 256)) return false;
    return CreateWindowExW(0, cls, w, WS_CHILD | style, 0, 0, 0, 0, shown.hwnd, (HMENU)(INT_PTR)id,
                           GetModuleHandleW(NULL), NULL) != NULL;
}

/* The two lines above the changes stay ordinary text to a screen reader (an owner-drawn static is
 * a picture to it), and are painted here. */
static LRESULT CALLBACK words_proc(HWND at, UINT msg, WPARAM wp, LPARAM lp) {
    DRAWITEMSTRUCT d = {.CtlID = (UINT)GetDlgCtrlID(at), .hwndItem = at, .hDC = (HDC)wp};
    GetClientRect(at, &d.rcItem);
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PRINTCLIENT) {
        draw_words(&d);
        return 0;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT paint;
        d.hDC = BeginPaint(at, &paint);
        draw_words(&d);
        EndPaint(at, &paint);
        return 0;
    }
    LRESULT done = CallWindowProcW(shown.words_proc, at, msg, wp, lp);
    if (msg == WM_SETTEXT) InvalidateRect(at, NULL, FALSE); /* it paints itself its own way */
    return done;
}

/* The changes, reached with the keyboard, show where they are. */
static LRESULT CALLBACK changes_proc(HWND list, UINT msg, WPARAM wp, LPARAM lp) {
    WNDPROC base = shown.list_proc;
    LRESULT result = CallWindowProcW(base, list, msg, wp, lp);
    if (msg == WM_SETFOCUS && CallWindowProcW(base, list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_FOCUSED) < 0) {
        LVITEMW first = {.state = LVIS_FOCUSED | LVIS_SELECTED, .stateMask = LVIS_FOCUSED | LVIS_SELECTED};
        WPARAM top = (WPARAM)CallWindowProcW(base, list, LVM_GETTOPINDEX, 0, 0);
        CallWindowProcW(base, list, LVM_SETITEMSTATE, top, (LPARAM)&first);
    }
    return result;
}

/* Creation order is the Tab order and the order a screen reader goes in, and a static before a
 * list is its label. */
static bool controls(void) {
    ULONG_PTR cookie = 0;
    HANDLE context = va_modern_controls();
    bool active = context != INVALID_HANDLE_VALUE && ActivateActCtx(context, &cookie);
    typedef BOOL(WINAPI * init_fn)(const INITCOMMONCONTROLSEX *);
    HMODULE library = LoadLibraryW(L"comctl32.dll");
    init_fn init = library ? (init_fn)(void *)GetProcAddress(library, "InitCommonControlsEx") : NULL;
    INITCOMMONCONTROLSEX classes = {sizeof classes, ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    if (init) init(&classes);
    const DWORD button = BS_OWNERDRAW | WS_TABSTOP, words = SS_NOPREFIX | SS_EDITCONTROL;
    const DWORD list = LVS_REPORT | LVS_OWNERDATA | LVS_OWNERDRAWFIXED | LVS_NOCOLUMNHEADER | LVS_SINGLESEL |
                       LVS_SHOWSELALWAYS | WS_TABSTOP;
    /* a static of no size before a list is the name a screen reader gives it */
    bool ok = control(L"STATIC", "Agent changes", words, ID_ENTRIES_LABEL) &&
              control(WC_LISTVIEWW, "Agent changes", list, ID_ENTRIES) &&
              control(L"STATIC", "", words, ID_SENTENCE) &&
              control(L"STATIC", "", words, ID_STATE) &&
              control(L"STATIC", "What changed", words, ID_CHANGES_LABEL) &&
              control(WC_LISTVIEWW, "What changed", list, ID_CHANGES) &&
              control(L"BUTTON", "Undo this change", button, ID_UNDO) &&
              control(L"BUTTON", "Clear history\xe2\x80\xa6", button, ID_CLEAR) &&
              control(L"STATIC", "", words, ID_NOTICE) &&
              control(L"STATIC", "Delete the whole history? The old and new text kept in it goes, and these changes "
                                 "can no longer be undone.", words, ID_QUESTION) &&
              control(L"BUTTON", "Keep history", button, ID_KEEP) &&
              control(L"BUTTON", "Delete history", button, ID_FORGET) &&
              control(L"STATIC", "No agent changes", words | SS_CENTER, ID_EMPTY) &&
              control(L"STATIC", "The last 20 changes you approve from an agent show up here\nfor up to 30 days, and you can undo them.",
                      words | SS_CENTER, ID_ABOUT);
    int lists[] = {ID_ENTRIES, ID_CHANGES};
    for (int i = 0; ok && i < 2; i++) {
        LVCOLUMNW column = {.mask = LVCF_WIDTH, .cx = 100};
        ok = SendMessageW(item(lists[i]), LVM_INSERTCOLUMNW, 0, (LPARAM)&column) == 0;
        SendMessageW(item(lists[i]), LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT);
    }
    int lines[] = {ID_SENTENCE, ID_STATE};
    for (int i = 0; ok && i < 2; i++)
        shown.words_proc = (WNDPROC)SetWindowLongPtrW(item(lines[i]), GWLP_WNDPROC, (LONG_PTR)words_proc);
    if (ok) shown.list_proc = (WNDPROC)SetWindowLongPtrW(item(ID_CHANGES), GWLP_WNDPROC, (LONG_PTR)changes_proc);
    if (active) DeactivateActCtx(0, cookie);
    return ok;
}

static bool create(void) {
    HINSTANCE module = GetModuleHandleW(NULL);
    WNDCLASSEXW wc = {.cbSize = sizeof wc, .lpfnWndProc = history_proc, .hInstance = module,
                      .lpszClassName = L"VesselHistory", .hCursor = LoadCursorW(NULL, IDC_ARROW),
                      .hIcon = LoadIconW(NULL, IDI_APPLICATION)};
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
#ifdef VESSEL_TEST_HIDDEN
    DWORD ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
#else
    DWORD ex = 0; /* never on top: an approval opens in front of it */
#endif
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HWND hwnd = CreateWindowExW(ex, wc.lpszClassName, L"Agent changes", style, CW_USEDEFAULT, CW_USEDEFAULT,
                                CW_USEDEFAULT, CW_USEDEFAULT, NULL, NULL, module, NULL);
    if (!hwnd) return false;
    memset(&shown, 0, sizeof shown);
    shown.at = -1;
    /* shown.hwnd is set for item(), the window proc only acts once the controls exist */
    vd_fonts_load(&shown.fonts, GetDpiForWindow(hwnd));
    shown.hwnd = hwnd;
    if (!controls()) {
        close_window();
        return false;
    }
    fonts();
    measure(ID_ENTRIES);
    measure(ID_CHANGES);
    MONITORINFO mi = {.cbSize = sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
    UINT dpi = shown.fonts.dpi;
    RECT r = {0, 0, VD(WIDTH, dpi), VD(HEIGHT, dpi)};
    AdjustWindowRectExForDpi(&r, style, FALSE, ex, dpi);
    int w = r.right - r.left, h = r.bottom - r.top;
    int max_w = mi.rcWork.right - mi.rcWork.left, max_h = mi.rcWork.bottom - mi.rcWork.top;
    w = w < max_w ? w : max_w;
    h = h < max_h ? h : max_h;
    SetWindowPos(hwnd, NULL, (mi.rcWork.left + mi.rcWork.right - w) / 2, (mi.rcWork.top + mi.rcWork.bottom - h) / 2,
                 w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    apply_theme();
    layout();
    return true;
}

#ifndef VESSEL_TEST_HIDDEN
/* Keeps a window off the screen while it is visible but not yet painted. */
static void cloak(BOOL on) {
    typedef HRESULT(WINAPI * attribute_fn)(HWND, DWORD, LPCVOID, DWORD);
    attribute_fn attribute = (attribute_fn)(void *)vw_entry(L"dwmapi.dll", "DwmSetWindowAttribute");
    if (attribute) attribute(shown.hwnd, 13 /* DWMWA_CLOAK */, &on, sizeof on);
}
#endif

static void front(void) {
#ifndef VESSEL_TEST_HIDDEN
    /* A new window would be white until the loop gets to its painting: paint it first. */
    bool fresh = !IsWindowVisible(shown.hwnd);
    if (fresh) cloak(TRUE);
    ShowWindow(shown.hwnd, IsIconic(shown.hwnd) ? SW_RESTORE : SW_SHOW);
    RedrawWindow(shown.hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    if (fresh) cloak(FALSE);
    SetForegroundWindow(shown.hwnd);
    SetFocus(shown.count ? item(ID_ENTRIES) : shown.hwnd);
#endif
}

bool vh_filter(MSG *msg) {
    HWND hwnd = shown.hwnd;
    if (!hwnd || (msg->hwnd != hwnd && !IsChild(hwnd, msg->hwnd))) return false;
    if (msg->message == WM_KEYDOWN) {
        if (msg->wParam == VK_ESCAPE) {
            if (shown.confirming) confirm(false);
            else close_window();
            return true;
        }
        if (msg->wParam == VK_RETURN) { /* presses the button that has the focus, and nothing else */
            wchar_t cls[16];
            if (GetClassNameW(msg->hwnd, cls, 16) && !_wcsicmp(cls, L"Button"))
                SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(msg->hwnd), BN_CLICKED), (LPARAM)msg->hwnd);
            return true;
        }
    }
    return IsDialogMessageW(hwnd, msg);
}

/* ---- the call ---- */

/* Ids come back to the core in events: digits, letters and dashes only. */
static bool plain_id(const char *s) {
    if (strlen(s) >= ID_CAP) return false;
    for (; *s; s++)
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'z') || *s == '-')) return false;
    return true;
}

enum { E_ID, E_TIME, E_CALLER, E_CHANGED, E_MORE, E_COUNT };
enum { F_ENTRY, F_PATH, F_KIND, F_COUNT };
enum { PATH, KIND, OLD, NEW, SIDES };
enum { OPEN, ENTRIES, FILES, SELECTED, DIFF, NOTICE, STORED, COUNT };

static bool entry_of(entry *e, const vj_field *row, const vj_field *files, size_t file_count, vm_file *room) {
    if (!row[E_ID].len || !plain_id(row[E_ID].str)) return false;
    strcpy(e->id, row[E_ID].str);
    vm_who(row[E_CALLER].str, e->who, sizeof e->who);
    when(row[E_TIME].num, e->when, sizeof e->when);
    size_t n = 0;
    for (size_t i = 0; i < file_count; i++) {
        const vj_field *f = files + i * F_COUNT;
        if (!strcmp(f[F_ENTRY].str, e->id)) room[n++] = (vm_file){f[F_PATH].str, f[F_KIND].str};
    }
    vm_did(room, n, row[E_MORE].num > 0 ? (size_t)row[E_MORE].num : 0, e->did, sizeof e->did);
    e->changed[0] = 0;
    if (row[E_CHANGED].len) vm_path(row[E_CHANGED].str, e->changed, sizeof e->changed);
    return true;
}

static vm *diff_of(const vj_field *diff) {
    size_t n = diff->count;
    vt_change *changes = malloc((n ? n : 1) * sizeof *changes);
    if (!changes) return NULL;
    for (size_t i = 0; i < n; i++) {
        const vj_field *row = diff->rows + i * SIDES;
        changes[i] = (vt_change){row[PATH].str, row[KIND].str, row[OLD].str, row[NEW].str};
    }
    vm_input in = {.caller = "", .command = "", .summary = "", .details = "", .changes = changes, .count = n,
                   .preview = true, .bare = true};
    vm *view = vm_build(&in);
    free(changes);
    return view;
}

int32_t vessel_win_history(const uint8_t *json, size_t len) {
    static const vj_field entry_keys[E_COUNT] = {
        [E_ID] = {.key = "id", .type = VJ_STRING, .required = true},
        [E_TIME] = {.key = "time", .type = VJ_INT, .required = true},
        [E_CALLER] = {.key = "caller", .type = VJ_STRING, .required = true},
        [E_CHANGED] = {.key = "changed", .type = VJ_STRING, .required = true},
        [E_MORE] = {.key = "more", .type = VJ_INT, .required = true},
    };
    static const vj_field file_keys[F_COUNT] = {
        [F_ENTRY] = {.key = "entry", .type = VJ_STRING, .required = true},
        [F_PATH] = {.key = "path", .type = VJ_STRING, .required = true},
        [F_KIND] = {.key = "kind", .type = VJ_STRING, .required = true},
    };
    static const vj_field side_keys[SIDES] = {
        [PATH] = {.key = "path", .type = VJ_STRING, .required = true},
        [KIND] = {.key = "kind", .type = VJ_STRING, .required = true},
        [OLD] = {.key = "old", .type = VJ_STRING, .required = true},
        [NEW] = {.key = "new", .type = VJ_STRING, .required = true},
    };
    vj_field f[COUNT] = {
        /* false: only bring an open window up to date */
        [OPEN] = {.key = "open", .type = VJ_BOOL, .required = true},
        [ENTRIES] = {.key = "entries", .type = VJ_OBJECTS, .required = true, .item = entry_keys, .width = E_COUNT,
                     .max = MAX_ENTRIES},
        [FILES] = {.key = "files", .type = VJ_OBJECTS, .required = true, .item = file_keys, .width = F_COUNT,
                   .max = VC_MAX_CHANGES},
        [SELECTED] = {.key = "selected", .type = VJ_STRING, .required = true},
        /* left out when the window already has the selected entry's */
        [DIFF] = {.key = "diff", .type = VJ_OBJECTS, .item = side_keys, .width = SIDES, .max = VC_MAX_CHANGES},
        [NOTICE] = {.key = "notice", .type = VJ_STRING, .required = true},
        [STORED] = {.key = "stored", .type = VJ_BOOL, .required = true},
    };
    if (!va_thread_ok() || !vw_thread_ok()) { errno = EPERM; return -1; }
    if (len > VC_MAX_ASK) { errno = EMSGSIZE; return -1; }
    if (!json || !vj_parse(json, len, f, COUNT)) { errno = EINVAL; return -1; }
    int err = 0;
    entry *items = NULL;
    vm_file *room = NULL;
    if (!shown.hwnd && !f[OPEN].boolean) { err = ENOENT; goto done; }
    size_t n = f[ENTRIES].count;
    items = calloc(n ? n : 1, sizeof *items);
    room = malloc((f[FILES].count ? f[FILES].count : 1) * sizeof *room);
    if (!items || !room) { err = ENOMEM; goto done; }
    int at = n ? 0 : -1;
    /* if the owner has moved on since this was asked for, the selection stays where it is */
    const char *wanted = shown.hwnd && selecting() ? picked() : f[SELECTED].str;
    for (size_t i = 0; i < n; i++) {
        if (!entry_of(&items[i], f[ENTRIES].rows + i * E_COUNT, f[FILES].rows, f[FILES].count, room)) {
            err = EINVAL;
            goto done;
        }
        if (!strcmp(items[i].id, wanted)) at = (int)i;
    }
    bool fresh = !shown.hwnd;
    if (fresh && !create()) { err = EIO; goto done; }

    free(shown.items);
    shown.items = items;
    items = NULL;
    shown.count = n;
    shown.at = at;
    shown.stored = f[STORED].boolean;
    if (!n) shown.confirming = false;
    snprintf(shown.notice, sizeof shown.notice, "%s", f[NOTICE].str);
    /* what an entry did never changes, so the same one keeps its view and open folds */
    if (f[DIFF].present && at >= 0 && !strcmp(picked(), f[SELECTED].str) && strcmp(shown.diff_of, picked())) {
        vm_free(shown.diff);
        shown.diff = diff_of(&f[DIFF]);
        snprintf(shown.diff_of, sizeof shown.diff_of, "%s", shown.diff ? picked() : "");
        SendMessageW(item(ID_CHANGES), LVM_SETITEMCOUNT, 0, 0);
        fill_changes();
    }
    shown.filling = true;
    SendMessageW(item(ID_ENTRIES), LVM_SETITEMCOUNT, n, LVSICF_NOSCROLL | LVSICF_NOINVALIDATEALL);
    fit_column(item(ID_ENTRIES));
    shown.filling = false;
    select_row();
    update();
    InvalidateRect(item(ID_ENTRIES), NULL, FALSE);
    if (f[OPEN].boolean) front();
done:
    free(items);
    free(room);
    vj_free(f, COUNT);
    if (!err) return 0;
    errno = err;
    return -1;
}

#ifdef VESSEL_TEST_HIDDEN
HWND vwt_history(void) { return shown.hwnd; }
#endif
