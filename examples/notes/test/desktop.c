/* The desktop check's eyes and hands: real windows, the real mouse and keyboard, the whole screen.
 * It runs on a GitHub-hosted runner only and refuses to do anything anywhere else.
 *
 *   desktop info | list | focus
 *   desktop open <program> [arguments]     starts it the way Explorer does, prints its pid
 *   desktop console <pid>                  "console" if that process has one
 *   desktop shot <file.png>                the whole screen
 *   desktop frames <class> <folder> <ms>   watches a window appear; one line of brightness per frame
 *   desktop controls <hwnd>                its child controls
 *   desktop click <x> <y> [right] / drag <x1> <y1> <x2> <y2>
 *   desktop text <words> / key <name> [ctrl] [shift]
 *   desktop early <control id> <ms>        clicks a control of the approval window the moment it shows
 *   desktop uia <hwnd>                     what a screen reader is told, as a tree
 *   desktop menu <words>                   the centre of an item of the open menu
 *   desktop caption <hwnd>                 centres of the title bar and of the close button
 *   desktop grip <hwnd>                    where its bottom right corner is dragged by
 *   desktop tidy                           minimises the windows that are already there
 *   desktop theme light|dark / contrast on|off / scale <steps>
 */
#define COBJMACROS
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <uiautomation.h>
#include <wincodec.h>

/* Nothing here may ever run on a person's computer: it takes over the mouse and keyboard. */
static bool is(const wchar_t *name, const wchar_t *value) {
    wchar_t got[256];
    DWORD n = GetEnvironmentVariableW(name, got, 256);
    return n && n < 256 && (!value || !wcscmp(got, value));
}

static void only_on_a_hosted_runner(void) {
    if (is(L"GITHUB_ACTIONS", L"true") && is(L"CI", L"true") && is(L"RUNNER_ENVIRONMENT", L"github-hosted") &&
        is(L"GITHUB_RUN_ID", NULL) && is(L"RUNNER_TEMP", NULL) && is(L"RUNNER_NAME", NULL))
        return;
    fprintf(stderr, "desktop: this drives the real mouse and keyboard, and runs only on a GitHub-hosted runner\n");
    exit(3);
}

static void say(const wchar_t *w) {
    static char utf8[65536];
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, utf8, sizeof utf8, NULL, NULL)) utf8[0] = 0;
    for (char *p = utf8; *p; p++)
        if (*p == '\r' || *p == '\n' || *p == '\t') *p = ' ';
    fputs(utf8, stdout);
}

/* ---- windows ---- */

static void print_window(HWND w) {
    wchar_t cls[128] = L"", title[512] = L"";
    DWORD pid = 0;
    RECT r = {0};
    int cloaked = 0;
    GetWindowThreadProcessId(w, &pid);
    GetClassNameW(w, cls, 128);
    GetWindowTextW(w, title, 512);
    if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r))) GetWindowRect(w, &r);
    DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    printf("%llu\t%lu\t", (unsigned long long)(uintptr_t)w, pid);
    say(cls);
    printf("\t");
    say(title);
    printf("\t%ld\t%ld\t%ld\t%ld\t%u\t%d\t%d\t%d\t%d\n", r.left, r.top, r.right, r.bottom, GetDpiForWindow(w),
           w == GetForegroundWindow(), (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0, cloaked != 0,
           IsIconic(w) != 0);
}

static BOOL CALLBACK each_window(HWND w, LPARAM unused) {
    (void)unused;
    if (IsWindowVisible(w)) print_window(w); /* in Z order, the top first */
    return TRUE;
}

static BOOL CALLBACK minimise(HWND w, LPARAM unused) {
    (void)unused;
    wchar_t cls[128] = L"";
    GetClassNameW(w, cls, 128);
    if (IsWindowVisible(w) && wcscmp(cls, L"Progman") && wcscmp(cls, L"Shell_TrayWnd") && wcscmp(cls, L"WorkerW"))
        ShowWindow(w, SW_MINIMIZE);
    return TRUE;
}

