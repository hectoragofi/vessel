/* The native approval window. It is not modal: ask returns at once and the answer comes back
 * as an event. One window at a time, the others wait in line. Every path that is not a
 * deliberate click on an armed Approve button answers false. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include <commctrl.h>

#include "core.h"
#include "draw.h"
#include "model.h"
#include "vessel_win.h"
#include "win.h"

enum { ID_DENY = 100, ID_APPROVE, ID_LIST, ID_SENTENCE, ID_NOTE, ID_MORE, ID_PREVIOUS, ID_NEXT, ID_WHERE };
#define ARM_TIMER 1
#define WM_DECIDED (WM_APP + 2)
#define WM_LOOK (WM_APP + 3) /* the list moved: update what says where we are */
#define WIDTH 720
#define MIN_WIDTH 600
#define MIN_HEIGHT 400
#define MAX_HEIGHT 680
#define MARGIN 24

#ifdef VESSEL_TEST_HIDDEN
void (*vwt_on_dialog)(HWND dialog);
int vwt_theme; /* see vd_palette_load */
#define THEME vwt_theme
#else
#define THEME 0
#endif

typedef struct {
    enum { FREE, WAITING, SHOWN, ANSWERED } state;
    uint64_t order; /* of asking while waiting, of answering once answered */
    char *id;
    vm *view;
    size_t size; /* bytes of the request, while unanswered */
    char *answer;
} request;

static request requests[VC_MAX_ASKS];
static uint64_t order;
static DWORD asking_thread;

static struct {
    HWND hwnd;
    request *item;
    bool decided, approved, looking, stepped;
    DWORD armed_at;
    size_t file; /* the one the stepper is on */
    vd_fonts fonts;
    vd_palette palette;
    HBRUSH window_brush, note_brush;
    RECT panel, note_box;
    WNDPROC list_proc;
} shown;

static void show_next(void);

static HWND item(HWND hwnd, int id) { return GetDlgItem(hwnd, id); }

/* Approve goes grey for 700 ms; also again each time the dialog becomes active. */
static void arm(HWND hwnd) {
    EnableWindow(item(hwnd, ID_APPROVE), FALSE);
    shown.armed_at = GetTickCount();
    SetTimer(hwnd, ARM_TIMER, VC_ARM_MS + 20, NULL);
}

/* ---- system parts that are loaded when first needed, so that nothing new has to be linked ---- */

