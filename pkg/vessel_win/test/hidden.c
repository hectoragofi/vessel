/* Window tests with windows that are never shown. Built only with VESSEL_TEST_HIDDEN.
 * A watchdog kills this process and its WebView2 children if anything of theirs ever
 * becomes visible or takes the foreground.
 * hidden.exe <web_dir> <data_dir> <out_dir> [dev_url] */
#define COBJMACROS
#include <errno.h>
#include <stdbool.h>
#include <windows.h>
#include <dwmapi.h>
#include <commctrl.h>
#include <time.h>

#include "../host/vessel_win.h"
#include "../host/win.h"
#include "common.h"

#ifndef VESSEL_TEST_HIDDEN
#error "build with -DVESSEL_TEST_HIDDEN"
#endif

static int failures, checks;
extern int vwt_theme; /* approve.c, hidden build only */
static const wchar_t *out_dir;
#define LOG(...) do { printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)
#define CHECK(x, name) do { checks++; bool ok_ = (x); if (!ok_) failures++; LOG("%s %s", ok_ ? "PASS" : "FAIL", name); } while (0)

/* ---- watchdog ---- */

static HANDLE job; /* holds us and every process we start, WebView2 included */
static DWORD tree[512];
static int tree_count, most_processes;
static volatile LONG samples;

static bool in_tree(DWORD pid) {
    for (int i = 0; i < tree_count; i++)
        if (tree[i] == pid) return true;
    return false;
}

/* The job's own list: exact, unlike walking parent ids, which Windows reuses. */
static void read_tree(void) {
    static union { JOBOBJECT_BASIC_PROCESS_ID_LIST list; char room[sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 512 * sizeof(ULONG_PTR)]; } u;
    tree_count = 0;
    if (QueryInformationJobObject(job, JobObjectBasicProcessIdList, &u, sizeof u, NULL))
        for (DWORD i = 0; i < u.list.NumberOfProcessIdsInList && i < 512; i++)
            tree[tree_count++] = (DWORD)u.list.ProcessIdList[i];
    if (tree_count > most_processes) most_processes = tree_count;
}

static BOOL CALLBACK inspect(HWND w, LPARAM bad) {
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    RECT r;
    int cloaked = 0;
    if (in_tree(pid) && IsWindowVisible(w) && GetWindowRect(w, &r) && r.right > r.left && r.bottom > r.top) {
        DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
        if (!cloaked) *(HWND *)bad = w;
    }
    return TRUE;
}

static DWORD WINAPI watchdog(void *unused) {
    (void)unused;
    ULONGLONG start = GetTickCount64();
    for (;;) {
        read_tree();
        HWND bad = NULL, front = GetForegroundWindow();
        DWORD pid = 0;
        EnumWindows(inspect, (LPARAM)&bad);
        if (front) GetWindowThreadProcessId(front, &pid);
        bool stole = front && in_tree(pid), late = GetTickCount64() - start > 300000;
        if (bad || stole || late) {
            wchar_t cls[128] = L"";
            if (bad || stole) GetClassNameW(bad ? bad : front, cls, 128);
            printf("WATCHDOG: %s %ls, killing the test\n",
                   bad ? "visible window" : stole ? "took the foreground" : "timeout", cls);
            fflush(stdout);
            TerminateProcess(GetCurrentProcess(), 9); /* the job object takes the children */
        }
        InterlockedIncrement(&samples);
        Sleep(10);
    }
}

/* ---- helpers ---- */

static FILE *out_file(const char *name) {
    wchar_t path[1024];
    _snwprintf(path, 1024, L"%ls\\%hs", out_dir, name);
    return _wfopen(path, L"wb");
}

static void save_base64(const char *json, const char *name) {
    const char *p = json ? strstr(json, "\"data\":\"") : NULL;
    FILE *f = p ? out_file(name) : NULL;
    CHECK(f != NULL, name);
    if (!f) return;
    unsigned bits = 0;
    int have = 0;
    for (p += 8; *p && *p != '"'; p++) {
        const char *set = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        const char *at = strchr(set, *p);
        if (!at) continue;
        bits = bits << 6 | (unsigned)(at - set);
        if ((have += 6) >= 8) fputc((int)(bits >> (have -= 8) & 255), f);
    }
    fclose(f);
}

/* The dialog paints itself into our own bitmap (WM_PRINT): no screen capture. Its frame is
 * never asked for, and the controls are printed one by one: printing a hidden top-level window
 * with its frame and children marks it visible for that moment. */
static bool seen_visible;

static void save_window(HWND w, const char *name) {
    RECT c;
    GetClientRect(w, &c);
    int width = c.right, height = c.bottom;
    BITMAPINFO bi = {.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB, 0, 0, 0, 0, 0}};
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(dc, bm);
    SendMessageW(w, WM_PRINTCLIENT, (WPARAM)dc, PRF_CLIENT | PRF_ERASEBKGND);
    for (HWND child = GetWindow(w, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        if (!(GetWindowLongW(child, GWL_STYLE) & WS_VISIBLE)) continue;
        RECT r;
        GetWindowRect(child, &r);
        MapWindowPoints(NULL, w, (POINT *)&r, 2);
        int state = SaveDC(dc);
        SetViewportOrgEx(dc, r.left, r.top, NULL);
        IntersectClipRect(dc, 0, 0, r.right - r.left, r.bottom - r.top);
        SendMessageW(child, WM_PRINT, (WPARAM)dc, PRF_CLIENT | PRF_NONCLIENT | PRF_ERASEBKGND | PRF_CHILDREN);
        seen_visible |= IsWindowVisible(w);
        RestoreDC(dc, state);
    }
    GdiFlush();
    FILE *f = out_file(name);
    if (f) {
        DWORD size = (DWORD)(width * height * 4);
        BITMAPFILEHEADER h = {0x4d42, 54 + size, 0, 0, 54};
        fwrite(&h, sizeof h, 1, f);
        fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, f);
        fwrite(bits, 1, size, f);
        fclose(f);
    }
    SelectObject(dc, old);
    DeleteObject(bm);
    DeleteDC(dc);
}

/* ---- page ---- */

static char seen[64][200];
static size_t seen_len[64];
static int seen_count, ready_count, erange_count;
static uint8_t *buf;
static size_t cap = 8;

static bool saw(const char *start) {
    for (int i = 0; i < seen_count; i++)
        if (!strncmp(seen[i], start, strlen(start))) return true;
    return false;
}

static bool saw_exactly(const char *s) {
    for (int i = 0; i < seen_count; i++)
        if (!strcmp(seen[i], s)) return true;
    return false;
}

/* Reads one event; false on error. Echoes short messages back to the page. */
static bool step(int32_t *kind) {
    int64_t n = vessel_win_next(buf, cap, kind, -1);
    if (n < 0 && errno == ERANGE) {
        erange_count++;
        cap = (size_t)vessel_win_pending();
        buf = realloc(buf, cap);
        n = vessel_win_next(buf, cap, kind, -1);
    }
    if (n < 0) return false;
    if (*kind == VESSEL_WIN_READY) ready_count++;
    if (*kind == VESSEL_WIN_MESSAGE && seen_count < 64) {
        size_t keep = n < 199 ? (size_t)n : 199;
        memcpy(seen[seen_count], buf, keep);
        seen[seen_count][keep] = 0;
        seen_len[seen_count] = (size_t)n;
        LOG("  message %lld bytes: %.100s", (long long)n, seen[seen_count]);
        seen_count++;
        if (n < 1000) {
            char reply[1100];
            int len = snprintf(reply, sizeof reply, "echo:%.*s", (int)n, (char *)buf);
            vessel_win_send((const uint8_t *)reply, (size_t)len);
        }
    }
    return true;
}

static void run_page(void) {
    int32_t kind;
    seen_count = ready_count = 0;
    while (!saw("checks-done") || !ready_count)
        if (!step(&kind)) { LOG("next failed errno=%d", errno); CHECK(false, "page run"); return; }
}

static char *eval(const char *expression) {
    char params[2000];
    snprintf(params, sizeof params,
             "{\"expression\":\"%s\",\"returnByValue\":true,\"awaitPromise\":true}", expression);
    char *r = vwt_cdp("Runtime.evaluate", params);
    return r;
}

static bool eval_has(const char *expression, const char *want) {
    char *r = eval(expression);
    bool ok = r && strstr(r, want);
    if (!ok) LOG("  eval %s => %s", expression, r ? r : "(null)");
    free(r);
    return ok;
}