static HWND visible_of_class(const wchar_t *cls) {
    for (HWND w = NULL; (w = FindWindowExW(NULL, w, cls, NULL));)
        if (IsWindowVisible(w)) return w;
    return NULL;
}

static BOOL CALLBACK each_control(HWND w, LPARAM parent) {
    if (GetParent(w) != (HWND)parent) return TRUE;
    wchar_t cls[128] = L"", text[2048] = L"";
    RECT r;
    GetClassNameW(w, cls, 128);
    SendMessageW(w, WM_GETTEXT, 2048, (LPARAM)text);
    GetWindowRect(w, &r);
    printf("%d\t", GetDlgCtrlID(w));
    say(cls);
    printf("\t%d\t%d\t%ld\t%ld\t%ld\t%ld\t", IsWindowVisible(w) != 0, IsWindowEnabled(w) != 0, r.left, r.top,
           r.right, r.bottom);
    say(text);
    printf("\n");
    return TRUE;
}

/* ---- input ---- */

static void mouse(int x, int y, DWORD flags) {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    INPUT in = {.type = INPUT_MOUSE};
    in.mi.dx = (LONG)(((x - vx) * 65535LL + (vw - 1) / 2) / (vw - 1));
    in.mi.dy = (LONG)(((y - vy) * 65535LL + (vh - 1) / 2) / (vh - 1));
    in.mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_MOVE | flags;
    SendInput(1, &in, sizeof in);
}

static void click(int x, int y, bool right) {
    mouse(x, y, 0);
    Sleep(60);
    mouse(x, y, right ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN);
    Sleep(40);
    mouse(x, y, right ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP);
}

static void drag(int x1, int y1, int x2, int y2) {
    mouse(x1, y1, 0);
    Sleep(100);
    mouse(x1, y1, MOUSEEVENTF_LEFTDOWN);
    Sleep(100);
    for (int i = 1; i <= 20; i++) {
        mouse(x1 + (x2 - x1) * i / 20, y1 + (y2 - y1) * i / 20, 0);
        Sleep(20);
    }
    Sleep(100);
    mouse(x2, y2, MOUSEEVENTF_LEFTUP);
}

static void press(WORD vk, DWORD flags) {
    INPUT in = {.type = INPUT_KEYBOARD};
    in.ki.wVk = vk;
    in.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    bool extended = vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT || vk == VK_HOME || vk == VK_END;
    in.ki.dwFlags = flags | (extended ? KEYEVENTF_EXTENDEDKEY : 0);
    SendInput(1, &in, sizeof in);
}

static void words(const wchar_t *w) {
    for (; *w; w++) {
        if (*w == L'\n') {
            press(VK_RETURN, 0);
            press(VK_RETURN, KEYEVENTF_KEYUP);
        } else {
            INPUT in[2] = {{.type = INPUT_KEYBOARD}, {.type = INPUT_KEYBOARD}};
            in[0].ki.wScan = in[1].ki.wScan = *w;
            in[0].ki.dwFlags = KEYEVENTF_UNICODE;
            in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
            SendInput(2, in, sizeof *in);
        }
        Sleep(12);
    }
}

static WORD key_named(const wchar_t *name) {
    static const struct { const wchar_t *name; WORD vk; } keys[] = {
        {L"tab", VK_TAB}, {L"space", VK_SPACE}, {L"enter", VK_RETURN}, {L"escape", VK_ESCAPE},
        {L"up", VK_UP}, {L"down", VK_DOWN}, {L"end", VK_END}, {L"home", VK_HOME}, {L"backspace", VK_BACK},
    };
    for (size_t i = 0; i < sizeof keys / sizeof *keys; i++)
        if (!wcscmp(name, keys[i].name)) return keys[i].vk;
    return name[1] ? 0 : (WORD)towupper(name[0]);
}

/* ---- the screen ---- */

typedef struct { int x, y, w, h; unsigned char *bgra; } picture;

