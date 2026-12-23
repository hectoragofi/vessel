/* See draw.h. */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "draw.h"

void vd_palette_load(vd_palette *p, int theme) {
    HIGHCONTRASTW hc = {.cbSize = sizeof hc};
    bool contrast = theme == 3 || (!theme && SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) &&
                                   (hc.dwFlags & HCF_HIGHCONTRASTON));
    DWORD light = 1, size = sizeof light;
    if (!theme)
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size);
    bool dark = theme == 2 || (!theme && !light);
    if (contrast) {
        COLORREF bg = GetSysColor(COLOR_WINDOW), ink = GetSysColor(COLOR_WINDOWTEXT);
        COLORREF sel = GetSysColor(COLOR_HIGHLIGHT), on = GetSysColor(COLOR_HIGHLIGHTTEXT);
        *p = (vd_palette){.window = bg, .paper = bg, .raised = GetSysColor(COLOR_BTNFACE), .ink = ink,
                          .quiet = ink, .line = ink, .hover = bg, .accent = sel, .primary = GetSysColor(COLOR_BTNFACE),
                          .on_primary = GetSysColor(COLOR_BTNTEXT), .warn = ink, .warn_fill = bg, .add_fill = bg,
                          .add_sign = ink, .del_fill = bg, .del_sign = ink, .danger = sel, .on_danger = on,
                          .fold_fill = bg, .code_fill = bg, .dark = false, .contrast = true};
    } else if (dark) {
        *p = (vd_palette){.window = RGB(0x28, 0x28, 0x26), .paper = RGB(0x1e, 0x1e, 0x1d),
                          .raised = RGB(0x33, 0x33, 0x31), .ink = RGB(0xec, 0xec, 0xea),
                          .quiet = RGB(0xb0, 0xb0, 0xab), .line = RGB(0x45, 0x45, 0x41),
                          .hover = RGB(0x3d, 0x3d, 0x3a), .accent = RGB(0xf0, 0xbc, 0x4a),
                          .primary = RGB(0xe8, 0xad, 0x2c), .on_primary = RGB(0x2b, 0x1f, 0x02),
                          .warn = RGB(0xff, 0xa0, 0x7a), .warn_fill = RGB(0x3d, 0x2a, 0x20),
                          .add_fill = RGB(0x1f, 0x35, 0x24), .add_sign = RGB(0x86, 0xd6, 0x96),
                          .del_fill = RGB(0x44, 0x26, 0x22), .del_sign = RGB(0xff, 0x9d, 0x8c),
                          .danger = RGB(0xb8, 0x3a, 0x2c), .on_danger = RGB(0xff, 0xff, 0xff),
                          .fold_fill = RGB(0x27, 0x27, 0x25), .code_fill = RGB(0x5a, 0x47, 0x16),
                          .dark = true};
    } else {
        *p = (vd_palette){.window = RGB(0xf3, 0xf3, 0xf1), .paper = RGB(0xff, 0xff, 0xff),
                          .raised = RGB(0xff, 0xff, 0xff), .ink = RGB(0x1d, 0x1d, 0x1c),
                          .quiet = RGB(0x5d, 0x5d, 0x59), .line = RGB(0xde, 0xde, 0xd9),
                          .hover = RGB(0xe8, 0xe8, 0xe4), .accent = RGB(0x8a, 0x5a, 0x00),
                          .primary = RGB(0xf2, 0xbd, 0x3d), .on_primary = RGB(0x2b, 0x1f, 0x02),
                          .warn = RGB(0xa3, 0x36, 0x0f), .warn_fill = RGB(0xfd, 0xec, 0xe2),
                          .add_fill = RGB(0xe5, 0xf4, 0xe4), .add_sign = RGB(0x1a, 0x68, 0x29),
                          .del_fill = RGB(0xfc, 0xe8, 0xe4), .del_sign = RGB(0xa8, 0x25, 0x14),
                          .danger = RGB(0xb3, 0x26, 0x1e), .on_danger = RGB(0xff, 0xff, 0xff),
                          .fold_fill = RGB(0xf7, 0xf7, 0xf5), .code_fill = RGB(0xfb, 0xe6, 0xa6)};
    }
}

