/* The window test program for Windows Sandbox. It refuses to run anywhere else.
 * demo.exe <web_dir> <data_dir> <log_file> [--devtools] [--dev-url URL] */
#include <errno.h>
#include <stdbool.h>
#include <windows.h>

#include "../host/vessel_win.h"
#include "common.h"

static FILE *logfile;
#define LOG(...) do { fprintf(logfile, __VA_ARGS__); fputc('\n', logfile); fflush(logfile); } while (0)

static void send_text(const char *s) {
    if (vessel_win_send((const uint8_t *)s, strlen(s))) LOG("send failed errno=%d", errno);
}

/* Real input inside the sandbox, as fast as a stray key press would be. */
static void key(WORD vk) {
    INPUT in[2] = {{.type = INPUT_KEYBOARD}, {.type = INPUT_KEYBOARD}};
    in[0].ki.wVk = in[1].ki.wVk = vk;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof *in);
}

static void click(HWND w) {
    RECT r;
    GetWindowRect(w, &r);
    SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    INPUT in[2] = {{.type = INPUT_MOUSE}, {.type = INPUT_MOUSE}};
    in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(2, in, sizeof *in);
}

static HWND wait_dialog(void) {
    for (int i = 0; i < 500; i++, Sleep(10)) {
        HWND d = FindWindowW(L"VesselApproval", NULL);
        if (d && IsWindowVisible(d)) return d;
    }
    return NULL;
}

/* Clicks Approve, then presses keys, all before 700 ms; then clicks Approve later. */
static DWORD WINAPI early_driver(void *unused) {
    (void)unused;
    HWND d = wait_dialog();
    if (!d) return 1;
    Sleep(100);
    LOG("early: dialog is foreground: %d", GetForegroundWindow() == d);
    click(GetDlgItem(d, 101));
    Sleep(50);
    key('Y');
    key('A');
    key(VK_TAB);
    key(VK_SPACE);
    key(VK_TAB);
    Sleep(150);
    LOG("early: dialog still open after early input: %d", IsWindow(d));
    Sleep(1200);
    click(GetDlgItem(d, 101));
    return 0;
}

static DWORD WINAPI early_enter_driver(void *unused) {
    (void)unused;
    HWND d = wait_dialog();
    if (!d) return 1;
    Sleep(100);
    key(VK_RETURN);
    return 0;
}

static void ask(const char *request) {
    if (vessel_win_ask((const uint8_t *)request, strlen(request))) LOG("ask failed errno=%d", errno);
}

int wmain(int argc, wchar_t **argv) {
    wchar_t user[64];
    DWORD n = 64;
    if (!GetUserNameW(user, &n) || wcscmp(user, L"WDAGUtilityAccount")) {
        puts("demo.exe only runs inside Windows Sandbox");
        return 3;
    }
    if (argc < 4) return 2;
    bool devtools = false;
    const wchar_t *dev = NULL;
    for (int i = 4; i < argc; i++) {
        if (!wcscmp(argv[i], L"--devtools")) devtools = true;
        else if (!wcscmp(argv[i], L"--dev-url") && i + 1 < argc) dev = argv[++i];
    }
    logfile = _wfopen(argv[3], L"w");
    if (!logfile) return 2;
    if (open_app(argv[1], argv[2], dev, devtools)) {
        LOG("open failed errno=%d", errno);
        return 1;
    }
    LOG("open ok, devtools=%d", devtools);

    size_t cap = 8; /* small on purpose, to use ERANGE and pending */
    uint8_t *buf = malloc(cap);
    for (;;) {
        int32_t kind;
        int64_t got = vessel_win_next(buf, cap, &kind, -1);
        if (got < 0 && errno == ERANGE) {
            cap = (size_t)vessel_win_pending();
            buf = realloc(buf, cap);
            continue;
        }
        if (got < 0) { LOG("next failed errno=%d", errno); break; }
        if (kind == VESSEL_WIN_READY) { LOG("event ready"); continue; }
        if (kind == VESSEL_WIN_ANSWER) {
            LOG("answer %.*s", (int)got, (char *)buf);
            char reply[300];
            snprintf(reply, sizeof reply, "answer %.*s", (int)got, (char *)buf);
            send_text(reply);
            if (strstr(reply, "early-input-then-click"))
                CloseHandle(CreateThread(NULL, 0, early_enter_driver, NULL, 0, NULL));
            continue;
        }
        if (kind == VESSEL_WIN_CLOSED) {
            LOG("event closed");
            got = vessel_win_next(buf, cap, &kind, -1);
            LOG("next after closed => %d errno=%d", (int)got, errno);
            break;
        }
        LOG("message %lld bytes: %.*s", (long long)got, (int)(got > 120 ? 120 : got), (char *)buf);
        char *text = malloc((size_t)got + 6);
        memcpy(text, "echo:", 5);
        memcpy(text + 5, buf, (size_t)got);
        text[got + 5] = 0;
        if (got < 1000) send_text(text);
        /* each request gets its own id, so the buttons work again and again */
        static int asked;
        char id[32];
        snprintf(id, sizeof id, "ask-%d", ++asked);
        if (!strcmp(text + 5, "approve:plain")) ask(plain_request(id));
        else if (!strcmp(text + 5, "approve:hostile")) {
            char *h = hostile_request();
            ask(h);
            free(h);
        } else if (!strcmp(text + 5, "approve:early")) {
            /* the first is clicked and typed at too early, then approved; then Enter on the next */
            CloseHandle(CreateThread(NULL, 0, early_driver, NULL, 0, NULL));
            ask(plain_request("early-input-then-click"));
            ask(plain_request("early-enter"));
        }
        free(text);
    }
    free(buf);
    vessel_win_close();
    LOG("closed");
    return 0;
}
