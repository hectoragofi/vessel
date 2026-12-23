/* The test's hands and watchdog. It works on hidden windows only, by posting messages to them:
 * it never touches the real mouse, keyboard or foreground.
 *
 *   helper watch <app.exe> [args]   runs a VESSEL_TEST_HIDDEN build and kills it and everything
 *                                   it started if anything becomes visible or takes the foreground
 *   helper watch-tree <name.exe> <program> [args]
 *                                   the same for a program that builds and starts the app, such as
 *                                   `vessel dev`, in a hidden console of its own. Any process called
 *                                   <name.exe> must be a hidden test build. When the program ends,
 *                                   prints "WATCH left=" and what of its processes is still running
 *   helper ctrlc <pid>              presses Ctrl+C in that process's console
 *   helper dialogs <pid>            the approval windows: hwnd|visible|enabled|sentence|note|action
 *   helper press <hwnd> approve|deny
 *   helper approve-kill <hwnd> <pid> <history folder> <delay ms>
 *                                   approves, and kills the app that long after it starts applying
 *   helper close <pid> / undo <pid> the app window's close button and its menu's Undo
 *   helper history-open <pid>       the menu's "Agent changes"
 *   helper history <pid>            that window: hwnd|visible|rows|diff rows|undo enabled|sentence|state|notice|parts shown
 *   helper key <hwnd> <id> up|down|space|escape    a key to one of its controls
 *   helper usage <pid>              processes, CPU time in ms, working set and private bytes of a tree
 */
#define COBJMACROS
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <dwmapi.h>
#include <commctrl.h>
#include <psapi.h>
#include <tlhelp32.h>

/* ---- watch ---- */

static HANDLE job;
static DWORD tree[512];
static int tree_count;

static void read_tree(void) {
    static union { JOBOBJECT_BASIC_PROCESS_ID_LIST list; char room[sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 512 * sizeof(ULONG_PTR)]; } u;
    tree_count = 0;
    if (QueryInformationJobObject(job, JobObjectBasicProcessIdList, &u, sizeof u, NULL))
        for (DWORD i = 0; i < u.list.NumberOfProcessIdsInList && i < 512; i++)
            tree[tree_count++] = (DWORD)u.list.ProcessIdList[i];
}

static bool in_tree(DWORD pid) {
    for (int i = 0; i < tree_count; i++)
        if (tree[i] == pid) return true;
    return false;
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

/* Only a build made with VESSEL_TEST_HIDDEN holds this name: anything else would open a real window. */
static bool is_hidden_build(const wchar_t *path) {
    FILE *f = _wfopen(path, L"rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *all = malloc((size_t)n);
    bool found = false;
    static const wchar_t mark[] = L"VESSEL_TEST_DEBUG_PORT";
    size_t m = sizeof mark - sizeof *mark;
    if (all && fread(all, 1, (size_t)n, f) == (size_t)n)
        for (long i = 0; !found && i + (long)m <= n; i++) found = !memcmp(all + i, mark, m);
    free(all);
    fclose(f);
    return found;
}

/* False if a process of the tree is the app and isn't a hidden test build. */
static bool only_hidden_builds(const wchar_t *name) {
    static DWORD seen[512];
    static int seen_count;
    for (int i = 0; i < tree_count; i++) {
        bool known = false;
        for (int j = 0; j < seen_count; j++) known = known || seen[j] == tree[i];
        if (known) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, tree[i]);
        if (!p) continue;
        wchar_t path[2048];
        DWORD n = 2048;
        bool ok = true;
        if (QueryFullProcessImageNameW(p, 0, path, &n)) {
            const wchar_t *leaf = wcsrchr(path, L'\\');
            ok = !leaf || _wcsicmp(leaf + 1, name) || is_hidden_build(path);
            if (seen_count < 512) seen[seen_count++] = tree[i];
        }
        CloseHandle(p);
        if (!ok) return false;
    }
    return true;
}

/* What is still running once the program has ended, after a moment to finish closing. */
static void report_left(void) {
    for (int i = 0; i < 500; i++) {
        read_tree();
        if (!tree_count) break;
        Sleep(20);
    }
    fprintf(stderr, "WATCH left=%d", tree_count);
    for (int i = 0; i < tree_count; i++) {
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, tree[i]);
        wchar_t path[2048];
        DWORD n = 2048;
        if (p && QueryFullProcessImageNameW(p, 0, path, &n)) fprintf(stderr, " %ls", path);
        if (p) CloseHandle(p);
    }
    fprintf(stderr, "\n");
}