/* The first of the two families that Windows really has. */
static HFONT font(UINT dpi, int px, int weight, const wchar_t *first, const wchar_t *then) {
    LOGFONTW lf = {.lfHeight = -VD(px, dpi), .lfWeight = weight, .lfCharSet = DEFAULT_CHARSET,
                   .lfQuality = CLEARTYPE_QUALITY};
    wcscpy(lf.lfFaceName, first);
    HFONT f = CreateFontIndirectW(&lf);
    wchar_t got[LF_FACESIZE] = L"";
    HDC dc = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(dc, f);
    GetTextFaceW(dc, LF_FACESIZE, got);
    SelectObject(dc, old);
    DeleteDC(dc);
    if (_wcsicmp(got, first)) {
        DeleteObject(f);
        wcscpy(lf.lfFaceName, then);
        f = CreateFontIndirectW(&lf);
    }
    return f;
}

void vd_fonts_load(vd_fonts *f, UINT dpi) {
    vd_fonts_free(f);
    f->dpi = dpi;
    f->title = font(dpi, 22, FW_SEMIBOLD, L"Segoe UI Variable Display", L"Segoe UI");
    f->heading = font(dpi, 17, FW_SEMIBOLD, L"Segoe UI Variable Display", L"Segoe UI");
    f->body = font(dpi, 14, FW_NORMAL, L"Segoe UI Variable Text", L"Segoe UI");
    f->strong = font(dpi, 14, FW_SEMIBOLD, L"Segoe UI Variable Text", L"Segoe UI");
    f->note = font(dpi, 12, FW_NORMAL, L"Segoe UI Variable Text", L"Segoe UI");
    f->note_strong = font(dpi, 12, FW_SEMIBOLD, L"Segoe UI Variable Text", L"Segoe UI");
    f->mono = font(dpi, 13, FW_NORMAL, L"Cascadia Mono", L"Consolas");
    f->mono_strong = font(dpi, 13, FW_SEMIBOLD, L"Cascadia Mono", L"Consolas");
    HDC dc = CreateCompatibleDC(NULL);
    HGDIOBJ old = SelectObject(dc, f->mono);
    SIZE s;
    GetTextExtentPoint32W(dc, L"0000000000", 10, &s);
    SelectObject(dc, old);
    DeleteDC(dc);
    f->cell = (s.cx + 9) / 10;
    f->row = VD(22, dpi);
    f->gutter = VD(88, dpi);
}

void vd_fonts_free(vd_fonts *f) {
    HFONT *all[] = {&f->title, &f->heading, &f->body, &f->strong, &f->note, &f->note_strong, &f->mono, &f->mono_strong};
    for (size_t i = 0; i < sizeof all / sizeof *all; i++)
        if (*all[i]) DeleteObject(*all[i]), *all[i] = NULL;
}

void vd_fill(HDC dc, const RECT *r, COLORREF colour) {
    SetBkColor(dc, colour);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, r, L"", 0, NULL);
}

static COLORREF mix(COLORREF a, COLORREF b, double t) {
    return RGB((int)(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * t + 0.5),
               (int)(GetGValue(a) + (GetGValue(b) - GetGValue(a)) * t + 0.5),
               (int)(GetBValue(a) + (GetBValue(b) - GetBValue(a)) * t + 0.5));
}

/* How much of the pixel whose centre is d outside a circle of radius r it covers. */
static double cover(double d, double r) {
    double c = r - d + 0.5;
    return c < 0 ? 0 : c > 1 ? 1 : c;
}