static FARPROC entry(const wchar_t *dll, const char *name) {
    HMODULE m = LoadLibraryExW(dll, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return m ? GetProcAddress(m, name) : NULL;
}

/* Version 6 of the common controls, for flat scroll bars, without asking apps for a manifest. */
HANDLE va_modern_controls(void) {
    static HANDLE context = INVALID_HANDLE_VALUE;
    static bool tried;
    if (!tried) {
        tried = true;
        wchar_t dir[MAX_PATH];
        GetSystemDirectoryW(dir, MAX_PATH);
        ACTCTXW a = {.cbSize = sizeof a,
                     .dwFlags = ACTCTX_FLAG_RESOURCE_NAME_VALID | ACTCTX_FLAG_ASSEMBLY_DIRECTORY_VALID,
                     .lpSource = L"shell32.dll", .lpAssemblyDirectory = dir,
                     .lpResourceName = MAKEINTRESOURCEW(124)};
        context = CreateActCtxW(&a);
    }
    return context;
}

static void apply_theme(HWND hwnd) {
    vd_palette_load(&shown.palette, THEME);
    if (shown.window_brush) DeleteObject(shown.window_brush);
    if (shown.note_brush) DeleteObject(shown.note_brush);
    shown.window_brush = CreateSolidBrush(shown.palette.window);
    shown.note_brush = CreateSolidBrush(vm_preview(shown.item->view) ? shown.palette.window : shown.palette.warn_fill);
    typedef HRESULT(WINAPI * attribute_fn)(HWND, DWORD, LPCVOID, DWORD);
    attribute_fn attribute = (attribute_fn)(void *)entry(L"dwmapi.dll", "DwmSetWindowAttribute");
    BOOL dark = shown.palette.dark;
    if (attribute) attribute(hwnd, 20 /* dark title bar */, &dark, sizeof dark);
    HWND list = item(hwnd, ID_LIST);
    typedef HRESULT(WINAPI * theme_fn)(HWND, LPCWSTR, LPCWSTR);
    theme_fn theme = (theme_fn)(void *)entry(L"uxtheme.dll", "SetWindowTheme");
    if (theme) theme(list, shown.palette.dark ? L"DarkMode_Explorer" : L"Explorer", NULL);
    SendMessageW(list, LVM_SETBKCOLOR, 0, shown.palette.paper);
    RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

/* ---- layout ---- */

static int text_height(HFONT font, const char *utf8, int width) {
    wchar_t w[512];
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 512);
    RECT r = {0, 0, width, 0};
    HDC dc = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(dc, font);
    DrawTextW(dc, w, -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
    SelectObject(dc, old);
    DeleteDC(dc);
    return r.bottom;
}

static int text_width(HFONT font, const wchar_t *w) {
    SIZE s = {0};
    HDC dc = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(dc, font);
    GetTextExtentPoint32W(dc, w, (int)wcslen(w), &s);
    SelectObject(dc, old);
    DeleteDC(dc);
    return s.cx;
}

/* Heights of what stands above the list, for a client area this wide. */
static void heads(int width, int *sentence, int *note, int *bar) {
    UINT dpi = shown.fonts.dpi;
    const vm *v = shown.item->view;
    int inside = width - 2 * VD(MARGIN, dpi);
    *sentence = text_height(shown.fonts.title, vm_sentence(v), inside);
    *note = vm_preview(v) ? text_height(shown.fonts.body, vm_note(v), inside)
                          : text_height(shown.fonts.strong, vm_note(v), inside - 2 * VD(12, dpi)) + 2 * VD(10, dpi);
    *bar = vm_files(v) > 1 ? VD(36, dpi) : 0;
}

static void layout(HWND hwnd) {
    UINT dpi = shown.fonts.dpi;
#define S(x) VD((x), dpi)
    vm *v = shown.item->view;
    RECT c;
    GetClientRect(hwnd, &c);
    int w = c.right, h = c.bottom, m = S(MARGIN), sentence, note, bar;
    heads(w, &sentence, &note, &bar);
    int y = S(20);
    MoveWindow(item(hwnd, ID_SENTENCE), m, y, w - 2 * m, sentence, TRUE);
    y += sentence + S(vm_preview(v) ? 6 : 12);
    shown.note_box = (RECT){m, y, w - m, y + note};
    int px = vm_preview(v) ? 0 : S(12), py = vm_preview(v) ? 0 : S(10);
    MoveWindow(item(hwnd, ID_NOTE), m + px, y + py, w - 2 * m - 2 * px, note - 2 * py, TRUE);
    y += note + S(14);

    wchar_t label[128];
    HWND yes = item(hwnd, ID_APPROVE), no = item(hwnd, ID_DENY);
    GetWindowTextW(yes, label, 128);
    int yes_w = text_width(shown.fonts.strong, label) + S(40), no_w = S(112);
    if (yes_w < S(112)) yes_w = S(112);
    /* each button's window has 3 units around it for the focus ring */
    int foot = h - S(16) - S(38);
    MoveWindow(yes, w - m + S(3) - yes_w, foot, yes_w, S(40), TRUE);
    MoveWindow(no, w - m + S(3) - yes_w - S(4) - no_w, foot, no_w, S(40), TRUE);

    bool several = bar != 0;
    int ids[] = {ID_WHERE, ID_PREVIOUS, ID_NEXT};
    for (int i = 0; i < 3; i++) ShowWindow(item(hwnd, ids[i]), several ? SW_SHOWNA : SW_HIDE);
    MoveWindow(item(hwnd, ID_WHERE), m, y + S(7), w - 2 * m - S(80), S(20), TRUE);
    MoveWindow(item(hwnd, ID_PREVIOUS), w - m - S(70), y - S(1), S(36), S(32), TRUE);
    MoveWindow(item(hwnd, ID_NEXT), w - m - S(33), y - S(1), S(36), S(32), TRUE);
    y += bar;

    shown.panel = (RECT){m, y, w - m, foot - S(10)};
    int lx = m + S(1), ly = y + S(8), lw = w - 2 * m - S(2), lh = shown.panel.bottom - S(8) - ly;
    if (lh < shown.fonts.row) lh = shown.fonts.row;
    int text = lw - GetSystemMetricsForDpi(SM_CXVSCROLL, dpi) - shown.fonts.gutter - S(14);
    HWND list = item(hwnd, ID_LIST);
    int cols = text > 0 ? text / shown.fonts.cell : 1;
    vm_wrap(v, (unsigned)(cols < 400 ? cols : 400)); /* a row the painter can always hold */
    MoveWindow(list, lx, ly, lw, lh, TRUE);
    SendMessageW(list, LVM_SETITEMCOUNT, vm_count(v), LVSICF_NOSCROLL);
    RECT in;
    GetClientRect(list, &in);
    SendMessageW(list, LVM_SETCOLUMNWIDTH, 0, in.right);
    InvalidateRect(hwnd, NULL, TRUE);
    PostMessageW(hwnd, WM_LOOK, 0, 0);
#undef S
}

/* What is below the last row in view, and which file is in view. */
static void look(HWND hwnd) {
    shown.looking = false;
    const vm *v = shown.item->view;
    HWND list = item(hwnd, ID_LIST), more = item(hwnd, ID_MORE);
    size_t count = vm_count(v), files = vm_files(v);
    size_t top = (size_t)SendMessageW(list, LVM_GETTOPINDEX, 0, 0);
    size_t end = top + (size_t)SendMessageW(list, LVM_GETCOUNTPERPAGE, 0, 0);
    wchar_t text[128] = L"", old[128];
    if (end < count) {
        size_t below = 0;
        for (size_t i = 0; i < files; i++) below += vm_file_row(v, i) >= end;
        if (below) swprintf(text, 128, L"\x2193  %zu more file%ls below", below, below == 1 ? L"" : L"s");
        else swprintf(text, 128, L"\x2193  %zu more line%ls below", count - end, count - end == 1 ? L"" : L"s");
    }
    GetWindowTextW(more, old, 128);
    if (wcscmp(old, text)) SetWindowTextW(more, text);
    if (*text) {
        UINT dpi = shown.fonts.dpi;
        RECT c;
        GetClientRect(hwnd, &c);
        MoveWindow(more, VD(MARGIN, dpi) - VD(11, dpi), c.bottom - VD(54, dpi),
                   text_width(shown.fonts.note_strong, text) + VD(22, dpi), VD(40, dpi), TRUE);
    } else if (GetFocus() == more) {
        SetFocus(item(hwnd, ID_DENY));
    }
    ShowWindow(more, *text ? SW_SHOWNA : SW_HIDE);

    if (files < 2) return;
    if (!shown.stepped) {
        shown.file = 0;
        for (size_t i = 1; i < files; i++)
            if (vm_file_row(v, i) <= top || (end >= count && i == files - 1 && top)) shown.file = i;
    }
    size_t deleted = 0;
    vm_row r;
    for (size_t i = 0; i < files; i++) deleted += vm_get(v, vm_file_row(v, i), &r) && r.destructive;
    if (deleted) swprintf(text, 128, L"File %zu of %zu  \x00b7  %zu to delete", shown.file + 1, files, deleted);
    else swprintf(text, 128, L"File %zu of %zu", shown.file + 1, files);
    HWND where = item(hwnd, ID_WHERE);
    GetWindowTextW(where, old, 128);
    if (wcscmp(old, text)) {
        SetWindowTextW(where, text);
        InvalidateRect(hwnd, NULL, TRUE);
    }
    EnableWindow(item(hwnd, ID_PREVIOUS), shown.file > 0);
    EnableWindow(item(hwnd, ID_NEXT), shown.file + 1 < files);
}

static void scroll_to(HWND list, size_t row) {
    long long top = SendMessageW(list, LVM_GETTOPINDEX, 0, 0);
    SendMessageW(list, LVM_SCROLL, 0, (LPARAM)(((long long)row - top) * shown.fonts.row));
}

static void step(HWND hwnd, int by) {
    const vm *v = shown.item->view;
    size_t files = vm_files(v);
    if (files < 2 || (by < 0 && !shown.file) || (by > 0 && shown.file + 1 >= files)) return;
    shown.file = by < 0 ? shown.file - 1 : shown.file + 1;
    HWND list = item(hwnd, ID_LIST);
    size_t row = vm_file_row(v, shown.file);
    LVITEMW focus = {.state = LVIS_FOCUSED | LVIS_SELECTED, .stateMask = LVIS_FOCUSED | LVIS_SELECTED};
    SendMessageW(list, LVM_SETITEMSTATE, (WPARAM)row, (LPARAM)&focus);
    scroll_to(list, row);
    shown.stepped = true;
    look(hwnd);
}

static void open_fold(HWND hwnd, int row) {
    vm *v = shown.item->view;
    if (row < 0 || !vm_open(v, (size_t)row)) return;
    HWND list = item(hwnd, ID_LIST);
    SendMessageW(list, LVM_SETITEMCOUNT, vm_count(v), LVSICF_NOSCROLL);
    InvalidateRect(list, NULL, FALSE);
    look(hwnd);
}

/* The list, watched for anything that can move it. */
static LRESULT CALLBACK list_proc(HWND list, UINT msg, WPARAM wp, LPARAM lp) {
    WNDPROC base = shown.list_proc;
    bool moves = msg == WM_VSCROLL || msg == WM_MOUSEWHEEL || msg == WM_KEYDOWN || msg == WM_LBUTTONDOWN;
    if (moves) shown.stepped = false;
    LRESULT result = CallWindowProcW(base, list, msg, wp, lp);
    if (msg == WM_SIZE) {
        RECT in;
        GetClientRect(list, &in);
        if (CallWindowProcW(base, list, LVM_GETCOLUMNWIDTH, 0, 0) != in.right)
            CallWindowProcW(base, list, LVM_SETCOLUMNWIDTH, 0, in.right);
    }
    /* reached with the keyboard, the list shows where it is */
    if (msg == WM_SETFOCUS && CallWindowProcW(base, list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_FOCUSED) < 0) {
        LVITEMW first = {.state = LVIS_FOCUSED | LVIS_SELECTED, .stateMask = LVIS_FOCUSED | LVIS_SELECTED};
        WPARAM top = (WPARAM)CallWindowProcW(base, list, LVM_GETTOPINDEX, 0, 0);
        CallWindowProcW(base, list, LVM_SETITEMSTATE, top, (LPARAM)&first);
    }
    if ((moves || msg == WM_PAINT) && shown.hwnd && !shown.looking) {
        shown.looking = true;
        PostMessageW(shown.hwnd, WM_LOOK, 0, 0);
    }
    return result;
}

static void free_look(void) {
    vd_fonts_free(&shown.fonts);
    if (shown.window_brush) DeleteObject(shown.window_brush);
    if (shown.note_brush) DeleteObject(shown.note_brush);
}

static void release(request *r) {
    free(r->id);
    vm_free(r->view);
    free(r->answer);
    *r = (request){0};
}

static void answer(request *r, bool approved) {
    vm_free(r->view);
    r->view = NULL;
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
    free_look();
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

static void paint(HWND hwnd, HDC dc) {
    UINT dpi = shown.fonts.dpi;
    const vd_palette *p = &shown.palette;
    RECT c;
    GetClientRect(hwnd, &c);
    vd_fill(dc, &c, p->window);
    if (!vm_preview(shown.item->view))
        vd_box(dc, &shown.note_box, VD(9, dpi), p->window, p->warn_fill, p->warn, VD(1, dpi));
    vd_box(dc, &shown.panel, VD(10, dpi), p->window, p->paper, p->line, VD(1, dpi));
}

static void draw_button(HWND hwnd, const DRAWITEMSTRUCT *d) {
    const vm *v = shown.item->view;
    wchar_t label[128];
    GetWindowTextW(d->hwndItem, label, 128);
    vd_button_kind kind = d->CtlID == ID_APPROVE ? (vm_destructive(v) || !vm_preview(v) ? VD_DANGER : VD_PRIMARY)
                          : d->CtlID == ID_PREVIOUS ? VD_PREVIOUS
                          : d->CtlID == ID_NEXT     ? VD_NEXT
                          : d->CtlID == ID_MORE     ? VD_LINK
                                                    : VD_PLAIN;
    /* Deny wears the ring until the keyboard is somewhere else */
    HWND focus = GetFocus();
    bool elsewhere = focus && GetParent(focus) == hwnd && focus != item(hwnd, ID_DENY);
    bool ring = focus == d->hwndItem || (d->CtlID == ID_DENY && !elsewhere);
    vd_button(d->hDC, &shown.palette, &shown.fonts, &d->rcItem, label, kind, shown.palette.window,
              (d->itemState & ODS_DISABLED) != 0, (d->itemState & ODS_SELECTED) != 0, ring);
}

static void draw_row(const DRAWITEMSTRUCT *d) {
    vm_row row;
    if (!vm_get(shown.item->view, d->itemID, &row)) return;
    if (row.type == VM_LABEL) row.first = d->itemID != 0; /* a rule only divides it from what is above */
    bool focused = GetFocus() == d->hwndItem &&
                   (SendMessageW(d->hwndItem, LVM_GETITEMSTATE, d->itemID, LVIS_FOCUSED) & LVIS_FOCUSED);
    vd_row(d->hDC, &shown.palette, &shown.fonts, &d->rcItem, &row, focused);
}

static LRESULT notify(HWND hwnd, NMHDR *n) {
    if (n->idFrom != ID_LIST) return 0;
    if (n->code == NM_CUSTOMDRAW) { /* below the last row: paper, without the column's edge */
        NMLVCUSTOMDRAW *d = (NMLVCUSTOMDRAW *)n;
        if (d->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYPOSTPAINT;
        if (d->nmcd.dwDrawStage != CDDS_POSTPAINT) return CDRF_DODEFAULT;
        size_t count = vm_count(shown.item->view);
        RECT all, last = {.left = LVIR_BOUNDS};
        GetClientRect(n->hwndFrom, &all);
        if (count && SendMessageW(n->hwndFrom, LVM_GETITEMRECT, count - 1, (LPARAM)&last) && last.bottom < all.bottom) {
            if (last.bottom > all.top) all.top = last.bottom;
            vd_fill(d->nmcd.hdc, &all, shown.palette.paper);
        }
        return CDRF_DODEFAULT;
    }
    if (n->code == LVN_GETDISPINFOW) { /* the words a screen reader hears */
        NMLVDISPINFOW *d = (NMLVDISPINFOW *)n;
        if ((d->item.mask & LVIF_TEXT) && d->item.cchTextMax > 0) {
            char spoken[2048];
            vm_spoken(shown.item->view, (size_t)d->item.iItem, spoken, sizeof spoken);
            if (!MultiByteToWideChar(CP_UTF8, 0, spoken, -1, d->item.pszText, d->item.cchTextMax))
                d->item.pszText[d->item.cchTextMax - 1] = 0;
        }
    } else if (n->code == NM_CLICK) {
        open_fold(hwnd, ((NMITEMACTIVATE *)n)->iItem);
    } else if (n->code == LVN_KEYDOWN) {
        WORD key = ((NMLVKEYDOWN *)n)->wVKey;
        if (key == VK_SPACE || key == VK_RIGHT)
            open_fold(hwnd, (int)SendMessageW(n->hwndFrom, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_FOCUSED));
    }
    return 0;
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
        else if (LOWORD(wp) == ID_PREVIOUS || LOWORD(wp) == ID_NEXT)
            step(hwnd, LOWORD(wp) == ID_NEXT ? 1 : -1);
        else if (LOWORD(wp) == ID_MORE && HIWORD(wp) == BN_CLICKED) {
            shown.stepped = false;
            SendMessageW(item(hwnd, ID_LIST), WM_VSCROLL, SB_PAGEDOWN, 0);
        }
        return 0;
    case WM_DECIDED: {
        request *r = shown.item;
        bool approved = shown.decided && shown.approved;
        close_window();
        answer(r, approved);
        show_next();
        return 0;
    }
    case WM_LOOK:
        look(hwnd);
        return 0;
    case WM_TIMER:
        if (wp == ARM_TIMER) {
            KillTimer(hwnd, ARM_TIMER);
            EnableWindow(item(hwnd, ID_APPROVE), TRUE);
        }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) arm(hwnd);
        return 0;
    case WM_ERASEBKGND:
        paint(hwnd, (HDC)wp);
        return 1;
    case WM_PRINTCLIENT:
        paint(hwnd, (HDC)wp);
        return 0;
    case WM_MEASUREITEM:
        ((MEASUREITEMSTRUCT *)lp)->itemHeight = (UINT)shown.fonts.row;
        return TRUE;
    case WM_DRAWITEM:
        if (wp == ID_LIST) draw_row((const DRAWITEMSTRUCT *)lp);
        else draw_button(hwnd, (const DRAWITEMSTRUCT *)lp);
        return TRUE;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        int id = GetDlgCtrlID((HWND)lp);
        bool warn = id == ID_NOTE && !vm_preview(shown.item->view);
        const vd_palette *p = &shown.palette;
        SetTextColor(dc, warn ? p->warn : id == ID_SENTENCE ? p->ink : p->quiet);
        SetBkColor(dc, warn ? p->warn_fill : p->window);
        return (LRESULT)(warn ? shown.note_brush : shown.window_brush);
    }
    case WM_NOTIFY:
        return notify(hwnd, (NMHDR *)lp);
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED && item(hwnd, ID_LIST)) layout(hwnd);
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
        int ids[] = {ID_SENTENCE, ID_NOTE, ID_WHERE};
        HFONT fonts[] = {shown.fonts.title, vm_preview(shown.item->view) ? shown.fonts.body : shown.fonts.strong,
                         shown.fonts.note_strong};
        for (int i = 0; i < 3; i++) SendMessageW(item(hwnd, ids[i]), WM_SETFONT, (WPARAM)fonts[i], TRUE);
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        layout(hwnd);
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        apply_theme(hwnd);
        return 0;
    case WM_CLOSE:
        decide(hwnd, false);
        return 0;
    case WM_DESTROY: { /* destroyed by someone else */
        request *r = shown.item;
        shown.hwnd = NULL;
        free_look();
        memset(&shown, 0, sizeof shown);
        answer(r, false);
        show_next();
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool control(HWND parent, const wchar_t *cls, const char *text, DWORD style, int id) {
    wchar_t w[512];
    if (!MultiByteToWideChar(CP_UTF8, 0, text, -1, w, 512)) return false;
    return CreateWindowExW(0, cls, w, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, parent,
                           (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL) != NULL;
}

/* Creation order is the Tab order (Deny first) and the order a screen reader goes in, and the note
 * before the list is its label. */
static bool controls(HWND hwnd, const vm *v) {
    ULONG_PTR cookie = 0;
    HANDLE context = va_modern_controls();
    bool active = context != INVALID_HANDLE_VALUE && ActivateActCtx(context, &cookie);
    typedef BOOL(WINAPI * init_fn)(const INITCOMMONCONTROLSEX *);
    HMODULE library = LoadLibraryW(L"comctl32.dll");
    init_fn init = library ? (init_fn)(void *)GetProcAddress(library, "InitCommonControlsEx") : NULL;
    INITCOMMONCONTROLSEX classes = {sizeof classes, ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    if (init) init(&classes);
    const DWORD button = BS_OWNERDRAW | WS_TABSTOP, words = SS_NOPREFIX | SS_EDITCONTROL;
    bool ok =
        control(hwnd, L"STATIC", vm_sentence(v), words, ID_SENTENCE) &&
        control(hwnd, L"BUTTON", "Deny", button, ID_DENY) &&
        control(hwnd, L"BUTTON", vm_action(v), button | WS_DISABLED, ID_APPROVE) &&
        control(hwnd, L"STATIC", vm_note(v), words, ID_NOTE) &&
        control(hwnd, WC_LISTVIEWW, "Changes",
                LVS_REPORT | LVS_OWNERDATA | LVS_OWNERDRAWFIXED | LVS_NOCOLUMNHEADER | LVS_SINGLESEL |
                    LVS_SHOWSELALWAYS | WS_TABSTOP, ID_LIST) &&
        control(hwnd, L"BUTTON", "", button, ID_MORE) &&
        control(hwnd, L"STATIC", "", words, ID_WHERE) &&
        control(hwnd, L"BUTTON", "Previous file", button, ID_PREVIOUS) &&
        control(hwnd, L"BUTTON", "Next file", button, ID_NEXT);
    if (ok) {
        HWND list = item(hwnd, ID_LIST);
        LVCOLUMNW column = {.mask = LVCF_WIDTH, .cx = 100};
        ok = SendMessageW(list, LVM_INSERTCOLUMNW, 0, (LPARAM)&column) == 0;
        SendMessageW(list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT);
        shown.list_proc = (WNDPROC)SetWindowLongPtrW(list, GWLP_WNDPROC, (LONG_PTR)list_proc);
    }
    if (active) DeactivateActCtx(0, cookie);
    return ok;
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

/* The size that fits the content, between the smallest useful window and a calm largest one. */
static void place(HWND hwnd, DWORD style, DWORD ex) {
    UINT dpi = shown.fonts.dpi;
    MONITORINFO mi = {.cbSize = sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
    RECT frame = {0, 0, 0, 0};
    AdjustWindowRectExForDpi(&frame, style, FALSE, ex, dpi);
    int fw = frame.right - frame.left, fh = frame.bottom - frame.top;
    int max_w = mi.rcWork.right - mi.rcWork.left - fw, max_h = mi.rcWork.bottom - mi.rcWork.top - fh;
    int width = VD(WIDTH, dpi) < max_w ? VD(WIDTH, dpi) : max_w;
    int sentence, note, bar;
    heads(width, &sentence, &note, &bar);
    vm *v = shown.item->view;
    int text = width - 2 * VD(MARGIN, dpi) - VD(2, dpi) - GetSystemMetricsForDpi(SM_CXVSCROLL, dpi) -
               shown.fonts.gutter - VD(14, dpi);
    vm_wrap(v, (unsigned)(text / shown.fonts.cell));
    size_t rows = vm_count(v) < 64 ? vm_count(v) : 64;
    int height = sentence + note + bar + VD(20 + 12 + 14 + 14 + 10 + 54, dpi) + (int)rows * shown.fonts.row;
    if (height < VD(MIN_HEIGHT, dpi)) height = VD(MIN_HEIGHT, dpi);
    if (height > VD(MAX_HEIGHT, dpi)) height = VD(MAX_HEIGHT, dpi);
    if (height > max_h) height = max_h;
    int w = width + fw, h = height + fh;
    SetWindowPos(hwnd, NULL, (mi.rcWork.left + mi.rcWork.right - w) / 2,
                 (mi.rcWork.top + mi.rcWork.bottom - h) / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

static bool show(request *r) {
    HINSTANCE module = GetModuleHandleW(NULL);
    WNDCLASSEXW wc = {.cbSize = sizeof wc, .lpfnWndProc = dialog_proc, .hInstance = module,
                      .lpszClassName = L"VesselApproval", .hCursor = LoadCursorW(NULL, IDC_ARROW),
                      .hIcon = LoadIconW(NULL, IDI_WARNING)};
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    DWORD style = WS_OVERLAPPEDWINDOW & ~(DWORD)(WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    style |= WS_CLIPCHILDREN;
#ifdef VESSEL_TEST_HIDDEN
    DWORD ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
#else
    DWORD ex = WS_EX_TOPMOST | WS_EX_APPWINDOW; /* the page's window can't cover it */
#endif
    /* no owner: it stays up when the app's window is minimised, and is not part of it */
    HWND hwnd = CreateWindowExW(ex, wc.lpszClassName, L"Approval needed", style, CW_USEDEFAULT,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, NULL, NULL, module, NULL);
    if (!hwnd) return false;

    shown.item = r; /* shown.hwnd stays empty, so the window proc ignores the setting up */
    vd_fonts_load(&shown.fonts, GetDpiForWindow(hwnd));
    if (!controls(hwnd, r->view)) {
        DestroyWindow(hwnd);
        free_look();
        memset(&shown, 0, sizeof shown);
        return false;
    }
    int ids[] = {ID_SENTENCE, ID_NOTE, ID_WHERE};
    HFONT fonts[] = {shown.fonts.title, vm_preview(r->view) ? shown.fonts.body : shown.fonts.strong,
                     shown.fonts.note_strong};
    for (int i = 0; i < 3; i++) SendMessageW(item(hwnd, ids[i]), WM_SETFONT, (WPARAM)fonts[i], FALSE);
    place(hwnd, style, ex);

    shown.hwnd = hwnd;
    r->state = SHOWN;
    /* the list learns its row height from this */
    WINDOWPOS moved = {.hwnd = item(hwnd, ID_LIST), .flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE};
    SendMessageW(moved.hwnd, WM_WINDOWPOSCHANGED, 0, (LPARAM)&moved);
    apply_theme(hwnd);
    layout(hwnd);
    look(hwnd);
    set_title();
#ifndef VESSEL_TEST_HIDDEN
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetFocus(item(hwnd, ID_DENY));
    UpdateWindow(hwnd);
    NotifyWinEvent(EVENT_SYSTEM_DIALOGSTART, hwnd, OBJID_CLIENT, CHILDID_SELF);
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
    if (msg->message == WM_KEYDOWN) {
        if (msg->wParam == VK_ESCAPE || msg->wParam == VK_RETURN) {
            decide(hwnd, false);
            return true;
        }
        if ((msg->wParam == VK_UP || msg->wParam == VK_DOWN) && GetKeyState(VK_CONTROL) < 0) {
            step(hwnd, msg->wParam == VK_DOWN ? 1 : -1);
            return true;
        }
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
    enum { ID, CALLER, COMMAND, SUMMARY, DETAILS, PREVIEW, CHANGES, SOURCE, COUNT };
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
        /* "page": the app's own page asks. Anything else, or nothing, is an agent. */
        [SOURCE] = {.key = "source", .type = VJ_STRING},
    };
    if (!va_thread_ok() || !vw_thread_ok()) { errno = EPERM; return -1; }
    if (len > VC_MAX_ASK) { errno = EMSGSIZE; return -1; }
    if (!json || !vj_parse(json, len, f, COUNT)) { errno = EINVAL; return -1; }

    int err = EINVAL;
    vt_change *changes = NULL;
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
    vm_input in = {f[CALLER].str, f[COMMAND].str, f[SUMMARY].str, f[DETAILS].str, changes, n,
                   f[PREVIEW].boolean, f[SOURCE].present && !strcmp(f[SOURCE].str, "page")};
    vm *view = vm_build(&in);
    if (!view) goto done; /* e.g. a kind of change we don't know */

    r->id = _strdup(f[ID].str);
    r->view = view;
    if (!r->id) {
        release(r);
        err = ENOMEM;
        goto done;
    }
    r->state = WAITING;
    r->order = ++order;
    r->size = len;
    asking_thread = GetCurrentThreadId();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (shown.hwnd) set_title();
    else show_next();
    err = 0;
done:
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
