/* See model.h. Everything is linear in the size of the request, except the diff, which has a
 * fixed budget: past it, a file is shown as all old lines removed and all new lines added. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "model.h"

#define CONTEXT 3           /* unchanged lines kept on each side of a change */
#define MIN_FOLD 4          /* fewer hidden lines than this are not worth a fold */
#define MAX_EDITS 1500      /* diff budget: differing lines */
#define MAX_WORK 30000000u  /* diff budget: line comparisons, over the whole request */
#define NAME_CELLS 40       /* longest caller name in the sentence */

typedef struct {
    uint32_t off, len; /* in the arena */
    uint32_t number, cells;
    uint32_t fold;     /* 1 + index of the fold that hides it, or 0 */
    uint8_t type, destructive;
    const char *key;
} line;

typedef struct { uint32_t line, off, len; } row;
typedef struct { uint32_t first, count; bool open; } fold;

typedef struct {
    char *p;
    size_t n, cap, size; /* n and cap are in items of size bytes */
} vec;

struct vm {
    vec text, lines, rows, folds, files; /* files: uint32_t line index of each header */
    uint32_t *file_rows;
    char sentence[400], note[300], action[100];
    unsigned cols;
    bool preview, destructive, failed;
};

static void *push(vm *m, vec *v, size_t add) {
    if (m->failed) return NULL;
    if (v->n + add > v->cap) {
        size_t cap = (v->n + add) * 2 + 64;
        char *p = cap < UINT32_MAX ? realloc(v->p, cap * v->size) : NULL;
        if (!p) { m->failed = true; return NULL; }
        v->p = p;
        v->cap = cap;
    }
    void *at = v->p + v->n * v->size;
    v->n += add;
    return at;
}

#define LINES(m) ((line *)(m)->lines.p)
#define ROWS(m) ((row *)(m)->rows.p)
#define FOLDS(m) ((fold *)(m)->folds.p)
#define TEXT(m) ((m)->text.p)

/* ---- cleaning ---- */

/* Input is valid UTF-8 (the parser checked it). */
static size_t next_char(const char *s, size_t n, uint32_t *cp) {
    const unsigned char *p = (const unsigned char *)s;
    size_t len = p[0] < 0x80 ? 1 : p[0] < 0xe0 ? 2 : p[0] < 0xf0 ? 3 : 4;
    if (len > n) len = 1;
    uint32_t v = len == 1 ? p[0] : p[0] & (0x7fu >> len);
    for (size_t i = 1; i < len; i++) v = v << 6 | (p[i] & 0x3f);
    *cp = v;
    return len;
}

static bool in(uint32_t cp, const uint32_t (*r)[2], size_t n) {
    for (size_t i = 0; i < n; i++)
        if (cp >= r[i][0] && cp <= r[i][1]) return true;
    return false;
}

static bool combining(uint32_t cp) {
    static const uint32_t r[][2] = {{0x300, 0x36f}, {0x483, 0x489}, {0x591, 0x5c7}, {0x610, 0x61a},
        {0x64b, 0x65f}, {0x6d6, 0x6ed}, {0x900, 0x903}, {0x93a, 0x94f}, {0xe31, 0xe31}, {0xe34, 0xe3a},
        {0xe47, 0xe4e}, {0x1ab0, 0x1aff}, {0x1dc0, 0x1dff}, {0x20d0, 0x20ff}, {0xfe20, 0xfe2f}};
    return cp >= 0x300 && in(cp, r, sizeof r / sizeof *r);
}

/* Character cells in a monospace layout. Generous: the painter narrows what still doesn't fit. */
static unsigned cells_of(uint32_t cp) {
    static const uint32_t wide[][2] = {{0x1100, 0x115f}, {0x2e80, 0xa4cf}, {0xac00, 0xd7a3},
        {0xf900, 0xfaff}, {0xfe30, 0xfe6f}, {0xff00, 0xff60}, {0xffe0, 0xffe6}, {0x2600, 0x27bf},
        {0x1f000, 0x1faff}, {0x20000, 0x3fffd}};
    if (cp < 0x300) return 1;
    if (combining(cp)) return 0;
    if (cp == 0xfdfd) return 12;
    return in(cp, wide, sizeof wide / sizeof *wide) ? 2 : 1;
}