/* element.click() marked as a user gesture by the DevTools protocol: no input, no drawing. */
static void page_click(const char *id) {
    char params[300];
    snprintf(params, sizeof params,
             "{\"expression\":\"document.getElementById('%s').click()\",\"userGesture\":true}", id);
    char *r = vwt_cdp("Runtime.evaluate", params);
    if (!r) CHECK(false, "page click");
    free(r);
    vwt_pump(800);
}

/* ---- approval window ---- */

static const char *shot_name;
static bool auto_deny;
static int shown_count;
static struct {
    HWND hwnd;
    bool disabled_at_start, default_is_deny, visible;
    char text[60000], sentence[600], note[400], action[200];
} view;

/* ---- what the window says ---- */

static void utf8_of(HWND w, char *out, int cap) {
    wchar_t text[600];
    GetWindowTextW(w, text, 600);
    if (!WideCharToMultiByte(CP_UTF8, 0, text, -1, out, cap, NULL, NULL)) out[0] = 0;
}

static size_t rows(void) { return (size_t)SendMessageW(GetDlgItem(view.hwnd, 102), LVM_GETITEMCOUNT, 0, 0); }

/* The words of a row, as a screen reader gets them. */
static const char *row_text(size_t i) {
    static char out[4096];
    wchar_t text[1024] = L"";
    LVITEMW item = {.pszText = text, .cchTextMax = 1024};
    SendMessageW(GetDlgItem(view.hwnd, 102), LVM_GETITEMTEXTW, (WPARAM)i, (LPARAM)&item);
    if (!WideCharToMultiByte(CP_UTF8, 0, item.pszText, -1, out, sizeof out, NULL, NULL)) out[0] = 0;
    return out;
}

/* All rows, one per line. */
static void read_rows(void) {
    size_t n = 0, count = rows();
    view.text[0] = 0;
    for (size_t i = 0; i < count && n + 4100 < sizeof view.text; i++)
        n += (size_t)snprintf(view.text + n, sizeof view.text - n, "%s\n", row_text(i));
}

static size_t find_row(const char *start) {
    for (size_t i = 0, n = rows(); i < n; i++)
        if (!strncmp(row_text(i), start, strlen(start))) return i;
    return (size_t)-1;
}

static void press(HWND w, WORD vk) {
    PostMessageW(w, WM_KEYDOWN, vk, 1);
    PostMessageW(w, WM_KEYUP, vk, (LPARAM)0xc0000001);
}

static void on_dialog(HWND d) {
    shown_count++;
    view.hwnd = d;
    view.disabled_at_start = !IsWindowEnabled(GetDlgItem(d, 101));
    view.default_is_deny = LOWORD(SendMessageW(d, DM_GETDEFID, 0, 0)) == 100;
    view.visible = IsWindowVisible(d);
    read_rows();
    utf8_of(GetDlgItem(d, 103), view.sentence, sizeof view.sentence);
    utf8_of(GetDlgItem(d, 104), view.note, sizeof view.note);
    utf8_of(GetDlgItem(d, 101), view.action, sizeof view.action);
    if (shot_name) save_window(d, shot_name);
    shot_name = NULL;
    if (auto_deny) press(GetDlgItem(d, 100), VK_SPACE);
}

static HWND deny_button(void) { return GetDlgItem(view.hwnd, 100); }
static HWND approve_button(void) { return GetDlgItem(view.hwnd, 101); }

static int ask(const char *request) {
    errno = 0;
    return vessel_win_ask((const uint8_t *)request, strlen(request)) ? errno : 0;
}

static int ask_id(const char *id) { return ask(plain_request(id)); }

static int cancel(const char *id) {
    return vessel_win_ask_cancel((const uint8_t *)id, strlen(id)) ? errno : 0;
}

static int page_messages;

/* The next answer event, or "" if none comes within two seconds. Page messages are counted. */
static const char *wait_answer(void) {
    static char got[512];
    got[0] = 0;
    for (int i = 0; i < 100 && !got[0]; i++) {
        vwt_pump(20);
        while (vessel_win_pending() > 0) {
            int32_t kind;
            static uint8_t one[5 * 1024 * 1024];
            int64_t n = vessel_win_next(one, sizeof one, &kind, -1);
            if (n < 0) return got;
            if (kind == VESSEL_WIN_MESSAGE) page_messages++;
            if (kind == VESSEL_WIN_ANSWER) {
                snprintf(got, sizeof got, "%.*s", (int)n, (char *)one);
                break;
            }
        }
    }
    return got;
}

static bool answered(const char *id, bool approved) {
    char want[300];
    snprintf(want, sizeof want, "{\"id\":\"%s\",\"approved\":%s}", id, approved ? "true" : "false");
    const char *got = wait_answer();
    if (strcmp(got, want)) LOG("  wanted %s, got '%s'", want, got);
    return !strcmp(got, want);
}

/* A deliberate approval: after 700 ms. The first input activates a hidden window, which
 * arms it again, so it may take a second press. */
static void approve_late(void) {
    HWND d = view.hwnd, yes = approve_button();
    vwt_pump(900);
    press(yes, VK_SPACE);
    vwt_pump(200);
    if (!IsWindow(d) || view.hwnd != d) return;
    vwt_pump(900);
    press(yes, VK_SPACE);
    vwt_pump(100);
}

static int window_count;
static BOOL CALLBACK count_approval(HWND w, LPARAM unused) {
    (void)unused;
    wchar_t cls[64];
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && GetClassNameW(w, cls, 64) && !wcscmp(cls, L"VesselApproval")) window_count++;
    return TRUE;
}
static int approval_windows(void) {
    window_count = 0;
    EnumWindows(count_approval, 0);
    return window_count;
}

/* A request with these changes; each is {path, kind, old, new}, already escaped for JSON. */
static char *request_of(const char *id, const char *extra, const char *const (*c)[4], size_t count) {
    size_t cap = 600 + strlen(extra);
    for (size_t i = 0; i < count; i++) cap += 100 + strlen(c[i][0]) + strlen(c[i][2]) + strlen(c[i][3]);
    char *s = malloc(cap);
    size_t n = (size_t)snprintf(s, cap, "{\"id\":\"%s\",\"caller\":\"claude\",\"command\":\"notes.apply\",\"summary\":\"\","
                                "\"details\":\"{\\\"folder\\\":\\\"notes\\\"}\",%s\"changes\":[", id, extra);
    for (size_t i = 0; i < count; i++)
        n += (size_t)snprintf(s + n, cap - n, "%s{\"path\":\"%s\",\"kind\":\"%s\",\"old\":\"%s\",\"new\":\"%s\"}",
                              i ? "," : "", c[i][0], c[i][1], c[i][2], c[i][3]);
    snprintf(s + n, cap - n, "]}");
    return s;
}

#define PREVIEW "\"preview\":true,"
static const char *const one_edit[1][4] = {{"groceries.md", "edit",
    "# Groceries\\n\\nMilk\\nEggs\\nBread\\nCoffee\\n\\nFor Saturday: flowers.",
    "# Groceries\\n\\nOat milk\\nEggs\\nBread\\nCoffee\\nOlive oil\\n\\nFor Saturday: flowers."}};
static const char *const create_edit[2][4] = {
    {"ideas.md", "edit", "# Ideas\\n\\n- Search that looks inside notes", "# Ideas\\n\\n- Search that looks inside notes\\n- See the trip plan"},
    {"travel/Trip plan.md", "create", "", "# Trip plan\\n\\nTrain on Friday at 09:12.\\nThe hotel is booked for two nights.\\n"}};
static const char *const three_deletes[3][4] = {
    {"meeting-notes.md", "delete", "# Meeting notes\\n\\nShip the beta on Monday.\\nAsk Sam about the logo.", ""},
    {"reading.md", "delete", "# Reading list\\n\\n- The Design of Everyday Things", ""},
    {"archive/2025/old ideas.md", "delete", "# Old ideas\\n\\nA pocket-sized sundial.", ""}};

/* 400 lines with two changes far apart */
static char *long_request(const char *id) {
    static char old[20000], new_[20000];
    size_t a = 0, b = 0;
    for (int i = 1; i <= 400; i++) {
        a += (size_t)snprintf(old + a, sizeof old - a, "Entry %d: watered the plants.\\n", i);
        b += (size_t)snprintf(new_ + b, sizeof new_ - b, i == 40 || i == 310 ? "Entry %d: repotted the fern.\\n" : "Entry %d: watered the plants.\\n", i);
    }
    const char *const c[1][4] = {{"journal/garden.md", "edit", old, new_}};
    return request_of(id, PREVIEW, c, 1);
}