static int watch(int argc, wchar_t **argv, const wchar_t *tree_app) {
    if (!tree_app && !is_hidden_build(argv[0])) {
        fprintf(stderr, "helper: %ls is not a hidden test build\n", argv[0]);
        return 98;
    }
    static wchar_t line[32000];
    size_t at = 0;
    for (int i = 0; i < argc; i++) at += (size_t)_snwprintf(line + at, 32000 - at, L"%ls\"%ls\"", i ? L" " : L"", argv[i]);
    job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW, .wShowWindow = SW_HIDE,
                       .hStdInput = GetStdHandle(STD_INPUT_HANDLE), .hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE),
                       .hStdError = GetStdHandle(STD_ERROR_HANDLE)};
    PROCESS_INFORMATION pi;
    DWORD flags = CREATE_SUSPENDED | (tree_app ? CREATE_NO_WINDOW : 0);
    if (!CreateProcessW(argv[0], line, NULL, NULL, TRUE, flags, NULL, NULL, &si, &pi)) return 97;
    if (!AssignProcessToJobObject(job, pi.hProcess)) {
        TerminateProcess(pi.hProcess, 9);
        return 96;
    }
    fprintf(stderr, "WATCH pid=%lu\n", pi.dwProcessId);
    fflush(stderr);
    ResumeThread(pi.hThread);
    ULONGLONG start = GetTickCount64();
    while (WaitForSingleObject(pi.hProcess, 5) == WAIT_TIMEOUT) {
        read_tree();
        HWND bad = NULL, front = GetForegroundWindow();
        DWORD pid = 0;
        EnumWindows(inspect, (LPARAM)&bad);
        if (front) GetWindowThreadProcessId(front, &pid);
        bool stole = front && in_tree(pid), late = GetTickCount64() - start > 600000;
        bool shown = tree_app && !only_hidden_builds(tree_app);
        if (bad || stole || late || shown) {
            fprintf(stderr, "WATCHDOG: %s\n", bad ? "visible window" : stole ? "took the foreground"
                    : shown ? "the app is not a hidden test build" : "timeout");
            fflush(stderr);
            TerminateJobObject(job, 9);
            return 99;
        }
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (tree_app) report_left();
    return (int)code; /* closing the job takes what is left */
}

/* ---- the app's and the approval windows ---- */

static DWORD want_pid;
static const wchar_t *want_class;
static HWND found[64];
static int found_count;

static BOOL CALLBACK match(HWND w, LPARAM unused) {
    (void)unused;
    wchar_t cls[64];
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == want_pid && GetClassNameW(w, cls, 64) && !wcscmp(cls, want_class) && found_count < 64) found[found_count++] = w;
    return TRUE;
}

static void find_windows(DWORD pid, const wchar_t *cls) {
    want_pid = pid;
    want_class = cls;
    found_count = 0;
    EnumWindows(match, 0);
}

static void print_text(HWND w, int id) {
    static wchar_t text[8192];
    static char utf8[32768];
    text[0] = 0;
    SendMessageW(GetDlgItem(w, id), WM_GETTEXT, 8192, (LPARAM)text);
    if (!WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof utf8, NULL, NULL)) utf8[0] = 0;
    for (char *p = utf8; *p; p++)
        if (*p == '\r' || *p == '\n' || *p == '|') *p = ' ';
    printf("|%s", utf8);
}