static picture grab(int x, int y, int w, int h) {
    picture p = {x, y, w, h, NULL};
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof info.bmiHeader, .biWidth = w, .biHeight = -h, .biPlanes = 1,
                                     .biBitCount = 32, .biCompression = BI_RGB}};
    HDC screen = GetDC(NULL), dc = CreateCompatibleDC(screen);
    void *bits = NULL;
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    if (bitmap) {
        HGDIOBJ old = SelectObject(dc, bitmap);
        if (BitBlt(dc, 0, 0, w, h, screen, x, y, SRCCOPY | CAPTUREBLT) && (p.bgra = malloc((size_t)w * h * 4)))
            memcpy(p.bgra, bits, (size_t)w * h * 4);
        SelectObject(dc, old);
        DeleteObject(bitmap);
    }
    DeleteDC(dc);
    ReleaseDC(NULL, screen);
    return p;
}

static picture grab_screen(void) {
    return grab(GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));
}

static bool save(const picture *p, const wchar_t *path) {
    if (!p->bgra) return false;
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    size_t stride = ((size_t)p->w * 3 + 3) & ~(size_t)3;
    unsigned char *rows = malloc(stride * p->h);
    if (!rows) return false;
    for (int y = 0; y < p->h; y++)
        for (int x = 0; x < p->w; x++) memcpy(rows + y * stride + x * 3, p->bgra + ((size_t)y * p->w + x) * 4, 3);
    bool ok = SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                         (void **)&factory)) &&
              SUCCEEDED(IWICImagingFactory_CreateStream(factory, &stream)) &&
              SUCCEEDED(IWICStream_InitializeFromFilename(stream, path, GENERIC_WRITE)) &&
              SUCCEEDED(IWICImagingFactory_CreateEncoder(factory, &GUID_ContainerFormatPng, NULL, &encoder)) &&
              SUCCEEDED(IWICBitmapEncoder_Initialize(encoder, (IStream *)stream, WICBitmapEncoderNoCache)) &&
              SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(encoder, &frame, NULL)) &&
              SUCCEEDED(IWICBitmapFrameEncode_Initialize(frame, NULL)) &&
              SUCCEEDED(IWICBitmapFrameEncode_SetSize(frame, p->w, p->h)) &&
              SUCCEEDED(IWICBitmapFrameEncode_SetPixelFormat(frame, &format)) &&
              SUCCEEDED(IWICBitmapFrameEncode_WritePixels(frame, p->h, (UINT)stride, (UINT)(stride * p->h), rows)) &&
              SUCCEEDED(IWICBitmapFrameEncode_Commit(frame)) && SUCCEEDED(IWICBitmapEncoder_Commit(encoder));
    if (frame) IWICBitmapFrameEncode_Release(frame);
    if (encoder) IWICBitmapEncoder_Release(encoder);
    if (stream) IWICStream_Release(stream);
    if (factory) IWICImagingFactory_Release(factory);
    free(rows);
    return ok;
}

/* How much of the inside of a window is nearly white, in percent: what a flash looks like. */
static void frames(const wchar_t *cls, const wchar_t *folder, int ms) {
    ULONGLONG start = GetTickCount64(), shown = 0;
    int n = 0, saved = 0;
    while (GetTickCount64() - start < 20000 && (!shown || GetTickCount64() - shown < (ULONGLONG)ms)) {
        HWND w = visible_of_class(cls);
        if (!w) {
            Sleep(2);
            continue;
        }
        if (!shown) shown = GetTickCount64();
        RECT r;
        POINT at = {0, 0};
        GetClientRect(w, &r);
        ClientToScreen(w, &at);
        if (r.right < 20 || r.bottom < 20) continue;
        picture p = grab(at.x, at.y, r.right, r.bottom);
        if (!p.bgra) continue;
        size_t white = 0, all = 0;
        for (int y = 4; y < p.h - 4; y += 4)
            for (int x = 4; x < p.w - 4; x += 4, all++) {
                const unsigned char *c = p.bgra + ((size_t)y * p.w + x) * 4;
                white += c[0] > 240 && c[1] > 240 && c[2] > 240;
            }
        free(p.bgra);
        int percent = all ? (int)(white * 100 / all) : 0;
        bool keep = saved < 12 && (n % 8 == 0 || (percent > 50 && saved < 8));
        printf("%llu\t%d\n", GetTickCount64() - shown, percent);
        if (keep) {
            picture screen = grab_screen();
            wchar_t path[1024];
            _snwprintf(path, 1024, L"%ls\\frame-%03d-%llums-white%d.png", folder, n, GetTickCount64() - shown, percent);
            saved += save(&screen, path);
            free(screen.bgra);
        }
        n++;
        Sleep(15);
    }
}