/* Appends s with hidden characters as codes; returns the cells it takes. */
static uint32_t clean(vm *m, const char *s, size_t n) {
    uint32_t cells = 0;
    unsigned marks = 0;
    for (size_t i = 0; i < n;) {
        size_t plain = i;
        while (i < n && s[i] >= 0x20 && s[i] < 0x7f) i++;
        if (i > plain) {
            char *to = push(m, &m->text, i - plain);
            if (!to) return cells;
            memcpy(to, s + plain, i - plain);
            cells += (uint32_t)(i - plain);
            marks = 0;
            continue;
        }
        uint32_t cp;
        size_t k = next_char(s + i, n - i, &cp);
        marks = combining(cp) ? marks + 1 : 0;
        /* a tall stack of marks would be clipped, so past a few they are spelled out */
        if (vt_is_hidden(cp) || marks > 4) {
            char code[16];
            int len = snprintf(code, sizeof code, "%c<U+%04X>%c", VM_CODE_ON, (unsigned)cp, VM_CODE_OFF);
            char *to = push(m, &m->text, (size_t)len);
            if (!to) return cells;
            memcpy(to, code, (size_t)len);
            cells += (uint32_t)len - 2;
        } else {
            char *to = push(m, &m->text, k);
            if (!to) return cells;
            memcpy(to, s + i, k);
            cells += cells_of(cp);
        }
        i += k;
    }
    return cells;
}

/* ---- lines ---- */

static line *add_line(vm *m, vm_type type, const char *key, const char *s, size_t n, uint32_t number) {
    uint32_t off = (uint32_t)m->text.n;
    uint32_t cells = clean(m, s, n);
    line *l = push(m, &m->lines, 1);
    if (l) *l = (line){off, (uint32_t)(m->text.n - off), number, cells, 0, (uint8_t)type, 0, key};
    return l;
}

static void say(vm *m, vm_type type, const char *s) { add_line(m, type, NULL, s, strlen(s), 0); }

/* A field of several lines: the name stands beside the first. */
static void argument(vm *m, const char *key, const char *s) {
    size_t n = strlen(s);
    if (!n) return;
    for (size_t at = 0; at <= n;) {
        const char *end = memchr(s + at, '\n', n - at);
        size_t len = end ? (size_t)(end - s) - at : n - at;
        size_t shown = len && end && s[at + len - 1] == '\r' ? len - 1 : len;
        add_line(m, VM_ARG, at ? NULL : key, s + at, shown, 0);
        if (!end) break;
        at += len + 1;
        if (at == n) break;
    }
}

/* ---- diff ---- */

typedef struct { const char *s; uint32_t len, hash; } piece;

typedef struct {
    piece *p;
    size_t n;
    bool ends, crlf, lf; /* ends with a newline; has CRLF endings; has bare LF endings */
} side;

static bool split(side *out, const char *s) {
    size_t n = strlen(s), count = 0;
    for (const char *p = s; (p = memchr(p, '\n', n - (size_t)(p - s))) != NULL; p++) {
        count++;
        if (p > s && p[-1] == '\r') out->crlf = true;
        else out->lf = true;
    }
    out->ends = n && s[n - 1] == '\n';
    out->n = count + (n && !out->ends);
    out->p = malloc((out->n ? out->n : 1) * sizeof *out->p);
    if (!out->p) return false;
    size_t at = 0;
    for (size_t i = 0; i < out->n; i++) {
        const char *end = memchr(s + at, '\n', n - at);
        size_t len = end ? (size_t)(end - s) - at : n - at;
        out->p[i] = (piece){s + at, (uint32_t)len, 0};
        at += len + 1;
    }
    return true;
}

static void hash_side(side *s, bool drop_cr) {
    for (size_t i = 0; i < s->n; i++) {
        piece *p = &s->p[i];
        if (drop_cr && p->len && p->s[p->len - 1] == '\r') p->len--;
        uint32_t h = 2166136261u;
        for (uint32_t k = 0; k < p->len; k++) h = (h ^ (unsigned char)p->s[k]) * 16777619u;
        p->hash = h;
    }
}