static void key(HWND w) {
    PostMessageW(w, WM_KEYDOWN, VK_SPACE, 1);
    PostMessageW(w, WM_KEYUP, VK_SPACE, (LPARAM)0xc0000001);
}

/* A deliberate answer: Approve only counts after 700 ms, and the first input arms it again. */
static int press(HWND dialog, bool approve) {
    HWND button = GetDlgItem(dialog, approve ? 101 : 100);
    if (!button) return 1;
    for (int i = 0; i < 4 && IsWindow(dialog); i++) {
        if (approve) Sleep(900);
        key(button);
        Sleep(200);
    }
    return IsWindow(dialog) ? 1 : 0;
}

static bool pending_file(const wchar_t *folder) {
    wchar_t pattern[1024];
    _snwprintf(pattern, 1024, L"%ls\\*.pending", folder);
    WIN32_FIND_DATAW data;
    HANDLE h = FindFirstFileW(pattern, &data);
    if (h == INVALID_HANDLE_VALUE) return false;
    FindClose(h);
    return true;
}

static int approve_kill(HWND dialog, DWORD pid, const wchar_t *history, int delay) {
    HANDLE app = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    HWND yes = GetDlgItem(dialog, 101);
    if (!app || !yes) return 1;
    Sleep(900);
    key(yes); /* arms it again */
    Sleep(900);
    key(yes);
    bool saw = false;
    ULONGLONG start = GetTickCount64();
    while (!(saw = pending_file(history)) && GetTickCount64() - start < 1500) {}
    Sleep((DWORD)delay);
    bool during = pending_file(history);
    TerminateProcess(app, 9);
    WaitForSingleObject(app, 5000);
    printf("%s\n", !saw ? "missed" : during && pending_file(history) ? "during" : "after");
    return 0;
}

/* ---- measuring ---- */