/* ---- what a screen reader is told ---- */

static IUIAutomation *automation(void) {
    static IUIAutomation *uia;
    if (!uia && FAILED(CoCreateInstance(&CLSID_CUIAutomation8, NULL, CLSCTX_INPROC_SERVER, &IID_IUIAutomation,
                                        (void **)&uia)))
        exit(4);
    return uia;
}

static void value_of(IUIAutomationElement *e) {
    IUIAutomationValuePattern *value = NULL;
    BSTR text = NULL;
    if (SUCCEEDED(IUIAutomationElement_GetCurrentPatternAs(e, UIA_ValuePatternId, &IID_IUIAutomationValuePattern,
                                                           (void **)&value)) && value) {
        IUIAutomationValuePattern_get_CurrentValue(value, &text);
        if (text) say(text);
        SysFreeString(text);
        IUIAutomationValuePattern_Release(value);
    }
}

static void element(IUIAutomationElement *e, int depth) {
    CONTROLTYPEID type = 0;
    BSTR name = NULL, kind = NULL;
    RECT r = {0};
    BOOL enabled = 0, offscreen = 0, focus = 0;
    IUIAutomationElement_get_CurrentControlType(e, &type);
    IUIAutomationElement_get_CurrentLocalizedControlType(e, &kind);
    IUIAutomationElement_get_CurrentName(e, &name);
    IUIAutomationElement_get_CurrentBoundingRectangle(e, &r);
    IUIAutomationElement_get_CurrentIsEnabled(e, &enabled);
    IUIAutomationElement_get_CurrentIsOffscreen(e, &offscreen);
    IUIAutomationElement_get_CurrentHasKeyboardFocus(e, &focus);
    printf("%d\t", depth);
    if (kind) say(kind);
    printf("\t");
    if (name) say(name);
    printf("\t%ld\t%ld\t%ld\t%ld\t%d\t%d\t%d\t", r.left, r.top, r.right, r.bottom, enabled, offscreen, focus);
    value_of(e);
    printf("\n");
    SysFreeString(name);
    SysFreeString(kind);
}

static void walk(IUIAutomationTreeWalker *walker, IUIAutomationElement *e, int depth, int *left) {
    if (depth > 30 || --*left < 0) return;
    element(e, depth);
    IUIAutomationElement *child = NULL, *next = NULL;
    IUIAutomationTreeWalker_GetFirstChildElement(walker, e, &child);
    while (child) {
        walk(walker, child, depth + 1, left);
        next = NULL;
        IUIAutomationTreeWalker_GetNextSiblingElement(walker, child, &next);
        IUIAutomationElement_Release(child);
        child = next;
    }
}

static int uia(HWND w) {
    IUIAutomationElement *root = NULL;
    IUIAutomationTreeWalker *walker = NULL;
    if (FAILED(IUIAutomation_ElementFromHandle(automation(), w, &root)) || !root) return 1;
    IUIAutomation_get_ControlViewWalker(automation(), &walker);
    int left = 600;
    if (walker) walk(walker, root, 0, &left);
    return walker ? 0 : 1;
}

/* ---- menus and title bars ---- */

static int menu(const wchar_t *wanted) {
    HWND w = visible_of_class(L"#32768");
    HMENU m = w ? (HMENU)SendMessageW(w, 0x01E1 /* MN_GETHMENU */, 0, 0) : NULL;
    for (int i = 0; m && i < GetMenuItemCount(m); i++) {
        wchar_t text[256] = L"";
        RECT r;
        GetMenuStringW(m, i, text, 256, MF_BYPOSITION);
        if (wcsstr(text, wanted) && GetMenuItemRect(NULL, m, i, &r)) {
            printf("%ld\t%ld\n", (r.left + r.right) / 2, (r.top + r.bottom) / 2);
            return 0;
        }
    }
    return 1;
}