static bool same(const piece *a, const piece *b) {
    return a->hash == b->hash && a->len == b->len && !memcmp(a->s, b->s, a->len);
}

/* Myers. Writes '=', '-' and '+' backwards into ops ending at *end, or returns false if the
 * budget runs out. n and m are the sizes of the part that differs. */
static bool myers(const piece *a, size_t n, const piece *b, size_t m, char **end, uint32_t *work) {
    long max = (long)(n + m < MAX_EDITS ? n + m : MAX_EDITS), found = -1;
    int *v = calloc((size_t)(2 * max + 3), sizeof *v);
    int *trace = NULL;
    size_t cap = 0;
    if (!v) return false;
    int *V = v + max + 1;
    for (long d = 0; d <= max && found < 0; d++) {
        for (long k = -d; k <= d; k += 2) {
            long x = k == -d || (k != d && V[k - 1] < V[k + 1]) ? V[k + 1] : V[k - 1] + 1, y = x - k;
            while (x < (long)n && y < (long)m && *work && same(&a[x], &b[y])) {
                /* long lines cost more to compare, and are charged for it */
                uint32_t cost = 1 + a[x].len / 64;
                *work -= cost < *work ? cost : *work;
                x++, y++;
            }
            V[k] = (int)x;
            if (x >= (long)n && y >= (long)m) { found = d; break; }
            if (*work) --*work;
        }
        if (!*work) break;
        size_t need = (size_t)(d + 1) * (size_t)(d + 1);
        if (need > cap) {
            cap = need * 2;
            int *grown = realloc(trace, cap * sizeof *trace);
            if (!grown) break;
            trace = grown;
        }
        memcpy(trace + (size_t)d * (size_t)d, V - d, (size_t)(2 * d + 1) * sizeof *trace);
    }
    if (found >= 0) {
        long x = (long)n, y = (long)m;
        char *o = *end;
        for (long d = found; d > 0; d--) {
            const int *P = trace + (size_t)(d - 1) * (size_t)(d - 1) + (d - 1);
            long k = x - y;
            bool down = k == -d || (k != d && P[k - 1] < P[k + 1]);
            long px = P[down ? k + 1 : k - 1], start = down ? px : px + 1;
            while (x > start) *--o = '=', x--, y--;
            if (down) *--o = '+', y--;
            else *--o = '-', x--;
        }
        while (x > 0) *--o = '=', x--;
        *end = o;
    }
    free(v);
    free(trace);
    return found >= 0;
}

/* The operations that turn a into b, removals before additions in each changed stretch. */
static char *diff(const side *a, const side *b, size_t *count, uint32_t *work) {
    size_t n = a->n, m = b->n, head = 0, tail = 0;
    while (head < n && head < m && same(&a->p[head], &b->p[head])) head++;
    while (tail < n - head && tail < m - head && same(&a->p[n - 1 - tail], &b->p[m - 1 - tail])) tail++;
    size_t an = n - head - tail, bn = m - head - tail, room = n + m + 1;
    char *ops = malloc(room);
    if (!ops) return NULL;
    char *end = ops + room - tail, *o = end;
    memset(end, '=', tail);
    if (!an || !bn || !myers(a->p + head, an, b->p + head, bn, &o, work)) {
        o = end - an - bn;
        memset(o, '-', an);
        memset(o + an, '+', bn);
    }
    o -= head;
    memset(o, '=', head);
    size_t total = (size_t)(ops + room - o);
    memmove(ops, o, total);
    for (size_t i = 0; i < total;) {
        size_t j = i, minus = 0;
        while (j < total && ops[j] != '=') minus += ops[j++] == '-';
        memset(ops + i, '-', minus);
        memset(ops + i + minus, '+', j - i - minus);
        i = j + 1;
    }
    *count = total;
    return ops;
}