void vd_box(HDC dc, const RECT *r, int radius, COLORREF behind, COLORREF fill, COLORREF border, int edge) {
    RECT a = *r;
    COLORREF outer = edge ? border : fill;
    RECT wide = {a.left + radius, a.top, a.right - radius, a.bottom};
    RECT tall = {a.left, a.top + radius, a.right, a.bottom - radius};
    vd_fill(dc, &wide, outer);
    vd_fill(dc, &tall, outer);
    if (edge) {
        RECT in_wide = {a.left + radius, a.top + edge, a.right - radius, a.bottom - edge};
        RECT in_tall = {a.left + edge, a.top + radius, a.right - edge, a.bottom - radius};
        vd_fill(dc, &in_wide, fill);
        vd_fill(dc, &in_tall, fill);
    }
    for (int y = 0; y < radius; y++)
        for (int x = 0; x < radius; x++) {
            double dx = radius - x - 0.5, dy = radius - y - 0.5, d = sqrt(dx * dx + dy * dy);
            if (cover(d, radius) <= 0) continue; /* leave what is there, such as a focus ring */
            COLORREF c = mix(behind, outer, cover(d, radius));
            if (edge) c = mix(c, fill, cover(d, radius - edge));
            SetPixelV(dc, a.left + x, a.top + y, c);
            SetPixelV(dc, a.right - 1 - x, a.top + y, c);
            SetPixelV(dc, a.left + x, a.bottom - 1 - y, c);
            SetPixelV(dc, a.right - 1 - x, a.bottom - 1 - y, c);
        }
}

static int wide_of(const char *s, size_t len, wchar_t *out, int cap) {
    return len ? MultiByteToWideChar(CP_UTF8, 0, s, (int)len, out, cap) : 0;
}

void vd_text(HDC dc, const RECT *r, const char *utf8, HFONT f, COLORREF colour, UINT format) {
    wchar_t w[512];
    int n = wide_of(utf8, strlen(utf8), w, 512);
    RECT box = *r;
    HGDIOBJ old = SelectObject(dc, f);
    SetTextColor(dc, colour);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, w, n, &box, format | DT_NOPREFIX);
    SelectObject(dc, old);
}

void vd_button(HDC dc, const vd_palette *p, const vd_fonts *f, const RECT *r, const wchar_t *label,
               vd_button_kind kind, COLORREF behind, bool disabled, bool pressed, bool ring) {
    UINT dpi = f->dpi;
    vd_fill(dc, r, behind);
    RECT box = *r;
    int gap = VD(3, dpi); /* room for the focus ring */
    InflateRect(&box, -gap, -gap);
    COLORREF fill = p->raised, ink = p->ink, border = p->line;
    int edge = VD(1, dpi);
    if (kind == VD_PRIMARY) fill = border = p->primary, ink = p->on_primary;
    if (kind == VD_DANGER) fill = border = p->danger, ink = p->on_danger;
    if (kind == VD_LINK) fill = border = behind, ink = p->accent;
    if (p->contrast) {
        fill = p->raised;
        ink = p->on_primary;
        border = p->ink;
    }
    if (pressed && !p->contrast) fill = border = mix(fill, p->dark ? RGB(255, 255, 255) : RGB(0, 0, 0), 0.08);
    if (disabled) {
        /* plainly not ready: hollow and faint */
        fill = behind;
        border = p->contrast ? GetSysColor(COLOR_GRAYTEXT) : p->line;
        ink = p->contrast ? GetSysColor(COLOR_GRAYTEXT) : mix(behind, p->quiet, 0.7);
    }
    if (ring) {
        RECT around = *r;
        vd_box(dc, &around, VD(10, dpi), behind, behind, p->accent, VD(2, dpi));
    }
    if (kind != VD_LINK || pressed) vd_box(dc, &box, VD(7, dpi), behind, fill, border, edge);
    if (kind == VD_PREVIOUS || kind == VD_NEXT) {
        int cx = (box.left + box.right) / 2, cy = (box.top + box.bottom) / 2, s = VD(4, dpi);
        int dir = kind == VD_NEXT ? 1 : -1;
        HPEN pen = CreatePen(PS_SOLID, VD(3, dpi) / 2 > 1 ? VD(3, dpi) / 2 : 1, ink);
        HGDIOBJ old = SelectObject(dc, pen);
        MoveToEx(dc, cx - dir * s / 2, cy - s, NULL);
        LineTo(dc, cx + dir * s / 2, cy);
        LineTo(dc, cx - dir * s / 2 - dir, cy + s + 1);
        SelectObject(dc, old);
        DeleteObject(pen);
        return;
    }
    HGDIOBJ old = SelectObject(dc, kind == VD_LINK ? f->note_strong : f->strong);
    SetTextColor(dc, ink);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, label, -1, &box,
              (kind == VD_LINK ? DT_LEFT : DT_CENTER) | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, old);
}