static int caption(HWND w) {
    TITLEBARINFOEX bar = {.cbSize = sizeof bar};
    SendMessageW(w, WM_GETTITLEBARINFOEX, 0, (LPARAM)&bar);
    RECT t = bar.rcTitleBar, close = bar.rgrect[5];
    printf("%ld\t%ld\t%ld\t%ld\n", t.left + (t.right - t.left) / 3, (t.top + t.bottom) / 2,
           (close.left + close.right) / 2, (close.top + close.bottom) / 2);
    return 0;
}

/* ---- starting programs ---- */

static int open_like_explorer(const wchar_t *program, int argc, wchar_t **argv) {
    static wchar_t line[16000], folder[2048];
    size_t at = 0;
    line[0] = 0;
    for (int i = 0; i < argc; i++) at += (size_t)_snwprintf(line + at, 16000 - at, L"%ls\"%ls\"", i ? L" " : L"", argv[i]);
    wcsncpy(folder, program, 2047);
    wchar_t *cut = wcsrchr(folder, L'\\');
    if (cut) *cut = 0;
    /* whoever typed last may hand the foreground on, as Explorer does after a double-click */
    press(VK_SHIFT, 0);
    press(VK_SHIFT, KEYEVENTF_KEYUP);
    AllowSetForegroundWindow(ASFW_ANY);
    SHELLEXECUTEINFOW run = {.cbSize = sizeof run, .fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC,
                             .lpVerb = L"open", .lpFile = program, .lpParameters = line, .lpDirectory = folder,
                             .nShow = SW_SHOWNORMAL};
    if (!ShellExecuteExW(&run) || !run.hProcess) return 1;
    AllowSetForegroundWindow(GetProcessId(run.hProcess));
    printf("%lu\n", GetProcessId(run.hProcess));
    fflush(stdout);
    return 0;
}

/* ---- settings ---- */

static void theme(bool dark) {
    DWORD light = !dark;
    const wchar_t *key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    RegSetKeyValueW(HKEY_CURRENT_USER, key, L"AppsUseLightTheme", REG_DWORD, &light, sizeof light);
    RegSetKeyValueW(HKEY_CURRENT_USER, key, L"SystemUsesLightTheme", REG_DWORD, &light, sizeof light);
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"ImmersiveColorSet", SMTO_ABORTIFHUNG, 2000, NULL);
}

static int contrast(bool on) {
    static wchar_t scheme[] = L"High Contrast Black";
    HIGHCONTRASTW hc = {.cbSize = sizeof hc, .dwFlags = on ? HCF_HIGHCONTRASTON : 0, .lpszDefaultScheme = scheme};
    return SystemParametersInfoW(SPI_SETHIGHCONTRAST, sizeof hc, &hc, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) ? 0 : 1;
}