static void body(vm *m, const char *before, const char *after, uint32_t *work) {
    side a = {0}, b = {0};
    char *ops = NULL;
    size_t count = 0;
    if (!split(&a, before) || !split(&b, after)) goto fail;
    /* CRLF is an ordinary line end if every side that has lines uses it throughout */
    bool a_any = a.crlf || a.lf, b_any = b.crlf || b.lf;
    bool drop = (a.crlf || b.crlf) && !(a_any && (!a.crlf || a.lf)) && !(b_any && (!b.crlf || b.lf));
    hash_side(&a, drop);
    hash_side(&b, drop);
    if (!(ops = diff(&a, &b, &count, work))) goto fail;

    if (a_any && b_any && (a.crlf != b.crlf || a.lf != b.lf)) say(m, VM_NOTE, "Line endings change.");
    if (*before && *after && a.ends != b.ends)
        say(m, VM_NOTE, b.ends ? "A newline is added at the end of the file."
                               : "The newline at the end of the file is removed.");

    size_t x = 0, y = 0;
    for (size_t i = 0; i < count;) {
        if (ops[i] != '=') {
            const piece *p = ops[i] == '-' ? &a.p[x] : &b.p[y];
            if (ops[i] == '-') add_line(m, VM_DEL, NULL, p->s, p->len, (uint32_t)++x);
            else add_line(m, VM_ADD, NULL, p->s, p->len, (uint32_t)++y);
            i++;
            continue;
        }
        size_t run = 0;
        while (i + run < count && ops[i + run] == '=') run++;
        size_t lead = i ? CONTEXT : 0, trail = i + run < count ? CONTEXT : 0;
        size_t hidden = run >= lead + trail + MIN_FOLD ? run - lead - trail : 0;
        uint32_t group = 0;
        for (size_t k = 0; k < run; k++, x++, y++) {
            bool inside = hidden && k >= lead && k < lead + hidden;
            if (inside && !group) {
                fold *f = push(m, &m->folds, 1);
                if (!f) goto done;
                *f = (fold){(uint32_t)m->lines.n, (uint32_t)hidden, false};
                group = (uint32_t)m->folds.n;
            }
            line *l = add_line(m, VM_SAME, NULL, b.p[y].s, b.p[y].len, (uint32_t)y + 1);
            if (l && inside) l->fold = group;
        }
        i += run;
    }
    goto done;
fail:
    m->failed = true;
done:
    free(ops);
    free(a.p);
    free(b.p);
}

/* ---- the whole request ---- */

enum { DELETE, CHANGE, CREATE, RENAME, CATEGORIES };

static void append(char *out, size_t cap, const char *fmt, ...) {
    size_t n = strlen(out);
    va_list args;
    va_start(args, fmt);
    if (n < cap) vsnprintf(out + n, cap - n, fmt, args);
    va_end(args);
}

static void header(vm *m, const char *key, const char *path, bool destructive) {
    uint32_t *at = push(m, &m->files, 1);
    if (at) *at = (uint32_t)m->lines.n;
    line *l = add_line(m, VM_HEAD, key, path, strlen(path), 0);
    if (l) l->destructive = destructive;
}

static bool sections(vm *m, const vm_input *in, size_t counts[CATEGORIES]) {
    static const struct { const char *kind, *key; int category; } kinds[] = {
        {"create", "New", CREATE},          {"edit", "Edit", CHANGE},
        {"delete", "Delete", DELETE},       {"rename", "Rename", RENAME},
        {"rename_from", "From", RENAME},    {"rename_to", "To", RENAME},
    };
    uint32_t work = MAX_WORK;
    for (size_t i = 0; i < in->count; i++) {
        const vt_change *c = &in->changes[i];
        size_t k = 0;
        while (k < sizeof kinds / sizeof *kinds && strcmp(c->kind, kinds[k].kind)) k++;
        if (k == sizeof kinds / sizeof *kinds) return false;
        if (i || m->lines.n) say(m, VM_GAP, "");
        const vt_change *to = i + 1 < in->count ? &in->changes[i + 1] : NULL;
        counts[kinds[k].category]++;
        if (!strcmp(c->kind, "rename_from") && to && !strcmp(to->kind, "rename_to") && !*c->after && !*to->before) {
            /* one move: both paths, then what changes in the text on the way */
            header(m, "Rename", c->path, false);
            add_line(m, VM_HEAD, "to", to->path, strlen(to->path), 0);
            if (!*c->before && !*to->after) say(m, VM_NOTE, "The file is empty.");
            else body(m, c->before, to->after, &work);
            i++;
            continue;
        }
        header(m, kinds[k].key, c->path, kinds[k].category == DELETE);
        if (!*c->before && !*c->after) say(m, VM_NOTE, "The file is empty.");
        else {
            if (kinds[k].category == CHANGE && !*c->after) say(m, VM_NOTE, "The file will be empty.");
            if (!strcmp(c->before, c->after)) say(m, VM_NOTE, "The text stays the same.");
            body(m, c->before, c->after, &work);
        }
    }
    return true;
}