static COLORREF code_colour(const vd_palette *p) {
    return p->contrast ? p->ink : p->dark ? RGB(0xf6, 0xe7, 0xbd) : RGB(0x4a, 0x3a, 0x08);
}

void vd_marked(HDC dc, const vd_palette *p, const vd_fonts *f, const RECT *r, const char *s, HFONT base,
               COLORREF colour, int line, int lines) {
    static wchar_t w[2048];
    HGDIOBJ old = SelectObject(dc, base);
    SetBkMode(dc, TRANSPARENT);
    int room = r->right - r->left, x = r->left, row = 0;
    SIZE dots = {0};
    GetTextExtentPoint32W(dc, L"\x2026", 1, &dots);
    size_t n = strlen(s), at = 0;
    bool done = false;
    while (at < n && !done) {
        /* one word with the space after it, or one code */
        bool code = s[at] == VM_CODE_ON;
        size_t from = at + code, to = from;
        if (code) {
            while (to < n && s[to] != VM_CODE_OFF) to++;
            at = to < n ? to + 1 : n;
        } else {
            while (to < n && s[to] != ' ' && s[to] != VM_CODE_ON) to++;
            if (to < n && s[to] == ' ') to++;
            at = to;
        }
        int k = wide_of(s + from, to - from, w, 2048);
        for (int i = 0; i < k && !done;) {
            SIZE size;
            GetTextExtentPoint32W(dc, w + i, k - i, &size);
            int take = k - i;
            bool last = row + 1 >= lines;
            /* the last line keeps room for the ellipsis while more follows */
            int space = r->right - x - (last && at < n ? dots.cx : 0);
            if (size.cx > space) {
                if (!last && x > r->left && (size.cx <= room || code)) {
                    x = r->left, row++;
                    continue;
                }
                GetTextExtentExPointW(dc, w + i, k - i, space > 0 ? space : 0, &take, NULL, &size);
                if (take > 0 && IS_HIGH_SURROGATE(w[i + take - 1])) take--;
                if (!take && x == r->left && !last) take = IS_HIGH_SURROGATE(w[i]) ? 2 : 1;
                GetTextExtentPoint32W(dc, w + i, take, &size);
                if (last) done = true;
            }
            int y = r->top + row * line;
            TEXTMETRICW tm;
            GetTextMetricsW(dc, &tm);
            if (take && code) {
                RECT chip = {x, y + 1, x + size.cx, y + line - 1};
                if (p->contrast) FrameRect(dc, &chip, GetSysColorBrush(COLOR_WINDOWTEXT));
                else vd_fill(dc, &chip, p->code_fill);
                SetBkMode(dc, TRANSPARENT);
            }
            SetTextColor(dc, code ? code_colour(p) : colour);
            ExtTextOutW(dc, x, y + (line - tm.tmHeight) / 2, 0, NULL, w + i, (UINT)take, NULL);
            x += size.cx;
            i += take;
            if (done) {
                SetTextColor(dc, colour);
                ExtTextOutW(dc, x, y + (line - tm.tmHeight) / 2, 0, NULL, L"\x2026", 1, NULL);
            } else if (i < k) x = r->left, row++;
        }
    }
    SelectObject(dc, old);
}

/* ---- rows ---- */

#define MAX_RUNS 1024 /* more than the parts of the widest row */

typedef struct { int at, len; bool code; } run;

/* One row of the caller's text. It is never cut: if fallback fonts make it wider than its
 * room, the letters are narrowed. Path parts are drawn one by one, so that right-to-left
 * names can't reorder them. */