int wmain(int argc, wchar_t **argv) {
    only_on_a_hosted_runner();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED))) return 4;
    if (argc < 2) return 2;
    const wchar_t *what = argv[1];
    HWND w = argc > 2 ? (HWND)(uintptr_t)wcstoull(argv[2], NULL, 10) : NULL;
    int n[4] = {0};
    for (int i = 0; i < 4 && i + 2 < argc; i++) n[i] = (int)wcstol(argv[i + 2], NULL, 10);

    if (!wcscmp(what, L"info")) {
        DWORD session = 0;
        ProcessIdToSessionId(GetCurrentProcessId(), &session);
        RECT work;
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        printf("session=%lu screen=%dx%d work=%ld,%ld,%ld,%ld dpi=%u shell=%d\n", session,
               GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), work.left, work.top, work.right,
               work.bottom, GetDpiForSystem(), GetShellWindow() != NULL);
    } else if (!wcscmp(what, L"list")) {
        EnumWindows(each_window, 0);
    } else if (!wcscmp(what, L"focus")) {
        HWND front = GetForegroundWindow();
        GUITHREADINFO gui = {.cbSize = sizeof gui};
        GetGUIThreadInfo(GetWindowThreadProcessId(front, NULL), &gui);
        printf("%llu\t%d\n", (unsigned long long)(uintptr_t)front,
               gui.hwndFocus && gui.hwndFocus != front ? GetDlgCtrlID(gui.hwndFocus) : 0);
    } else if (!wcscmp(what, L"tidy")) {
        EnumWindows(minimise, 0);
    } else if (!wcscmp(what, L"open") && argc > 2) {
        return open_like_explorer(argv[2], argc - 3, argv + 3);
    } else if (!wcscmp(what, L"console") && argc > 2) {
        FreeConsole();
        bool has = AttachConsole((DWORD)n[0]) != 0;
        if (has) FreeConsole();
        /* stdout is a pipe, so it survives the change of console */
        printf("%s\n", has ? "console" : "none");
    } else if (!wcscmp(what, L"shot") && argc > 2) {
        picture p = grab_screen();
        return save(&p, argv[2]) ? 0 : 1;
    } else if (!wcscmp(what, L"frames") && argc > 4) {
        frames(argv[2], argv[3], n[2]);
    } else if (!wcscmp(what, L"controls") && w) {
        EnumChildWindows(w, each_control, (LPARAM)w);
    } else if (!wcscmp(what, L"click") && argc > 3) {
        click(n[0], n[1], argc > 4);
    } else if (!wcscmp(what, L"drag") && argc > 5) {
        drag(n[0], n[1], n[2], n[3]);
    } else if (!wcscmp(what, L"text") && argc > 2) {
        words(argv[2]);
    } else if (!wcscmp(what, L"key") && argc > 2) {
        WORD vk = key_named(argv[2]), held[3];
        int count = 0;
        for (int i = 3; i < argc && count < 3; i++)
            held[count++] = !wcscmp(argv[i], L"ctrl") ? VK_CONTROL : !wcscmp(argv[i], L"shift") ? VK_SHIFT : VK_MENU;
        if (!vk) return 2;
        for (int i = 0; i < count; i++) press(held[i], 0);
        press(vk, 0);
        Sleep(30);
        press(vk, KEYEVENTF_KEYUP);
        for (int i = count; i-- > 0;) press(held[i], KEYEVENTF_KEYUP);
    } else if (!wcscmp(what, L"early") && argc > 3) {
        ULONGLONG start = GetTickCount64(), seen;
        HWND dialog = NULL;
        while (!(dialog = visible_of_class(L"VesselApproval")) && GetTickCount64() - start < (ULONGLONG)n[1]) Sleep(1);
        if (!dialog) return 1;
        seen = GetTickCount64();
        RECT r = {0};
        GetWindowRect(GetDlgItem(dialog, n[0]), &r);
        click((r.left + r.right) / 2, (r.top + r.bottom) / 2, false);
        ULONGLONG clicked = GetTickCount64() - seen;
        Sleep(150);
        printf("%llu\t%llu\t%d\n", (unsigned long long)(uintptr_t)dialog, clicked, IsWindow(dialog) != 0);
    } else if (!wcscmp(what, L"uia") && w) {
        return uia(w);
    } else if (!wcscmp(what, L"menu") && argc > 2) {
        return menu(argv[2]);
    } else if (!wcscmp(what, L"caption") && w) {
        return caption(w);
    } else if (!wcscmp(what, L"grip") && w) {
        RECT r;
        if (!GetWindowRect(w, &r)) return 1;
        printf("%ld\t%ld\n", r.right - 3, r.bottom - 3);
    } else if (!wcscmp(what, L"theme") && argc > 2) {
        theme(!wcscmp(argv[2], L"dark"));
    } else if (!wcscmp(what, L"contrast") && argc > 2) {
        return contrast(!wcscmp(argv[2], L"on"));
    } else if (!wcscmp(what, L"scale") && argc > 2) {
        /* what the Settings page's slider does; steps are counted from the recommended size */
        return SystemParametersInfoW(0x009F, (UINT)n[0], NULL, SPIF_UPDATEINIFILE) ? 0 : 1;
    } else {
        return 2;
    }
    return 0;
}
