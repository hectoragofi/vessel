/* Window tests with windows that are never shown. Built only with VESSEL_TEST_HIDDEN.
 * A watchdog kills this process and its WebView2 children if anything of theirs ever
 * becomes visible or takes the foreground.
 * hidden.exe <web_dir> <data_dir> <out_dir> [dev_url] */
#define COBJMACROS
#include <errno.h>
#include <stdbool.h>
#include <windows.h>
#include <dwmapi.h>

#include "../host/vessel_win.h"
#include "../host/win.h"
#include "common.h"

#ifndef VESSEL_TEST_HIDDEN
#error "build with -DVESSEL_TEST_HIDDEN"
#endif

static int failures, checks;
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
        bool stole = front && in_tree(pid), late = GetTickCount64() - start > 180000;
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

/* The dialog paints itself into our own bitmap (WM_PRINT): no screen capture. */
static void save_window(HWND w, const char *name) {
    RECT r;
    GetWindowRect(w, &r);
    int cx = r.right - r.left, cy = r.bottom - r.top;
    BITMAPINFO bi = {.bmiHeader = {sizeof(BITMAPINFOHEADER), cx, -cy, 1, 32, BI_RGB, 0, 0, 0, 0, 0}};
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(dc, bm);
    SendMessageW(w, WM_PRINT, (WPARAM)dc, PRF_CLIENT | PRF_NONCLIENT | PRF_CHILDREN | PRF_ERASEBKGND);
    GdiFlush();
    FILE *f = out_file(name);
    if (f) {
        DWORD size = (DWORD)(cx * cy * 4);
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
    int64_t n = vessel_win_next(buf, cap, kind);
    if (n < 0 && errno == ERANGE) {
        erange_count++;
        cap = (size_t)vessel_win_pending();
        buf = realloc(buf, cap);
        n = vessel_win_next(buf, cap, kind);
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
static struct { HWND hwnd; bool disabled_at_start, default_is_deny, visible; char text[60000]; } view;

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
    wchar_t *w = malloc(30000 * sizeof *w);
    GetDlgItemTextW(d, 102, w, 30000);
    view.text[0] = 0;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, view.text, sizeof view.text, NULL, NULL);
    free(w);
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
            int64_t n = vessel_win_next(one, sizeof one, &kind);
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
    CHECK(strstr(view.text, "Change 1 of 2: will be EDITED\r\nPath: todo.md\r\nOld:\r\n| buy milk\r\n| call Sam\r\nNew:\r\n| buy oat milk"), "edit is listed with old and new text");
    CHECK(strstr(view.text, "Change 2 of 2: will be CREATED\r\nPath: ideas/new.md\r\nNew:\r\n| # Ideas"), "create is listed");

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
    CHECK(strstr(view.text, "notes.delete<U+202E>txt.daer") != NULL, "bidi override shown as <U+202E>");
    CHECK(strstr(view.text, "<U+200B>") && strstr(view.text, "<U+001B>"), "zero width and escape shown");
    CHECK(strstr(view.text, "helpful-agent<U+000A>Caller:") != NULL, "caller cannot add a line");
    CHECK(strstr(view.text, "\r\n| Command: notes.read") != NULL, "fake heading is marked as agent text");
    CHECK(strstr(view.text, "Path: a<U+202E>gpj.exe") != NULL, "bidi override in a path is shown");
    CHECK(strstr(view.text, "| keep<U+200B> me\r\n| Change 2 of 2: nothing") != NULL, "file text cannot fake a change");
    CHECK(strstr(view.text, "LAST LINE delete everything") != NULL, "long content is complete");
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
    CHECK(GetWindowTextLengthW(GetDlgItem(view.hwnd, 102)) > (int)big, "and is all in the box");
    CHECK(cancel("large") == 0, "cancel it");
    free(large);

    CHECK(ask_id("m1") == 0 && ask_id("m2") == 0, "two waiting when the app window closes");
    PostMessageW(vwt_window(), WM_CLOSE, 0, 0);
    CHECK(answered("m1", false) && answered("m2", false), "closing the app window denies both");
}

/* After CLOSED and vessel_win_close: approvals work without an app window. */
static void test_no_window(void) {
    int32_t kind = 0;
    auto_deny = true;
    CHECK(ask_id("solo") == 0, "ask with no app window");
    int64_t n = vessel_win_next(buf, cap, &kind);
    if (n < 0 && errno == ERANGE) {
        buf = realloc(buf, cap = (size_t)vessel_win_pending());
        n = vessel_win_next(buf, cap, &kind);
    }
    CHECK(n > 0 && kind == VESSEL_WIN_ANSWER, "next delivers the answer without an app window");
    CHECK(vessel_win_next(buf, cap, &kind) == -1 && errno == EBADF, "then EBADF");
    auto_deny = false;
    CHECK(ask_id("dropped") == 0, "ask");
    HWND d = view.hwnd;
    vessel_win_close();
    CHECK(!IsWindow(d) && vessel_win_next(buf, cap, &kind) == -1 && errno == EBADF, "close drops it: no window, no answer");
    vwt_on_dialog = NULL;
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

    CHECK(vessel_win_next(buf, cap, &kind) == -1 && errno == EBADF, "next before open: EBADF");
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

    test_approval();
    bool closed = false;
    for (int i = 0; i < 50 && !closed; i++) {
        if (!step(&kind)) break;
        closed = kind == VESSEL_WIN_CLOSED;
    }
    CHECK(closed, "closing the window gives CLOSED");
    CHECK(vessel_win_next(buf, cap, &kind) == -1 && errno == EBADF, "next after CLOSED: EBADF");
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