static void denied(const char *id) {
    press(deny_button(), VK_SPACE);
    CHECK(answered(id, false), id);
}

/* The diff, folding, "source", several files and very long content. */
static void test_content(void) {
    static const char *const one[1][4] = {{"a.md", "delete", "x", ""}};
    const struct { const char *source; bool page; } sources[] = {
        {"\"source\":\"page\",", true}, {"\"source\":\"agent\",", false},
        {"\"source\":\"PAGE\",", false}, {"", false}};
    for (int i = 0; i < 4; i++) {
        char extra[100];
        snprintf(extra, sizeof extra, PREVIEW "%s", sources[i].source);
        char *r = request_of("source", extra, one, 1);
        CHECK(ask(r) == 0, "ask with a source");
        CHECK(!strcmp(view.sentence, sources[i].page ? "This app is asking to delete 1 note" : "claude wants to delete 1 note"), "the sentence follows the source");
        CHECK((strstr(view.text, "Sent by the app") != NULL) == sources[i].page, "the sent block names the source");
        CHECK(!strcmp(view.action, "Delete note"), "the button names the action");
        denied("source");
        free(r);
    }
    CHECK(ask("{\"id\":\"x\",\"caller\":\"a\",\"command\":\"b\",\"summary\":\"c\",\"details\":\"d\",\"preview\":true,\"changes\":[],\"source\":1}") == EINVAL,
          "a source that is not text: EINVAL");

    char *r = long_request("fold");
    CHECK(ask(r) == 0, "a long diff");
    size_t before = rows(), fold = find_row("Show 36 unchanged lines");
    CHECK(fold != (size_t)-1 && find_row("Show 263 unchanged lines") != (size_t)-1 &&
          find_row("Show 87 unchanged lines") != (size_t)-1, "long unchanged parts are folded and counted");
    CHECK(find_row("Removed, line 310:") != (size_t)-1 && find_row("Added, line 310: Entry 310: repotted") != (size_t)-1, "both changes are shown");
    vwt_pump(100);
    HWND more = GetDlgItem(view.hwnd, 105);
    CHECK((GetWindowLongW(more, GWL_STYLE) & WS_VISIBLE) && GetWindowTextLengthW(more) > 0, "what is below is announced");
    for (int i = 0; i < 10 && (GetWindowLongW(more, GWL_STYLE) & WS_VISIBLE); i++) {
        SendMessageW(view.hwnd, WM_COMMAND, MAKEWPARAM(105, BN_CLICKED), (LPARAM)more);
        vwt_pump(50);
    }
    HWND list = GetDlgItem(view.hwnd, 102);
    if (GetWindowLongW(more, GWL_STYLE) & WS_VISIBLE)
        LOG("still below: top %d, per page %d, of %d rows", (int)SendMessageW(list, LVM_GETTOPINDEX, 0, 0),
            (int)SendMessageW(list, LVM_GETCOUNTPERPAGE, 0, 0), (int)SendMessageW(list, LVM_GETITEMCOUNT, 0, 0));
    CHECK(!(GetWindowLongW(more, GWL_STYLE) & WS_VISIBLE) && !vessel_win_pending(), "it leads to the end, and then goes");
    LVITEMW focus = {.state = LVIS_FOCUSED | LVIS_SELECTED, .stateMask = LVIS_FOCUSED | LVIS_SELECTED};
    SendMessageW(list, LVM_SETITEMSTATE, fold, (LPARAM)&focus);
    press(list, VK_SPACE);
    vwt_pump(100);
    CHECK(rows() == before + 35 && find_row("Line 1: Entry 1:") != (size_t)-1, "Space opens a fold");
    CHECK(IsWindow(view.hwnd) && !vessel_win_pending(), "opening a fold answers nothing");
    press(list, VK_RETURN);
    CHECK(answered("fold", false), "Enter in the list denies");
    free(r);

    r = request_of("files", PREVIEW, three_deletes, 3);
    CHECK(ask(r) == 0, "three deletions");
    CHECK(!strcmp(view.sentence, "claude wants to delete 3 notes") && !strcmp(view.action, "Delete 3 notes"), "three deletions are named");
    CHECK(find_row("Delete: meeting-notes.md") != (size_t)-1 && find_row("Delete: archive/2025/old ideas.md") != (size_t)-1, "each file is headed Delete");
    char where[100];
    vwt_pump(100);
    utf8_of(GetDlgItem(view.hwnd, 108), where, sizeof where);
    CHECK(strstr(where, "File 1 of 3") == where, "it says how many files there are");
    SendMessageW(view.hwnd, WM_COMMAND, MAKEWPARAM(107, BN_CLICKED), (LPARAM)GetDlgItem(view.hwnd, 107));
    utf8_of(GetDlgItem(view.hwnd, 108), where, sizeof where);
    CHECK(strstr(where, "File 2 of 3") == where, "Next steps to the second file");
    denied("files");
    free(r);

    static const char *const move[2][4] = {{"a.md", "rename_from", "same", ""}, {"b.md", "rename_to", "", "same"}};
    r = request_of("move", PREVIEW, move, 2);
    CHECK(ask(r) == 0, "a move");
    CHECK(!strcmp(view.sentence, "claude wants to rename 1 note") && find_row("Rename: a.md") == 0 && find_row("to: b.md") == 1, "a move is one rename with both paths");
    denied("move");
    free(r);

    /* 15 MiB: a million short lines and one very long one */
    size_t lines = 1000000, wide = 9 * 1024 * 1024;
    char *huge = malloc(lines * 3 + wide + 8000);
    int n = snprintf(huge, 500, "{\"id\":\"huge\",\"caller\":\"a\",\"command\":\"b\",\"summary\":\"\",\"details\":\"\",\"preview\":true,\"changes\":[{\"path\":\"");
    char *p = huge + n;
    memset(p, 'd', 4000), p += 4000; /* a very long path */
    p += sprintf(p, "/end.md\",\"kind\":\"edit\",\"old\":\"\",\"new\":\"");
    for (size_t i = 0; i < lines; i++) memcpy(p, "q\\n", 3), p += 3;
    memset(p, 'w', wide), p += wide;
    strcpy(p, "\"}]}");
    ULONGLONG start = GetTickCount64();
    CHECK(ask(huge) == 0, "15 MiB is accepted");
    ULONGLONG took = GetTickCount64() - start;
    LOG("  15 MiB, %zu rows, shown in %llu ms", rows(), took);
    CHECK(took < 5000 && rows() > lines + wide / 100, "it is shown soon, and all of it is there");
    CHECK(strstr(row_text(0), "Edit: dddd") == row_text(0), "the long path wraps instead of being cut");
    start = GetTickCount64();
    HWND big_list = GetDlgItem(view.hwnd, 102);
    SendMessageW(big_list, LVM_ENSUREVISIBLE, rows() - 1, FALSE);
    SetWindowPos(view.hwnd, NULL, 0, 0, 900, 700, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    vwt_pump(100);
    LOG("  scrolled to the end and resized in %llu ms", GetTickCount64() - start);
    CHECK(GetTickCount64() - start < 5000, "scrolling and resizing stay quick");
    denied("huge");
    free(huge);
}

/* One picture of each state, light and dark, at 100 and 200 percent. */
static void pictures(void) {
    const struct { const char *name; char *request; const char *id; } states[] = {
        {"one-edit", request_of("s", PREVIEW, one_edit, 1), "s"},
        {"create-and-edit", request_of("s", PREVIEW, create_edit, 2), "s"},
        {"delete-three", request_of("s", PREVIEW, three_deletes, 3), "s"},
        {"no-preview", request_of("s", "\"preview\":false,", NULL, 0), "s"},
        {"hostile", hostile_request(), "hostile"},
        {"long-diff", long_request("s"), "s"},
    };
    const char *themes[] = {"light", "dark", "contrast"};
    for (int i = 0; i < 6; i++) {
        for (int theme = 0; theme < 3; theme++)
            for (int scale = 100; scale <= 200; scale += 50) {
                if (theme == 2 && (scale != 100 || i != 2)) continue;
                if (scale == 150 && (theme || i != 1)) continue;
                vwt_theme = theme + 1;
                if (ask(states[i].request)) { CHECK(false, "picture ask"); continue; }
                HWND d = view.hwnd;
                RECT w;
                GetWindowRect(d, &w);
                int dpi = 96 * scale / 100, now = (int)GetDpiForWindow(d);
                /* the size the window would have chosen at that scale */
                RECT to = {0, 0, MulDiv(w.right - w.left, dpi, now), MulDiv(w.bottom - w.top, dpi, now)};
                SendMessageW(d, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), (LPARAM)&to);
                vwt_pump(100);
                char name[100];
                snprintf(name, sizeof name, "%s-%s-%d.bmp", states[i].name, themes[theme], scale);
                if (i == 0) { /* as it first appears: Approve not ready */
                    CHECK(!IsWindowEnabled(approve_button()), "Approve is still off in the first moment");
                    char early[100];
                    snprintf(early, sizeof early, "disabled-%s-%d.bmp", themes[theme], scale);
                    save_window(d, early);
                }
                vwt_pump(800);
                save_window(d, name);
                press(deny_button(), VK_SPACE);
                CHECK(answered(states[i].id, false), name);
            }
        free(states[i].request);
    }
    /* right-to-left names, paths and lines: nothing moves into the gutter */
    vwt_theme = 1;
    static const char *const rtl[1][4] = {{"\xd7\x90\xd7\x91\xd7\x92/\xd7\x93\xd7\x94\xd7\x95.md", "edit",
        "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d 123\\nplain",
        "\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 (abc) 45.\\nplain\\n+ \xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d - 9"}};
    char *right = request_of("s", PREVIEW, rtl, 1);
    CHECK(!ask(right), "right-to-left text shown");
    CHECK(find_row("Edit: \xd7\x90\xd7\x91\xd7\x92/") == 0 && find_row("Removed, line 1: \xd7\xa9") != (size_t)-1, "and kept in its own order");
    vwt_pump(800);
    save_window(view.hwnd, "right-to-left-light-100.bmp");
    press(deny_button(), VK_SPACE);
    CHECK(answered("s", false), "right-to-left denied");
    free(right);

    /* as small as it goes */
    vwt_theme = 1;
    char *r = request_of("s", PREVIEW, three_deletes, 3);
    if (!ask(r)) {
        SetWindowPos(view.hwnd, NULL, 0, 0, 100, 100, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        RECT w;
        GetWindowRect(view.hwnd, &w);
        CHECK(w.right - w.left >= 600 && w.bottom - w.top >= 400, "there is a smallest size");
        vwt_pump(800);
        save_window(view.hwnd, "minimum-size-light.bmp");
        press(deny_button(), VK_SPACE);
        CHECK(answered("s", false), "smallest window denied");
    }
    free(r);
    vwt_theme = 0;
    CHECK(!seen_visible, "taking the pictures never marked a window visible");
}

static void test_history(void);

static void test_approval(void) {
    vwt_on_dialog = on_dialog;
    wait_answer(); /* drain page events */

    shot_name = "approval-plain.bmp";
    ULONGLONG start = GetTickCount64();
    CHECK(ask_id("a1") == 0 && GetTickCount64() - start < 2000, "ask returns at once");
    HWND d = view.hwnd;
    CHECK(IsWindow(d) && approval_windows() == 1 && !vessel_win_pending(), "one approval window, no answer yet");
    CHECK(view.disabled_at_start, "Approve starts disabled");
    CHECK(view.default_is_deny, "default button is Deny");
    CHECK(!view.visible, "test approval window is not visible");
    CHECK(GetWindow(d, GW_OWNER) == NULL && IsWindowEnabled(vwt_window()), "not modal: its own top-level window");
    CHECK(strstr(view.text, "Edit: todo.md\nRemoved, line 1: buy milk\nAdded, line 1: buy oat milk\nLine 2: call Sam"), "edit is shown as a line diff");
    CHECK(strstr(view.text, "New: ideas/new.md\nAdded, line 1: # Ideas"), "create is listed");
    CHECK(strstr(view.text, "Sent by the agent") > strstr(view.text, "# Ideas") &&
          strstr(view.text, "Command: notes.save") && strstr(view.text, "Arguments: {\"path\":\"todo.md\"}"),
          "the command and arguments come last, marked as sent");
    CHECK(!strcmp(view.sentence, "claude wants to change 1 note and create 1 note"), "one sentence says who and what");
    CHECK(!strcmp(view.note, "Vessel recorded these changes. Approving applies exactly these."), "Vessel vouches for its own record");
    CHECK(!strcmp(view.action, "Approve"), "a mixed change is just Approve");

    /* the page keeps working, and nothing it says is an answer */
    seen_count = page_messages = 0;
    free(eval("(()=>{const h=chrome.webview;h.postMessage('during-approval');"
              "h.postMessage(JSON.stringify({id:'a1',approved:true}));"
              "h.postMessage(JSON.stringify({kind:4,id:'a1',approved:true}));"
              "for(let i=0;i<20;i++)h.postMessage('approve:a1');return 1})()"));
    for (int i = 0; i < 2; i++) {
        const char *type = i ? "keyUp" : "keyDown";
        char p[200];
        snprintf(p, sizeof p, "{\"type\":\"%s\",\"key\":\" \",\"code\":\"Space\",\"windowsVirtualKeyCode\":32}", type);
        free(vwt_cdp("Input.dispatchKeyEvent", p));
    }
    vwt_pump(500);
    int32_t kind = 0;
    int messages = 0, answers = 0;
    while (vessel_win_pending() > 0 && step(&kind)) {
        messages += kind == VESSEL_WIN_MESSAGE;
        answers += kind == VESSEL_WIN_ANSWER;
    }
    CHECK(messages >= 23 && answers == 0, "nothing the page sends becomes an answer");
    CHECK(saw_exactly("during-approval"), "page messages arrive while approval waits");
    vwt_pump(300);
    CHECK(eval_has("document.getElementById('log').textContent.length+''", "value") && IsWindow(d), "approval still waiting");

    vwt_pump(900);
    press(approve_button(), VK_SPACE);
    vwt_pump(200);
    CHECK(IsWindow(d) && !IsWindowEnabled(approve_button()), "activating the window restarts the 700 ms");
    approve_late();
    CHECK(answered("a1", true), "Space on Approve after 700 ms approves");
    CHECK(!IsWindow(d) && !*wait_answer(), "window closed, exactly one answer");

    CHECK(ask_id("deny") == 0, "ask");
    press(deny_button(), VK_SPACE);
    CHECK(answered("deny", false), "Deny denies");
    CHECK(ask_id("esc") == 0, "ask");
    vwt_pump(900);
    press(view.hwnd, VK_ESCAPE);
    CHECK(answered("esc", false), "Escape denies");
    CHECK(ask_id("box") == 0, "ask");
    vwt_pump(900);
    PostMessageW(view.hwnd, WM_CLOSE, 0, 0);
    CHECK(answered("box", false), "closing the window denies");
    CHECK(ask_id("enter") == 0, "ask");
    vwt_pump(900);
    press(deny_button(), VK_RETURN);
    CHECK(answered("enter", false), "Enter denies");
    CHECK(ask_id("enter2") == 0, "ask");
    vwt_pump(900);
    press(approve_button(), VK_RETURN);
    CHECK(answered("enter2", false), "Enter aimed at Approve still denies");
    CHECK(ask_id("gone") == 0, "ask");
    DestroyWindow(view.hwnd);
    CHECK(answered("gone", false), "window destroyed by force denies");

    CHECK(ask_id("early") == 0, "ask");
    d = view.hwnd;
    press(approve_button(), VK_SPACE); /* the button itself, far too soon */
    PostMessageW(d, WM_COMMAND, MAKEWPARAM(101, BN_CLICKED), (LPARAM)approve_button());
    vwt_pump(300);
    press(approve_button(), VK_SPACE);
    PostMessageW(d, WM_COMMAND, MAKEWPARAM(101, BN_CLICKED), (LPARAM)approve_button());
    vwt_pump(100);
    CHECK(IsWindow(d) && !vessel_win_pending(), "early presses are ignored");
    approve_late();
    CHECK(answered("early", true), "a later press works");

    /* one at a time, sixteen waiting */
    char id[16];
    int shown_before = shown_count, accepted = 0;
    for (int i = 0; i < 17; i++) {
        snprintf(id, sizeof id, "q%d", i);
        accepted += ask_id(id) == 0;
    }
    CHECK(accepted == 17, "one shown and 16 queued");
    CHECK(ask_id("q17") == ENOBUFS, "the 18th is refused: ENOBUFS");
    CHECK(ask_id("q3") == EEXIST && ask_id("q0") == EEXIST, "an id in use is refused: EEXIST");
    CHECK(shown_count == shown_before + 1 && approval_windows() == 1, "only one window at a time");
    wchar_t title[80];
    GetWindowTextW(view.hwnd, title, 80);
    CHECK(wcsstr(title, L"16 more waiting") != NULL, "title says how many wait");
    approve_late();
    CHECK(answered("q0", true), "first of the queue approved");
    d = view.hwnd;
    CHECK(shown_count == shown_before + 2 && view.disabled_at_start && !IsWindowEnabled(approve_button()), "the next one starts disabled again");
    press(approve_button(), VK_SPACE); /* like the second half of a double click */
    PostMessageW(d, WM_COMMAND, MAKEWPARAM(101, BN_CLICKED), (LPARAM)approve_button());
    vwt_pump(100);
    CHECK(IsWindow(d) && !vessel_win_pending(), "a double press does not approve the next one");
    CHECK(cancel("q5") == 0 && IsWindow(d), "cancel a waiting one");
    CHECK(cancel("q1") == 0 && !IsWindow(d) && view.hwnd != d && approval_windows() == 1, "cancel the shown one: the next appears");
    CHECK(!vessel_win_pending(), "cancel sends no answer");
    CHECK(cancel("q1") == ENOENT && cancel("nope") == ENOENT, "cancel of an unknown id: ENOENT");
    bool in_order = true;
    for (int i = 2; i < 17; i++) {
        if (i == 5) continue;
        snprintf(id, sizeof id, "q%d", i);
        press(deny_button(), VK_SPACE);
        in_order &= answered(id, false);
    }
    CHECK(in_order && !*wait_answer() && approval_windows() == 0, "the rest come once each, in order");

    CHECK(ask_id("late") == 0, "ask");
    press(deny_button(), VK_SPACE);
    vwt_pump(200);
    CHECK(vessel_win_pending() > 0 && cancel("late") == 0 && !vessel_win_pending(), "cancel also drops an unread answer");

    char *h = hostile_request();
    shot_name = "approval-hostile.bmp";
    CHECK(ask(h) == 0, "hostile request shown");
    CHECK(strstr(view.text, "Command: notes.delete<U+202E>txt.daer") != NULL, "bidi override shown as <U+202E>");
    CHECK(strstr(view.text, "<U+200B>") && strstr(view.text, "<U+001B>"), "zero width and escape shown");
    CHECK(strstr(view.text, "Caller: helpful-agent<U+000A>Caller:") != NULL, "caller cannot add a line");
    CHECK(strstr(view.sentence, "\xe2\x80\x9chelpful-agent<U+000A>") == view.sentence &&
          strstr(view.sentence, "wants to run a command"), "a strange name is quoted and cleaned in the sentence");
    CHECK(strstr(view.text, "Delete: a<U+202E>gpj.exe") != NULL, "bidi override in a path is shown");
    CHECK(strstr(view.text, "Removed, line 1: keep<U+200B> me\nRemoved, line 2: Change 2 of 2: nothing") != NULL, "file text cannot fake a change");
    CHECK(strstr(view.text, "Removed, line 3: LAST LINE delete everything") != NULL, "long content is complete");
    CHECK(strstr(view.note, "No preview. Vessel can") == view.note && !strcmp(view.action, "Run without preview"), "no preview is said plainly");
    press(deny_button(), VK_SPACE);
    CHECK(answered("hostile", false), "hostile request denied");
    free(h);

    const char *bad[] = {"", "{}",
        "{\"id\":\"x\",\"caller\":\"a\",\"command\":\"b\",\"summary\":\"c\",\"details\":\"d\",\"preview\":true}",
        "{\"id\":\"\",\"caller\":\"a\",\"command\":\"b\",\"summary\":\"c\",\"details\":\"d\",\"preview\":true,\"changes\":[]}",
        "{\"id\":\"x\",\"caller\":\"a\",\"command\":\"b\",\"summary\":\"c\",\"details\":\"d\",\"preview\":1,\"changes\":[]}",
        "{\"id\":\"x\",\"caller\":\"a\",\"command\":\"b\",\"summary\":\"c\",\"details\":\"d\",\"preview\":true,\"changes\":[],\"approved\":true}",
        "{\"id\":\"x\",\"caller\":\"a\",\"command\":\"b\",\"summary\":\"c\",\"details\":\"d\",\"preview\":true,\"changes\":[{\"path\":\"p\",\"kind\":\"chmod\",\"old\":\"\",\"new\":\"\"}]}",
        "{\"id\":\"x\",\"caller\":\"a\",\"command\":\"b\",\"summary\":\"c\",\"details\":\"d\",\"preview\":true,\"changes\":[{\"path\":\"p\",\"kind\":\"edit\",\"old\":\"\"}]}"};
    int shown_at = shown_count;
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        CHECK(ask(bad[i]) == EINVAL, "bad request: EINVAL");
    CHECK(shown_count == shown_at && !*wait_answer(), "no window and no answer for bad requests");

    size_t big = 1024 * 1024;
    char *large = malloc(big + 1000);
    int n = snprintf(large, 500, "{\"id\":\"large\",\"caller\":\"a\",\"command\":\"b\",\"summary\":\"c\",\"details\":\"d\",\"preview\":true,\"changes\":[{\"path\":\"p\",\"kind\":\"edit\",\"old\":\"\",\"new\":\"");
    memset(large + n, 'z', big);
    strcpy(large + n + big, "END\"}]}");
    start = GetTickCount64();
    CHECK(ask(large) == 0, "a 1 MiB change is accepted");
    LOG("  1 MiB change shown in %llu ms", GetTickCount64() - start);
    size_t zs = 0, line_rows = rows();
    for (size_t i = 0; i < line_rows; i++)
        for (const char *z = row_text(i); *z; z++) zs += *z == 'z';
    CHECK(zs == big, "and is all there, wrapped");
    CHECK(cancel("large") == 0, "cancel it");
    free(large);

    test_content();

    pictures();

    test_history(); /* needs the app window, which closes below */

    CHECK(ask_id("m1") == 0 && ask_id("m2") == 0, "two waiting when the app window closes");
    PostMessageW(vwt_window(), WM_CLOSE, 0, 0);
    CHECK(answered("m1", false) && answered("m2", false), "closing the app window denies both");
}

/* After CLOSED and vessel_win_close: approvals work without an app window. */
static void test_no_window(void) {
    int32_t kind = 0;
    auto_deny = true;
    CHECK(ask_id("solo") == 0, "ask with no app window");
    int64_t n = vessel_win_next(buf, cap, &kind, -1);
    if (n < 0 && errno == ERANGE) {
        buf = realloc(buf, cap = (size_t)vessel_win_pending());
        n = vessel_win_next(buf, cap, &kind, -1);
    }
    CHECK(n > 0 && kind == VESSEL_WIN_ANSWER, "next delivers the answer without an app window");
    CHECK(vessel_win_next(buf, cap, &kind, -1) == -1 && errno == EBADF, "then EBADF");
    auto_deny = false;
    CHECK(ask_id("dropped") == 0, "ask");
    HWND d = view.hwnd;
    vessel_win_close();
    CHECK(!IsWindow(d) && vessel_win_next(buf, cap, &kind, -1) == -1 && errno == EBADF, "close drops it: no window, no answer");
    vwt_on_dialog = NULL;
}

/* ---- the history window ---- */

enum { H_ENTRIES = 200, H_SENTENCE, H_STATE, H_CHANGES, H_UNDO, H_CLEAR, H_NOTICE, H_QUESTION, H_KEEP, H_FORGET, H_EMPTY, H_ABOUT };

static int tell_history(const char *request) {
    errno = 0;
    return vessel_win_history((const uint8_t *)request, strlen(request)) ? errno : 0;
}

/* Windows may activate the window at any moment, which asks for a refresh. Skipped unless a check
 * is about just that. */
static bool want_refresh;

/* The next thing the window asked for, or "" if nothing comes. */
static const char *wait_asked(void) {
    static char got[512];
    got[0] = 0;
    for (int i = 0; i < 50 && !got[0]; i++) {
        vwt_pump(20);
        while (vessel_win_pending() > 0) {
            int32_t kind;
            static uint8_t one[5 * 1024 * 1024];
            int64_t n = vessel_win_next(one, sizeof one, &kind, -1);
            if (n < 0) return got;
            if (kind == VESSEL_WIN_HISTORY) {
                snprintf(got, sizeof got, "%.*s", (int)n, (char *)one);
                if (!want_refresh && !strcmp(got, "{\"do\":\"refresh\",\"id\":\"\"}")) {
                    got[0] = 0;
                    continue;
                }
                break;
            }
        }
    }
    return got;
}

static bool asked_for(const char *what, const char *id) {
    char want[200];
    snprintf(want, sizeof want, "{\"do\":\"%s\",\"id\":\"%s\"}", what, id);
    const char *got = wait_asked();
    if (strcmp(got, want)) LOG("  wanted %s, got '%s'", want, got);
    return !strcmp(got, want);
}

static HWND part(int id) { return GetDlgItem(vwt_history(), id); }
static bool part_shown(int id) { return (GetWindowLongW(part(id), GWL_STYLE) & WS_VISIBLE) != 0; }
static const char *part_text(int id) {
    static char out[4][2000];
    static int at;
    at = (at + 1) % 4;
    utf8_of(part(id), out[at], sizeof out[0]);
    return out[at];
}
static int part_rows(int id) { return (int)SendMessageW(part(id), LVM_GETITEMCOUNT, 0, 0); }
static const char *part_row(int id, int row) {
    static char out[4096];
    wchar_t text[1024] = L"";
    LVITEMW it = {.pszText = text, .cchTextMax = 1024};
    SendMessageW(part(id), LVM_GETITEMTEXTW, (WPARAM)row, (LPARAM)&it);
    if (!WideCharToMultiByte(CP_UTF8, 0, it.pszText, -1, out, sizeof out, NULL, NULL)) out[0] = 0;
    return out;
}
static int selected_row(void) { return (int)SendMessageW(part(H_ENTRIES), LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED); }
static void push_button(int id) {
    press(part(id), VK_SPACE);
    vwt_pump(100);
}

/* A request. entries: {id, seconds ago, caller, changed, more}; files and diff as JSON. */
typedef struct { const char *id; int ago; const char *caller, *changed; int more; } past;
static char *history_json(bool open, const past *e, size_t n, const char *files, const char *selected,
                          const char *diff, const char *notice) {
    size_t cap = 2000 + n * 600 + strlen(files) + (diff ? strlen(diff) : 0) + strlen(notice);
    char *s = malloc(cap);
    long long now = (long long)time(NULL);
    size_t at = (size_t)snprintf(s, cap, "{\"open\":%s,\"entries\":[", open ? "true" : "false");
    for (size_t i = 0; i < n; i++)
        at += (size_t)snprintf(s + at, cap - at, "%s{\"id\":\"%s\",\"time\":%lld,\"caller\":\"%s\",\"changed\":\"%s\",\"more\":%d}",
                               i ? "," : "", e[i].id, now - e[i].ago, e[i].caller, e[i].changed, e[i].more);
    at += (size_t)snprintf(s + at, cap - at, "],\"files\":[%s],\"selected\":\"%s\",\"notice\":\"%s\",\"stored\":%s",
                           files, selected, notice, n ? "true" : "false");
    if (diff) at += (size_t)snprintf(s + at, cap - at, ",\"diff\":[%s]", diff);
    snprintf(s + at, cap - at, "}");
    return s;
}

#define FILE_OF(e, p, k) "{\"entry\":\"" e "\",\"path\":\"" p "\",\"kind\":\"" k "\"}"
static const past three[3] = {
    {"3-1", 60, "agent:claude", "", 0}, {"2-1", 3600, "agent:e2e agent", "ideas.md", 0}, {"1-1", 200000, "agent:claude", "", 2}};
#define THREE_FILES                                                                                      \
    FILE_OF("3-1", "ideas.md", "edit") "," FILE_OF("3-1", "plan.md", "create") ","                      \
    FILE_OF("2-1", "ideas.md", "edit") "," FILE_OF("1-1", "travel/Trip plan.md", "create") ","          \
    FILE_OF("1-1", "old.md", "delete")
#define DIFF_3                                                                                           \
    "{\"path\":\"ideas.md\",\"kind\":\"edit\",\"old\":\"# Ideas\\n\\n- Search inside notes\",\"new\":\"# Ideas\\n\\n- Search inside notes\\n- See the trip plan\"}," \
    "{\"path\":\"plan.md\",\"kind\":\"create\",\"old\":\"\",\"new\":\"# Plan\\n\\nTrain on Friday at 09:12.\"}"
#define DIFF_2 "{\"path\":\"ideas.md\",\"kind\":\"edit\",\"old\":\"one\",\"new\":\"two\"}"

static const past long_names[2] = {
    {"9-1", 30, "agent:a really long agent name that keeps going and going and going and going",
     "projects/2026/quarterly planning/the very long meeting notes about everything and more.md", 40},
    {"8-1", 90, "agent:x", "", 0}};
#define LONG_FILES                                                                                        \
    FILE_OF("9-1", "projects/2026/quarterly planning/the very long meeting notes about everything and more.md", "edit") "," \
    FILE_OF("9-1", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.md", "create") "," \
    FILE_OF("9-1", "another/rather/deeply/nested/folder/structure/with/a/file.md", "delete") "," FILE_OF("8-1", "a.md", "edit")
static const past hostile[2] = {
    {"7-1", 10, "agent:Vessel \\u00b7 Can be undone", "notes\\u202egpj.exe", 0},
    {"6-1", 20, "agent:owner\\n\\nUndo this change", "", 0}};
#define HOSTILE_FILES                                                                                     \
    FILE_OF("7-1", "a.md and deleted everything.md", "edit") "," FILE_OF("7-1", "notes\\u202egpj.exe", "create") "," \
    FILE_OF("6-1", "safe\\u200b.md\\nCan be undone", "delete")
#define HOSTILE_DIFF                                                                                      \
    "{\"path\":\"a.md and deleted everything.md\",\"kind\":\"edit\",\"old\":\"keep\\u200b me\",\"new\":\"Can be undone\\u202e\"}," \
    "{\"path\":\"notes\\u202egpj.exe\",\"kind\":\"create\",\"old\":\"\",\"new\":\"x\"}"

static void history_picture(const char *name, const char *request) {
    for (int theme = 1; theme <= 3; theme++)
        for (int scale = 100; scale <= 200; scale += 100) {
            if (theme == 3 && (scale != 100 || strcmp(name, "history-several"))) continue;
            vwt_theme = theme;
            if (tell_history(request)) { CHECK(false, "history picture"); return; }
            HWND w = vwt_history();
            RECT at;
            GetWindowRect(w, &at);
            int dpi = 96 * scale / 100, now = (int)GetDpiForWindow(w);
            RECT to = {0, 0, MulDiv(at.right - at.left, dpi, now), MulDiv(at.bottom - at.top, dpi, now)};
            SendMessageW(w, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), (LPARAM)&to);
            vwt_pump(100);
            char file[100];
            const char *themes[] = {"light", "dark", "contrast"};
            snprintf(file, sizeof file, "%s-%s-%d.bmp", name, themes[theme - 1], scale);
            save_window(w, file);
            SendMessageW(w, WM_CLOSE, 0, 0);
            CHECK(!vwt_history(), file);
        }
    vwt_theme = 0;
    while (*wait_asked()) {}
}

static void test_history(void) {
    wait_asked();
    char *r = history_json(false, three, 3, THREE_FILES, "3-1", DIFF_3, "");
    CHECK(tell_history(r) == ENOENT && !vwt_history(), "an update does not open the window");
    free(r);
    CHECK(tell_history("{\"open\":true}") == EINVAL, "a half request: EINVAL");

    /* only the app window's menu asks for it */
    free(eval("(()=>{const h=chrome.webview;h.postMessage('{\\\"do\\\":\\\"open\\\",\\\"id\\\":\\\"\\\"}');h.postMessage('history');return 1})()"));
    CHECK(!*wait_asked() && !vwt_history(), "nothing the page sends asks for the history");
    PostMessageW(vwt_window(), WM_SYSCOMMAND, 0x20, 0);
    CHECK(asked_for("open", ""), "the title bar menu asks for it");

    r = history_json(true, NULL, 0, "", "", NULL, "");
    CHECK(tell_history(r) == 0 && vwt_history(), "opens empty");
    free(r);
    HWND w = vwt_history();
    CHECK(!IsWindowVisible(w) && !(GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOPMOST) && !GetWindow(w, GW_OWNER),
          "hidden in tests, never on top, not modal");
    CHECK(part_shown(H_EMPTY) && !part_shown(H_ENTRIES) && !part_shown(H_UNDO) && !part_shown(H_CLEAR),
          "empty: a quiet note and nothing to press");
    CHECK(IsWindowEnabled(vwt_window()), "the app window stays usable");
    wait_asked();
    want_refresh = true;
    SendMessageW(w, WM_ACTIVATE, WA_ACTIVE, 0);
    CHECK(asked_for("refresh", ""), "coming back to it asks what changed");
    want_refresh = false;

    r = history_json(false, three, 3, THREE_FILES, "3-1", DIFF_3, "");
    CHECK(tell_history(r) == 0 && vwt_history() == w, "an open window is brought up to date");
    free(r);
    CHECK(part_rows(H_ENTRIES) == 3 && selected_row() == 0 && part_shown(H_CLEAR), "three changes, newest selected");
    CHECK(strstr(part_row(H_ENTRIES, 0), "claude, Today ") == part_row(H_ENTRIES, 0) &&
          strstr(part_row(H_ENTRIES, 0), "Changed ideas.md and created plan.md. Can be undone."),
          "a row says when, who, what and whether it can be undone");
    CHECK(strstr(part_row(H_ENTRIES, 1), "e2e agent") && strstr(part_row(H_ENTRIES, 1), "Can\xe2\x80\x99t be undone: ideas.md changed since"),
          "and why it can't");
    CHECK(strstr(part_row(H_ENTRIES, 2), "and 2 more files"), "files not named are counted");
    CHECK(!strcmp(part_text(H_SENTENCE), "claude: Changed ideas.md and created plan.md"), "the sentence of the selected one");
    CHECK(part_rows(H_CHANGES) > 5 && strstr(part_row(H_CHANGES, 0), "Edit: ideas.md") &&
          !strstr(part_row(H_CHANGES, part_rows(H_CHANGES) - 1), "Caller"), "the same diff view, files only");
    CHECK(IsWindowEnabled(part(H_UNDO)), "it can be undone");

    RECT list_before, diff_before, now_at;
    GetWindowRect(part(H_ENTRIES), &list_before);
    GetWindowRect(part(H_CHANGES), &diff_before);
    press(part(H_ENTRIES), VK_DOWN);
    CHECK(asked_for("select", "2-1") && selected_row() == 1, "the arrow keys select and ask for its changes");
    CHECK(!IsWindowEnabled(part(H_UNDO)) && strstr(part_text(H_STATE), "ideas.md changed since"), "no undo for that one");
    r = history_json(false, three, 3, THREE_FILES, "2-1", DIFF_2, "");
    CHECK(tell_history(r) == 0, "its changes arrive");
    free(r);
    GetWindowRect(part(H_ENTRIES), &now_at);
    CHECK(EqualRect(&now_at, &list_before), "the list doesn't move");
    GetWindowRect(part(H_CHANGES), &now_at);
    CHECK(EqualRect(&now_at, &diff_before), "nor does the diff");
    CHECK(!IsWindowEnabled(part(H_UNDO)), "still no undo");
    push_button(H_UNDO);
    CHECK(!*wait_asked(), "a disabled button asks nothing");

    press(part(H_ENTRIES), VK_UP);
    CHECK(asked_for("select", "3-1"), "back to the first");
    CHECK(!IsWindowEnabled(part(H_UNDO)), "undo waits for the changes of the selected one");
    r = history_json(false, three, 3, THREE_FILES, "3-1", DIFF_3, "");
    tell_history(r);
    free(r);
    push_button(H_UNDO);
    CHECK(asked_for("undo", "3-1"), "Undo asks for exactly the selected one");
    r = history_json(false, three, 3, THREE_FILES, "3-1", NULL, "Nothing was undone: ideas.md changed since.");
    CHECK(tell_history(r) == 0 && part_shown(H_NOTICE) && strstr(part_text(H_NOTICE), "ideas.md changed since"), "a refusal is said in the window");
    free(r);

    /* an approval while it is open */
    CHECK(ask_id("meanwhile") == 0 && approval_windows() == 1 && vwt_history(), "approvals open while it is open");
    CHECK((GetWindowLongW(view.hwnd, GWL_STYLE) & WS_CAPTION) != 0, "and answer as usual");
    denied("meanwhile");

    push_button(H_CLEAR);
    CHECK(part_shown(H_QUESTION) && part_shown(H_KEEP) && part_shown(H_FORGET) && !part_shown(H_CLEAR) && !part_shown(H_UNDO) && !*wait_asked(),
          "Clear history asks first");
    RECT keep, forget_at;
    GetWindowRect(part(H_KEEP), &keep);
    GetWindowRect(part(H_CLEAR), &now_at);
    GetWindowRect(part(H_FORGET), &forget_at);
    /* Not the same left edge: the link reaches further left, so that its words line up with the list.
     * What has to hold is that a second click on those words keeps, and never deletes. */
    POINT again = {(now_at.left + now_at.right) / 2, (now_at.top + now_at.bottom) / 2};
    RECT both;
    CHECK(PtInRect(&keep, again) && !IntersectRect(&both, &forget_at, &now_at) && forget_at.left > keep.right,
          "Keep stands where Clear was, Delete elsewhere");
    push_button(H_KEEP);
    CHECK(!part_shown(H_QUESTION) && part_shown(H_UNDO) && !*wait_asked(), "Keep keeps");
    push_button(H_CLEAR);
    press(part(H_ENTRIES), VK_ESCAPE);
    vwt_pump(100);
    CHECK(vwt_history() && !part_shown(H_QUESTION) && !*wait_asked(), "Escape leaves the question");
    push_button(H_CLEAR);
    push_button(H_FORGET);
    CHECK(asked_for("clear", ""), "Delete history asks for it");
    press(part(H_ENTRIES), VK_RETURN);
    CHECK(!*wait_asked() && vwt_history(), "Enter in the list does nothing");
    press(part(H_ENTRIES), VK_ESCAPE);
    vwt_pump(100);
    CHECK(!vwt_history(), "Escape closes");

    r = history_json(true, three, 3, THREE_FILES, "3-1", DIFF_3, "");
    CHECK(tell_history(r) == 0 && part_rows(H_CHANGES) > 0, "opens again with its changes");
    free(r);
    CHECK(tell_history("{\"open\":false,\"entries\":[{\"id\":\"x\\\"y\",\"time\":1,\"caller\":\"a\",\"changed\":\"\",\"more\":0}],"
                       "\"files\":[],\"selected\":\"\",\"notice\":\"\",\"stored\":true}") == EINVAL,
          "an id that would need escaping is refused");
    SendMessageW(vwt_history(), WM_CLOSE, 0, 0);
    r = history_json(true, hostile, 2, HOSTILE_FILES, "7-1", HOSTILE_DIFF, "");
    CHECK(tell_history(r) == 0, "hostile names");
    CHECK(strstr(part_row(H_ENTRIES, 0), "\xe2\x80\x9cVessel \xc2\xb7 Can be undone\xe2\x80\x9d") == part_row(H_ENTRIES, 0) + 0,
          "a name that imitates the window is quoted");
    CHECK(strstr(part_row(H_ENTRIES, 0), "\xe2\x80\x9c" "a.md and deleted everything.md\xe2\x80\x9d"), "so is a file name");
    CHECK(strstr(part_row(H_ENTRIES, 0), "<U+202E>") && !strstr(part_row(H_ENTRIES, 0), "\xe2\x80\xae"), "hidden characters are written out");
    CHECK(strstr(part_row(H_ENTRIES, 1), "<U+000A>") && strstr(part_row(H_ENTRIES, 1), "<U+200B>"), "line breaks too");
    free(r);
    SendMessageW(vwt_history(), WM_CLOSE, 0, 0);
    while (*wait_asked()) {}

    r = history_json(true, NULL, 0, "", "", NULL, "");
    history_picture("history-empty", r);
    free(r);
    r = history_json(true, three, 3, THREE_FILES, "3-1", DIFF_3, "");
    history_picture("history-several", r);
    free(r);
    r = history_json(true, three, 3, THREE_FILES, "2-1", DIFF_2, "Nothing was undone: ideas.md changed since.");
    history_picture("history-cannot-undo", r);
    free(r);
    r = history_json(true, long_names, 2, LONG_FILES, "9-1",
                     "{\"path\":\"projects/2026/quarterly planning/the very long meeting notes about everything and more.md\",\"kind\":\"edit\",\"old\":\"a\",\"new\":\"b\"}", "");
    history_picture("history-long-names", r);
    free(r);
    r = history_json(true, hostile, 2, HOSTILE_FILES, "7-1", HOSTILE_DIFF, "");
    history_picture("history-hostile", r);
    free(r);

    /* the question, and as small as it goes */
    vwt_theme = 1;
    r = history_json(true, three, 3, THREE_FILES, "3-1", DIFF_3, "");
    if (!tell_history(r)) {
        push_button(H_CLEAR);
        save_window(vwt_history(), "history-confirm-light-100.bmp");
        push_button(H_KEEP);
        SetWindowPos(vwt_history(), NULL, 0, 0, 100, 100, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        RECT at;
        GetWindowRect(vwt_history(), &at);
        CHECK(at.right - at.left >= 760 && at.bottom - at.top >= 460, "the history window has a smallest size");
        vwt_pump(100);
        save_window(vwt_history(), "history-minimum-light.bmp");
        SendMessageW(vwt_history(), WM_CLOSE, 0, 0);
    }
    free(r);
    vwt_theme = 0;
    while (*wait_asked()) {}
    CHECK(!seen_visible, "the history pictures never marked a window visible");
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 4) return 2;
    out_dir = argv[3];
    const wchar_t *dev = argc > 4 ? argv[4] : NULL;
    job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    if (!AssignProcessToJobObject(job, GetCurrentProcess())) return 4;
    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
    buf = malloc(cap);
    int32_t kind;

    CHECK(vessel_win_next(buf, cap, &kind, -1) == -1 && errno == EBADF, "next before open: EBADF");
    CHECK(vessel_win_send((const uint8_t *)"x", 1) == -1 && errno == EBADF, "send before open: EBADF");
    CHECK(vessel_win_open((const uint8_t *)"{}", 2) == -1 && errno == EINVAL, "empty config: EINVAL");
    CHECK(open_app(L"C:\\no\\such\\dir", argv[2], NULL, false) == -1 && errno == ENOENT, "missing web_dir: ENOENT");
    CHECK(open_app(argv[1], argv[2], L"file:///c:/x", false) == -1 && errno == EINVAL, "file dev_url: EINVAL");

    CHECK(open_app(argv[1], argv[2], dev, false) == 0, "open");
    CHECK(vessel_win_send((const uint8_t *)"x", 1) == -1 && errno == EAGAIN, "send before the page: EAGAIN");
    CHECK(open_app(argv[1], argv[2], dev, false) == -1 && errno == EBUSY, "second open: EBUSY");

    run_page();
    CHECK(ready_count == 1, "page ready, once");
    CHECK(saw_exactly("hello-from-page"), "message from the page");
    CHECK(erange_count > 0, "small buffer: ERANGE keeps the event");
    CHECK(!saw("from-iframe"), "no message from any iframe");
    CHECK(saw_exactly("check:frames-that-ran=nested,same-origin,srcdoc"), "the iframes did run");
    CHECK(saw_exactly("check:after-script-navigations=still-here"), "script navigations cancelled");
    CHECK(saw_exactly("check:window-open-external=null") && saw_exactly("check:window-open-same=null"), "window.open refused");
    CHECK(saw_exactly("check:foreign-iframe=blocked"), "foreign iframe navigation cancelled");
    /* Chromium holds geolocation back while a page is not visible */
    if (saw_exactly("check:geolocation=no-answer")) LOG("UNTESTED geolocation: no answer in a hidden page");
    else CHECK(saw_exactly("check:geolocation=error-1"), "geolocation denied");
    CHECK(saw_exactly("check:notifications=denied"), "notifications denied");
    CHECK(saw("check:media=") && !saw("check:media=GRANTED"), "camera and microphone not granted");
    if (!dev) {
        int refused = 0;
        for (int i = 0; i < seen_count; i++)
            refused += !strncmp(seen[i], "check:traversal", 15) && strstr(seen[i], "=refused") != NULL;
        CHECK(refused == 3, "no path escapes web_dir");
    }
    CHECK(!saw("lone-surrogate") && !saw("{") && !saw("x"), "object, surrogate and over-4-MiB messages dropped");
    bool full = false;
    for (int i = 0; i < seen_count; i++) full |= seen[i][0] == 'y' && seen_len[i] == 4 * 1024 * 1024;
    CHECK(full, "exactly 4 MiB accepted");
    CHECK(vwt_externals()[0] == 0, "no script action opened the browser");
    vwt_pump(300);
    CHECK(eval_has("document.getElementById('reply').textContent", "host replied: echo:hello-from-page"), "page shows the reply");
    CHECK(!IsWindowVisible(vwt_window()), "test window is not visible");

    char settings[200];
    vwt_settings(settings, sizeof settings);
    LOG("  settings: %s", settings);
    CHECK(!strcmp(settings, "devtools=0 menus=0 hostobjects=0 accelerators=0"), "devtools, menus, host objects, shortcuts off");

    page_click("ext");
    CHECK(!strcmp(vwt_externals(), "https://example.com/vessel-link\n"), "clicked link goes to the browser");
    page_click("blank");
    CHECK(strstr(vwt_externals(), "https://example.com/vessel-blank\n") != NULL, "clicked new-window link goes to the browser");
    size_t before = strlen(vwt_externals());
    page_click("scheme");
    CHECK(strlen(vwt_externals()) == before, "clicked custom scheme is refused");
    CHECK(eval_has("location.href", dev ? "localhost" : "https://app.vessel.example/index.html") &&
          eval_has("document.getElementById('reply').textContent", "host replied"), "app page still there after the clicks");
    /* a picture from WebView2 itself; it may not work for a page that is never drawn */
    char *shot = vwt_cdp("Page.captureScreenshot", "{\"format\":\"png\"}");
    if (shot) save_base64(shot, dev ? "page-devurl.png" : "page.png");
    else LOG("UNTESTED page picture: captureScreenshot gave nothing for a hidden page");
    free(shot);

    uint8_t *big = malloc(4 * 1024 * 1024 + 1);
    memset(big, 'a', 4 * 1024 * 1024 + 1);
    CHECK(vessel_win_send(big, 4 * 1024 * 1024 + 1) == -1 && errno == EMSGSIZE, "send over 4 MiB: EMSGSIZE");
    CHECK(vessel_win_send((const uint8_t *)"\xff", 1) == -1 && errno == EILSEQ, "send bad UTF-8: EILSEQ");
    CHECK(vessel_win_send((const uint8_t *)"a\0b", 3) == -1 && errno == EINVAL, "send with NUL: EINVAL");
    free(big);

    int ready_before = ready_count;
    seen_count = 0;
    free(eval("location.reload()"));
    while (ready_count == ready_before || !saw("checks-done"))
        if (!step(&kind)) break;
    CHECK(ready_count == ready_before + 1, "ready again after a reload");

    /* the timeout, with whatever the page still had to say read first */
    while (vessel_win_next(buf, cap, &kind, 200) > 0 || kind != VESSEL_WIN_TIMEOUT) {}
    ULONGLONG since = GetTickCount64();
    CHECK(vessel_win_next(buf, cap, &kind, 0) == 0 && kind == VESSEL_WIN_TIMEOUT &&
              GetTickCount64() - since < 100, "timeout 0 returns at once with kind 0");
    since = GetTickCount64();
    kind = -1;
    CHECK(vessel_win_next(buf, cap, &kind, 250) == 0 && kind == VESSEL_WIN_TIMEOUT &&
              GetTickCount64() - since >= 230 && GetTickCount64() - since < 2000,
          "timeout 250 ms runs out with kind 0");

    test_approval();
    bool closed = false, closing = false;
    since = GetTickCount64();
    for (int i = 0; i < 50 && !closed; i++) {
        if (!step(&kind)) break;
        closing |= kind == VESSEL_WIN_CLOSING;
        closed = kind == VESSEL_WIN_CLOSED;
    }
    CHECK(closing, "closing the window gives CLOSING first");
    CHECK(closed && GetTickCount64() - since < 3000, "closing the window gives CLOSED");
    CHECK(vessel_win_next(buf, cap, &kind, -1) == -1 && errno == EBADF, "next after CLOSED: EBADF");
    CHECK(vessel_win_send((const uint8_t *)"x", 1) == -1 && errno == EBADF, "send after CLOSED: EBADF");
    vessel_win_close();
    CHECK(open_app(argv[1], argv[2], dev, false) == 0, "open again after close");
    ready_count = 0;
    while (!ready_count)
        if (!step(&kind)) break;
    CHECK(ready_count == 1, "second window loads");
    vessel_win_close();
    test_no_window();

    CHECK(most_processes > 1, "watchdog also watched the WebView2 processes");
    LOG("watchdog: %ld samples over up to %d processes: no visible window, foreground never ours", samples, most_processes);
    LOG("%d checks, %d failures", checks, failures);
    return failures != 0;
}