static bool note_like(const char *path) {
    size_t n = strlen(path);
    return n > 3 && path[n - 3] == '.' && (path[n - 2] | 32) == 'm' && (path[n - 1] | 32) == 'd';
}

/* The caller's name as it stands in the sentence: cleaned, short, and quoted if it is anything
 * but a plain word, so it can't read as part of Vessel's sentence. */
static void name_of(const char *caller, char *out, size_t cap) {
    bool plain = *caller != 0;
    for (const char *p = caller; *p; p++)
        plain &= (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
                 strchr("-_.", *p) != NULL;
    size_t n = strlen(caller), used = 0;
    unsigned cells = 0;
    out[0] = 0;
    if (!plain) append(out, cap, "\xe2\x80\x9c");
    while (used < n) {
        uint32_t cp;
        size_t k = next_char(caller + used, n - used, &cp);
        unsigned width = vt_is_hidden(cp) ? 8 : cells_of(cp) ? cells_of(cp) : 1;
        if (cells + width > NAME_CELLS) break;
        if (vt_is_hidden(cp)) append(out, cap, "<U+%04X>", (unsigned)cp);
        else if (cp == '"' || cp == 0x201c || cp == 0x201d) append(out, cap, "'");
        else append(out, cap, "%.*s", (int)k, caller + used);
        cells += width;
        used += k;
    }
    if (used < n) append(out, cap, "\xe2\x80\xa6");
    if (!plain) append(out, cap, "\xe2\x80\x9d");
}

static void words(vm *m, const vm_input *in, const size_t counts[CATEGORIES]) {
    static const char *const verb[] = {"delete", "change", "create", "rename"};
    static const char *const button[] = {"Delete", "Change", "Create", "Rename"};
    bool notes = true;
    for (size_t i = 0; i < in->count; i++) notes &= note_like(in->changes[i].path);
    const char *noun = notes ? "note" : "file";
    int used = 0, only = 0, seen = 0;
    for (int i = 0; i < CATEGORIES; i++)
        if (counts[i]) used++, only = i;

    char who[300];
    if (in->page) strcpy(who, "This app is asking to ");
    else {
        name_of(in->caller, who, sizeof who - 20);
        append(who, sizeof who, " wants to ");
    }
    append(m->sentence, sizeof m->sentence, "%s", who);
    if (!in->preview) append(m->sentence, sizeof m->sentence, "run a command");
    else if (!used) append(m->sentence, sizeof m->sentence, "run a command that changes no files");
    else
        for (int i = 0; i < CATEGORIES; i++) {
            if (!counts[i]) continue;
            append(m->sentence, sizeof m->sentence, "%s%s %zu %s%s",
                   !seen ? "" : seen == used - 1 ? " and " : ", ", verb[i], counts[i], noun,
                   counts[i] == 1 ? "" : "s");
            seen++;
        }

    if (!in->preview)
        snprintf(m->note, sizeof m->note, "No preview. Vessel can\xe2\x80\x99t show what will happen.%s",
                 in->count ? " The list below may not be all of it." : "");
    else
        snprintf(m->note, sizeof m->note, "%s",
                 in->count ? "Vessel recorded these changes. Approving applies exactly these."
                           : "Vessel ran this command in a rehearsal and recorded no file changes.");

    if (!in->preview) strcpy(m->action, "Run without preview");
    else if (used == 1) {
        if (counts[only] == 1) snprintf(m->action, sizeof m->action, "%s %s", button[only], noun);
        else snprintf(m->action, sizeof m->action, "%s %zu %ss", button[only], counts[only], noun);
    } else if (counts[DELETE])
        snprintf(m->action, sizeof m->action, "Approve and delete %zu %s%s", counts[DELETE], noun,
                 counts[DELETE] == 1 ? "" : "s");
    else strcpy(m->action, "Approve");
}

vm *vm_build(const vm_input *in) {
    vm *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->text.size = 1;
    m->lines.size = sizeof(line);
    m->rows.size = sizeof(row);
    m->folds.size = sizeof(fold);
    m->files.size = sizeof(uint32_t);
    m->preview = in->preview;
    size_t counts[CATEGORIES] = {0};
    if (!sections(m, in, counts)) m->failed = true;
    m->destructive = counts[DELETE] != 0;

    if (!in->bare) {
        if (m->lines.n) say(m, VM_GAP, "");
        say(m, VM_LABEL, in->page ? "Sent by the app\xe2\x80\x99s page. Vessel hasn\xe2\x80\x99t checked it."
                                  : "Sent by the agent. Vessel hasn\xe2\x80\x99t checked it.");
        add_line(m, VM_ARG, "Caller", in->caller, strlen(in->caller), 0);
        add_line(m, VM_ARG, "Command", in->command, strlen(in->command), 0);
        /* With a preview, the list above is the summary. */
        if (!in->preview) argument(m, "Summary", in->summary);
        argument(m, "Arguments", in->details);
    }
    words(m, in, counts);

    m->file_rows = calloc(m->files.n ? m->files.n : 1, sizeof *m->file_rows);
    if (!m->file_rows || m->failed || !vm_wrap(m, 72)) {
        vm_free(m);
        return NULL;
    }
    return m;
}

void vm_free(vm *m) {
    if (!m) return;
    free(m->text.p);
    free(m->lines.p);
    free(m->rows.p);
    free(m->folds.p);
    free(m->files.p);
    free(m->file_rows);
    free(m);
}

const char *vm_sentence(const vm *m) { return m->sentence; }
const char *vm_note(const vm *m) { return m->note; }
const char *vm_action(const vm *m) { return m->action; }
bool vm_preview(const vm *m) { return m->preview; }
bool vm_destructive(const vm *m) { return m->destructive; }
size_t vm_count(const vm *m) { return m->rows.n; }
size_t vm_files(const vm *m) { return m->files.n; }
size_t vm_file_row(const vm *m, size_t file) { return file < m->files.n ? m->file_rows[file] : 0; }

/* ---- wrapping ---- */

static void add_row(vm *m, size_t at, size_t off, size_t len) {
    row *r = push(m, &m->rows, 1);
    if (r) *r = (row){(uint32_t)at, (uint32_t)off, (uint32_t)len};
}

static void wrap_line(vm *m, size_t at, unsigned cols) {
    const line *l = &LINES(m)[at];
    if (l->cells <= cols) {
        add_row(m, at, l->off, l->len);
        return;
    }
    const char *s = TEXT(m);
    size_t start = l->off, end = start + l->len;
    unsigned used = 0;
    for (size_t i = start; i < end;) {
        size_t k;
        unsigned width;
        if (s[i] == VM_CODE_ON) { /* a code is never split */
            const char *off = memchr(s + i, VM_CODE_OFF, end - i);
            k = off ? (size_t)(off - (s + i)) + 1 : end - i;
            width = (unsigned)k - 2;
        } else {
            uint32_t cp;
            k = next_char(s + i, end - i, &cp);
            width = cells_of(cp);
        }
        if (used && used + width > cols) {
            add_row(m, at, start, i - start);
            start = i;
            used = 0;
        }
        used += width;
        i += k;
    }
    add_row(m, at, start, end - start);
}

bool vm_wrap(vm *m, unsigned cols) {
    if (cols < 12) cols = 12;
    if (cols == m->cols) return true;
    m->rows.n = 0;
    size_t file = 0;
    const uint32_t *heads = (const uint32_t *)m->files.p;
    for (size_t i = 0; i < m->lines.n; i++) {
        const line *l = &LINES(m)[i];
        if (file < m->files.n && heads[file] == i) m->file_rows[file++] = (uint32_t)m->rows.n;
        if (l->fold && !FOLDS(m)[l->fold - 1].open) {
            add_row(m, i, 0, 0);
            i += FOLDS(m)[l->fold - 1].count - 1;
            continue;
        }
        wrap_line(m, i, cols);
    }
    m->cols = m->failed ? 0 : cols;
    return !m->failed;
}

bool vm_get(const vm *m, size_t i, vm_row *out) {
    if (i >= m->rows.n) return false;
    const row *r = &ROWS(m)[i];
    const line *l = &LINES(m)[r->line];
    if (l->fold && !FOLDS(m)[l->fold - 1].open) {
        *out = (vm_row){.type = VM_FOLD, .first = true, .number = FOLDS(m)[l->fold - 1].count, .text = ""};
        return true;
    }
    *out = (vm_row){(vm_type)l->type, r->off == l->off, l->destructive, l->number, l->key,
                    TEXT(m) + r->off, r->len};
    return true;
}

bool vm_open(vm *m, size_t i) {
    if (i >= m->rows.n) return false;
    const line *l = &LINES(m)[ROWS(m)[i].line];
    if (!l->fold || FOLDS(m)[l->fold - 1].open) return false;
    FOLDS(m)[l->fold - 1].open = true;
    unsigned cols = m->cols;
    m->cols = 0;
    return vm_wrap(m, cols);
}

void vm_spoken(const vm *m, size_t i, char *out, size_t cap) {
    vm_row r;
    if (!cap) return;
    out[0] = 0;
    if (!vm_get(m, i, &r)) return;
    if (r.type == VM_FOLD) {
        snprintf(out, cap, "Show %u unchanged lines. Press Space to open.", (unsigned)r.number);
        return;
    }
    if (r.first) {
        if (r.type == VM_ADD) append(out, cap, "Added, line %u: ", (unsigned)r.number);
        else if (r.type == VM_DEL) append(out, cap, "Removed, line %u: ", (unsigned)r.number);
        else if (r.type == VM_SAME) append(out, cap, "Line %u: ", (unsigned)r.number);
        else if (r.key) append(out, cap, "%s: ", r.key);
    }
    size_t n = strlen(out);
    for (size_t k = 0; k < r.len && n + 1 < cap; k++)
        if (r.text[k] != VM_CODE_ON && r.text[k] != VM_CODE_OFF) out[n++] = r.text[k];
    /* never end in half a character */
    size_t lead = n;
    while (lead && (out[lead - 1] & 0xc0) == 0x80) lead--;
    if (lead && (out[lead - 1] & 0x80)) {
        unsigned char b = (unsigned char)out[lead - 1];
        size_t want = b < 0xe0 ? 2 : b < 0xf0 ? 3 : 4;
        if (n - (lead - 1) < want) n = lead - 1;
    }
    out[n] = 0;
}

/* ---- words for the history window ---- */

#define SHOWN_NAME 40 /* cells */
#define SHOWN_NAMES 3
#define ELLIPSIS "\xe2\x80\xa6"

/* Appends text whole, or nothing: a cut never lands inside a character or a code. */
static void put(char *out, size_t cap, const char *s, size_t n) {
    size_t at = strlen(out);
    if (at + n < cap) {
        memcpy(out + at, s, n);
        out[at + n] = 0;
    }
}
static void lit(char *out, size_t cap, const char *s) { put(out, cap, s, strlen(s)); }

static unsigned width_of(uint32_t cp) { return vt_is_hidden(cp) ? 8 : cells_of(cp) ? cells_of(cp) : 1; }

/* A name as it stands among Vessel's own words. `also`: what else counts as plain. */
static void quoted(const char *s, const char *also, char *out, size_t cap) {
    size_t n = strlen(s), total = 0, tail = n;
    bool plain = n != 0;
    for (size_t i = 0; i < n;) {
        uint32_t cp;
        i += next_char(s + i, n - i, &cp);
        total += width_of(cp);
        plain &= cp < 128 && ((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || (cp >= '0' && cp <= '9') ||
                              (cp && strchr(also, (int)cp)));
    }
    size_t head = n;
    if (total > SHOWN_NAME) { /* the middle goes, so the ending stays in sight */
        unsigned cells = 0;
        for (head = 0; head < n;) {
            uint32_t cp;
            size_t k = next_char(s + head, n - head, &cp);
            if (cells + width_of(cp) > SHOWN_NAME / 2) break;
            cells += width_of(cp);
            head += k;
        }
        size_t skipped = total - cells, past = head;
        while (past < n && skipped > SHOWN_NAME / 2 - 1) {
            uint32_t cp;
            past += next_char(s + past, n - past, &cp);
            skipped -= width_of(cp);
        }
        tail = past;
    }
    if (!plain) lit(out, cap, "\xe2\x80\x9c");
    for (size_t i = 0; i < n;) {
        if (i == head && head < n) {
            lit(out, cap, ELLIPSIS);
            i = tail;
            head = n;
            continue;
        }
        uint32_t cp;
        size_t k = next_char(s + i, n - i, &cp);
        if (vt_is_hidden(cp)) {
            char code[16];
            snprintf(code, sizeof code, "%c<U+%04X>%c", VM_CODE_ON, (unsigned)cp, VM_CODE_OFF);
            lit(out, cap, code);
        } else if (cp == '"' || cp == 0x201c || cp == 0x201d) lit(out, cap, "'");
        else put(out, cap, s + i, k);
        i += k;
    }
    /* the mark after it keeps right-to-left letters from pulling our words around */
    if (!plain) lit(out, cap, "\xe2\x80\x9d\xe2\x80\x8e");
}

void vm_who(const char *caller, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
    if (!strncmp(caller, "agent:", 6)) caller += 6;
    if (!*caller) lit(out, cap, "Unknown agent");
    else quoted(caller, "-_.", out, cap);
}

void vm_path(const char *path, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
    quoted(path, "-_./", out, cap);
}

void vm_did(const vm_file *files, size_t count, size_t more, char *out, size_t cap) {
    static const struct { const char *kind, *verb; } verbs[] = {
        {"edit", "changed"}, {"create", "created"}, {"delete", "deleted"}, {"rename_from", "renamed"},
        {"rename", "renamed"}, {"rename_to", "created"},
    };
    struct { const char *verb, *path, *to; } items[SHOWN_NAMES];
    size_t n = 0, rest = more;
    if (!cap) return;
    out[0] = 0;
    for (size_t i = 0; i < count; i++) {
        const char *verb = "changed", *to = NULL;
        for (size_t k = 0; k < sizeof verbs / sizeof *verbs; k++)
            if (!strcmp(files[i].kind, verbs[k].kind)) verb = verbs[k].verb;
        if (!strcmp(files[i].kind, "rename_from") && i + 1 < count && !strcmp(files[i + 1].kind, "rename_to"))
            to = files[i + 1].path;
        if (n < SHOWN_NAMES) items[n].verb = verb, items[n].path = files[i].path, items[n].to = to, n++;
        else rest++;
        if (to) i++;
    }
    for (size_t i = 0; i < n;) {
        size_t end = i + 1;
        while (end < n && items[end].verb == items[i].verb) end++;
        if (i) lit(out, cap, end == n ? " and " : ", ");
        lit(out, cap, items[i].verb);
        for (size_t k = i; k < end; k++) {
            lit(out, cap, k == i ? " " : k + 1 == end ? " and " : ", ");
            quoted(items[k].path, "-_./", out, cap);
            if (items[k].to) {
                lit(out, cap, " to ");
                quoted(items[k].to, "-_./", out, cap);
            }
        }
        i = end;
    }
    if (rest) {
        char words[48];
        snprintf(words, sizeof words, " and %zu more file%s", rest, rest == 1 ? "" : "s");
        lit(out, cap, words);
    }
    if (!n) lit(out, cap, "changed no files");
    if (out[0] >= 'a' && out[0] <= 'z') out[0] -= 32;
}