static void content(HDC dc, const vd_palette *p, const vd_fonts *f, const RECT *r, const char *s, size_t len,
                    HFONT base, COLORREF colour, bool path, COLORREF code_ink, COLORREF code_fill) {
    static wchar_t w[4096];
    run runs[MAX_RUNS];
    int n = 0, used = 0;
    bool code = false;
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        bool end = i == len;
        bool mark = !end && (s[i] == VM_CODE_ON || s[i] == VM_CODE_OFF);
        bool slash = !end && path && !code && (s[i] == '/' || s[i] == '\\');
        if (!end && !mark && !slash) continue;
        size_t stop = slash ? i + 1 : i;
        if (stop > start && n < MAX_RUNS && used < 4096) {
            int k = wide_of(s + start, stop - start, w + used, 4096 - used);
            runs[n++] = (run){used, k, code};
            used += k;
        }
        start = i + 1;
        if (mark) code = s[i] == VM_CODE_ON;
    }
    HGDIOBJ old = SelectObject(dc, base);
    int total = 0;
    SIZE size;
    for (int i = 0; i < n; i++) {
        GetTextExtentPoint32W(dc, w + runs[i].at, runs[i].len, &size);
        total += size.cx;
    }
    HFONT narrow = NULL;
    int room = r->right - r->left;
    if (total > room && total > 0) {
        LOGFONTW lf;
        TEXTMETRICW tm;
        GetObjectW(base, sizeof lf, &lf);
        GetTextMetricsW(dc, &tm);
        lf.lfWidth = tm.tmAveCharWidth * room / total;
        if (lf.lfWidth < 1) lf.lfWidth = 1;
        narrow = CreateFontIndirectW(&lf);
        SelectObject(dc, narrow);
    }
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    int x = r->left, y = r->top + (r->bottom - r->top - tm.tmHeight) / 2;
    SetBkMode(dc, TRANSPARENT);
    for (int i = 0; i < n; i++) {
        GetTextExtentPoint32W(dc, w + runs[i].at, runs[i].len, &size);
        if (runs[i].code) {
            RECT chip = {x, r->top + VD(2, f->dpi), x + size.cx, r->bottom - VD(2, f->dpi)};
            if (p->contrast) FrameRect(dc, &chip, GetSysColorBrush(COLOR_WINDOWTEXT));
            else vd_fill(dc, &chip, code_fill);
        }
        SetTextColor(dc, runs[i].code ? code_ink : colour);
        SetBkMode(dc, TRANSPARENT);
        ExtTextOutW(dc, x, y, ETO_CLIPPED, r, w + runs[i].at, (UINT)runs[i].len, NULL);
        x += size.cx;
    }
    SelectObject(dc, old);
    if (narrow) DeleteObject(narrow);
}