static int usage(DWORD root) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    static DWORD ids[1024], parents[1024];
    static wchar_t names[1024][64];
    int n = 0;
    PROCESSENTRY32W e = {.dwSize = sizeof e};
    for (BOOL more = Process32FirstW(snap, &e); more && n < 1024; more = Process32NextW(snap, &e), n++) {
        ids[n] = e.th32ProcessID;
        parents[n] = e.th32ParentProcessID;
        wcsncpy(names[n], e.szExeFile, 63);
    }
    static DWORD mine[512];
    int count = 1;
    mine[0] = root;
    for (int c = 0; c < count; c++)
        for (int i = 0; i < n && count < 512; i++)
            if (parents[i] == mine[c] && ids[i] != mine[c]) mine[count++] = ids[i];
    double cpu = 0, ws = 0, priv = 0, app_ws = 0, app_priv = 0, app_cpu = 0;
    for (int c = 0; c < count; c++) {
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, mine[c]);
        if (!p) continue;
        FILETIME a, b, kernel, user;
        double t = 0;
        if (GetProcessTimes(p, &a, &b, &kernel, &user))
            t = (double)(((ULONGLONG)kernel.dwHighDateTime << 32 | kernel.dwLowDateTime) +
                         ((ULONGLONG)user.dwHighDateTime << 32 | user.dwLowDateTime)) / 10000.0;
        PROCESS_MEMORY_COUNTERS_EX m = {.cb = sizeof m};
        GetProcessMemoryInfo(p, (PROCESS_MEMORY_COUNTERS *)&m, sizeof m);
        cpu += t;
        ws += (double)m.WorkingSetSize;
        priv += (double)m.PrivateUsage;
        if (c == 0) {
            app_cpu = t;
            app_ws = (double)m.WorkingSetSize;
            app_priv = (double)m.PrivateUsage;
        }
        CloseHandle(p);
    }
    printf("{\"processes\":%d,\"cpu_ms\":%.1f,\"working_mb\":%.1f,\"private_mb\":%.1f,"
           "\"app_cpu_ms\":%.1f,\"app_working_mb\":%.1f,\"app_private_mb\":%.1f}\n",
           count, cpu, ws / 1048576, priv / 1048576, app_cpu, app_ws / 1048576, app_priv / 1048576);
    return 0;
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 3) return 2;
    if (!wcscmp(argv[1], L"watch")) return watch(argc - 2, argv + 2, NULL);
    if (!wcscmp(argv[1], L"watch-tree") && argc > 3) return watch(argc - 3, argv + 3, argv[2]);
    DWORD number = (DWORD)wcstoul(argv[2], NULL, 10);
    HWND handle = (HWND)(uintptr_t)wcstoull(argv[2], NULL, 10);
    if (!wcscmp(argv[1], L"dialogs")) {
        find_windows(number, L"VesselApproval");
        for (int i = 0; i < found_count; i++) {
            printf("%llu|%d|%d", (unsigned long long)(uintptr_t)found[i], IsWindowVisible(found[i]) != 0,
                   IsWindowEnabled(GetDlgItem(found[i], 101)) != 0);
            print_text(found[i], 103);
            print_text(found[i], 104);
            print_text(found[i], 101);
            putchar('\n');
        }
        return 0;
    }
    if (!wcscmp(argv[1], L"history-open")) {
        find_windows(number, L"VesselWindow");
        return found_count == 1 && PostMessageW(found[0], WM_SYSCOMMAND, 0x20, 0) ? 0 : 1;
    }
    if (!wcscmp(argv[1], L"history")) {
        find_windows(number, L"VesselHistory");
        for (int i = 0; i < found_count; i++) {
            HWND w = found[i];
            printf("%llu|%d|%d|%d|%d", (unsigned long long)(uintptr_t)w, IsWindowVisible(w) != 0,
                   (int)SendMessageW(GetDlgItem(w, 200), LVM_GETITEMCOUNT, 0, 0),
                   (int)SendMessageW(GetDlgItem(w, 203), LVM_GETITEMCOUNT, 0, 0),
                   IsWindowEnabled(GetDlgItem(w, 204)) != 0);
            print_text(w, 201);
            print_text(w, 202);
            print_text(w, 206);
            putchar('|');
            for (int id = 200; id <= 211; id++)
                if (GetWindowLongW(GetDlgItem(w, id), GWL_STYLE) & WS_VISIBLE) printf("%d ", id);
            putchar('\n');
        }
        return 0;
    }
    if (!wcscmp(argv[1], L"key") && argc > 4) {
        HWND to = GetDlgItem(handle, (int)wcstol(argv[3], NULL, 10));
        WPARAM vk = !wcscmp(argv[4], L"up") ? VK_UP : !wcscmp(argv[4], L"down") ? VK_DOWN
                    : !wcscmp(argv[4], L"escape") ? VK_ESCAPE : VK_SPACE;
        if (!to) return 1;
        PostMessageW(to, WM_KEYDOWN, vk, 1);
        PostMessageW(to, WM_KEYUP, vk, (LPARAM)0xc0000001);
        return 0;
    }
    if (!wcscmp(argv[1], L"press") && argc > 3) return press(handle, !wcscmp(argv[3], L"approve"));
    if (!wcscmp(argv[1], L"approve-kill") && argc > 5)
        return approve_kill(handle, (DWORD)wcstoul(argv[3], NULL, 10), argv[4], (int)wcstol(argv[5], NULL, 10));
    if (!wcscmp(argv[1], L"close") || !wcscmp(argv[1], L"undo")) {
        find_windows(number, L"VesselWindow");
        if (found_count != 1) return 1;
        bool close = !wcscmp(argv[1], L"close");
        return PostMessageW(found[0], close ? WM_CLOSE : WM_SYSCOMMAND, close ? 0 : 0x10, 0) ? 0 : 1;
    }
    if (!wcscmp(argv[1], L"ctrlc")) {
        /* Only the processes of that console get it: this one ignores it. */
        FreeConsole();
        if (!AttachConsole(number)) return 1;
        SetConsoleCtrlHandler(NULL, TRUE);
        return GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0) ? 0 : 1;
    }
    if (!wcscmp(argv[1], L"usage")) return usage(number);
    return 2;
}