void vd_row(HDC dc, const vd_palette *p, const vd_fonts *f, const RECT *r, const vm_row *row, bool focused) {
    UINT dpi = f->dpi;
    int pad = VD(14, dpi);
    COLORREF bg = p->paper, ink = p->ink;
    bool head_danger = row->type == VM_HEAD && row->destructive;
    if (row->type == VM_ADD) bg = p->add_fill;
    if (row->type == VM_DEL) bg = p->del_fill;
    if (row->type == VM_FOLD) bg = p->fold_fill;
    if (row->type == VM_HEAD) bg = head_danger ? p->danger : p->window;
    if (head_danger) ink = p->on_danger;
    vd_fill(dc, r, bg);
    RECT text = {r->left + f->gutter, r->top, r->right - pad, r->bottom};
    COLORREF code_ink = code_colour(p);

    switch (row->type) {
    case VM_GAP:
        break;
    case VM_HEAD: {
        if (row->first && row->key) {
            RECT chip = {r->left + pad, r->top + VD(2, dpi), r->left + f->gutter - VD(12, dpi), r->bottom - VD(2, dpi)};
            COLORREF fill = head_danger ? p->on_danger : p->paper;
            COLORREF on = head_danger ? p->danger : p->ink;
            if (p->contrast) fill = p->paper, on = p->ink;
            vd_box(dc, &chip, VD(5, dpi), bg, fill, p->line, head_danger || p->contrast ? 0 : VD(1, dpi));
            vd_text(dc, &chip, row->key, f->note_strong, on, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        if (p->contrast && head_danger) ink = p->on_danger;
        content(dc, p, f, &text, row->text, row->len, f->mono, ink, true, code_ink, p->code_fill);
        break;
    }
    case VM_SAME:
    case VM_ADD:
    case VM_DEL: {
        bool add = row->type == VM_ADD, del = row->type == VM_DEL;
        COLORREF sign = add ? p->add_sign : del ? p->del_sign : p->quiet;
        RECT number = {r->left, r->top, r->left + f->gutter - VD(30, dpi), r->bottom};
        RECT mark = {r->left + f->gutter - VD(24, dpi), r->top, r->left + f->gutter - VD(6, dpi), r->bottom};
        if (row->first) {
            char digits[16];
            snprintf(digits, sizeof digits, "%u", (unsigned)row->number);
            vd_text(dc, &number, digits, f->note, add || del ? sign : p->quiet, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
        /* the sign stands on every wrapped row, outside the caller's column */
        if (add || del)
            vd_text(dc, &mark, add ? "+" : "\xe2\x88\x92", f->mono_strong, sign, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        content(dc, p, f, &text, row->text, row->len, f->mono, ink, false, code_ink, p->code_fill);
        /* spaces at the end of a changed line would otherwise be invisible */
        size_t spaces = 0;
        while (spaces < row->len && row->text[row->len - 1 - spaces] == ' ') spaces++;
        if ((add || del) && spaces && spaces <= row->len) {
            wchar_t w[1024];
            int n = wide_of(row->text, row->len - spaces < 1000 ? row->len - spaces : 1000, w, 1024);
            HGDIOBJ old = SelectObject(dc, f->mono);
            SIZE before;
            GetTextExtentPoint32W(dc, w, n, &before);
            SelectObject(dc, old);
            RECT end = {text.left + before.cx, r->top + VD(5, dpi), text.left + before.cx + (int)spaces * f->cell,
                        r->bottom - VD(5, dpi)};
            if (end.right > text.right) end.right = text.right;
            vd_fill(dc, &end, mix(bg, sign, 0.35));
        }
        break;
    }
    case VM_FOLD: {
        char words[64];
        snprintf(words, sizeof words, "\xe2\x8b\xaf  Show %u unchanged lines", (unsigned)row->number);
        vd_text(dc, &text, words, f->note_strong, p->accent, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        break;
    }
    case VM_NOTE: {
        char words[128];
        snprintf(words, sizeof words, "%.*s", (int)row->len, row->text);
        vd_text(dc, &text, words, f->note, p->quiet, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        break;
    }
    case VM_LABEL: {
        RECT top = {r->left + pad, r->top, r->right - pad, r->top + VD(1, dpi)};
        if (row->first) vd_fill(dc, &top, p->line);
        RECT all = {r->left + pad, r->top + VD(2, dpi), r->right - pad, r->bottom};
        char words[128];
        snprintf(words, sizeof words, "%.*s", (int)row->len, row->text);
        vd_text(dc, &all, words, f->note_strong, p->quiet, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        break;
    }
    case VM_ARG: {
        if (row->first && row->key) {
            RECT key = {r->left + pad, r->top, r->left + f->gutter - VD(6, dpi), r->bottom};
            vd_text(dc, &key, row->key, f->note, p->quiet, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
        content(dc, p, f, &text, row->text, row->len, f->mono, p->quiet, false, code_ink, p->code_fill);
        break;
    }
    }
    if (focused) {
        RECT in = *r;
        HBRUSH brush = CreateSolidBrush(p->accent);
        for (int i = 0; i < VD(2, dpi); i++) {
            FrameRect(dc, &in, brush);
            InflateRect(&in, -1, -1);
        }
        DeleteObject(brush);
    }
}
