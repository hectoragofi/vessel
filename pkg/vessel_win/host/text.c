/* UTF-8 checking and the text shown in the approval dialog. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"

#define WRAP 72 /* characters per visual line, so that every line gets its mark */

/* Decodes one scalar value; returns its length, or 0 if the bytes are not valid UTF-8. */
static size_t decode(const uint8_t *s, size_t n, uint32_t *cp) {
    if (!n) return 0;
    uint8_t b = s[0];
    size_t len = b < 0x80 ? 1 : (b & 0xe0) == 0xc0 ? 2 : (b & 0xf0) == 0xe0 ? 3 : (b & 0xf8) == 0xf0 ? 4 : 0;
    if (!len || len > n) return 0;
    uint32_t v = len == 1 ? b : b & (0x7f >> len);
    for (size_t i = 1; i < len; i++) {
        if ((s[i] & 0xc0) != 0x80) return 0;
        v = v << 6 | (s[i] & 0x3f);
    }
    static const uint32_t least[5] = {0, 0, 0x80, 0x800, 0x10000};
    if (v < least[len] || v > 0x10ffff || (v >= 0xd800 && v <= 0xdfff)) return 0;
    *cp = v;
    return len;
}

bool vt_utf8_valid(const uint8_t *s, size_t len) {
    uint32_t cp;
    for (size_t i = 0, k; i < len; i += k)
        if (!(k = decode(s + i, len - i, &cp))) return false;
    return true;
}

bool vt_is_hidden(uint32_t cp) {
    /* controls, odd spaces, zero-width, bidi, fillers, tags, selectors, private use */
    static const uint32_t ranges[][2] = {
        {0x0000, 0x001f}, {0x007f, 0x00a0}, {0x00ad, 0x00ad}, {0x034f, 0x034f}, {0x061c, 0x061c},
        {0x115f, 0x1160}, {0x1680, 0x1680}, {0x17b4, 0x17b5}, {0x180b, 0x180f}, {0x2000, 0x200f},
        {0x2028, 0x202f}, {0x205f, 0x206f}, {0x2800, 0x2800}, {0x3000, 0x3000}, {0x3164, 0x3164},
        {0xe000, 0xf8ff}, {0xfdd0, 0xfdef}, {0xfe00, 0xfe0f}, {0xfeff, 0xfeff}, {0xffa0, 0xffa0},
        {0xfff0, 0xfffc}, {0x13430, 0x1345f}, {0x1bca0, 0x1bcaf}, {0x1d173, 0x1d17a},
        {0xe0000, 0xe0fff}, {0xf0000, 0x10ffff},
    };
    if ((cp & 0xfffe) == 0xfffe) return true;
    for (size_t i = 0; i < sizeof ranges / sizeof *ranges; i++)
        if (cp >= ranges[i][0] && cp <= ranges[i][1]) return true;
    return false;
}

typedef struct {
    char *s;
    size_t n, cap, column;
    bool failed;
} builder;

static void add(builder *b, const char *s, size_t n) {
    if (b->failed) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->n + n + 1) * 2;
        char *grown = realloc(b->s, cap);
        if (!grown) { b->failed = true; return; }
        b->s = grown;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void lit(builder *b, const char *s) { add(b, s, strlen(s)); }

/* A value written by the agent. multiline: LF and CRLF start a new marked line.
 * Otherwise every line break is shown as a code. */
static void value(builder *b, const char *s, bool multiline) {
    const uint8_t *p = (const uint8_t *)s;
    size_t n = strlen(s);
    for (size_t i = 0; i < n;) {
        uint32_t cp;
        size_t k = decode(p + i, n - i, &cp);
        if (!k) { b->failed = true; return; }
        if (multiline && (cp == '\n' || (cp == '\r' && i + 1 < n && p[i + 1] == '\n'))) {
            lit(b, "\r\n| ");
            b->column = 0;
            i += cp == '\r' ? 2 : 1;
            continue;
        }
        char code[16];
        const char *piece = s + i;
        size_t piece_len = k, width = 1;
        if (vt_is_hidden(cp)) {
            piece_len = width = (size_t)snprintf(code, sizeof code, "<U+%04X>", (unsigned)cp);
            piece = code;
        }
        if (b->column + width > WRAP) {
            lit(b, "\r\n| "); /* one-line fields wrap too, and the rest stays marked */
            b->column = 0;
        }
        add(b, piece, piece_len);
        b->column += width;
        i += k;
    }
}

static void block(builder *b, const char *heading, const char *s) {
    lit(b, "\r\n");
    lit(b, heading);
    lit(b, "\r\n| ");
    b->column = 0;
    value(b, s, true);
}

static void line(builder *b, const char *label, const char *s) {
    lit(b, label);
    b->column = strlen(label);
    value(b, s, false);
}

/* One side of a change. A side the kind says can't exist is still shown if it has text. */
static void side(builder *b, const char *heading, const char *s, bool expected) {
    if (*s) block(b, heading, s);
    else if (expected) {
        lit(b, "\r\n");
        lit(b, heading);
        lit(b, " (empty)");
    }
}

static bool change(builder *b, size_t number, size_t total, const vt_change *c) {
    static const struct { const char *kind, *means; bool old, new_; } kinds[] = {
        {"create", "will be CREATED", false, true},
        {"edit", "will be EDITED", true, true},
        {"delete", "will be DELETED", true, false},
        {"rename", "will be RENAMED", true, true},
        {"rename_from", "will be RENAMED AWAY from this path", true, false},
        {"rename_to", "will be RENAMED TO this path", false, true},
    };
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; i++) {
        if (strcmp(c->kind, kinds[i].kind)) continue;
        char title[64];
        snprintf(title, sizeof title, "\r\n\r\nChange %zu of %zu: ", number, total);
        lit(b, title);
        lit(b, kinds[i].means);
        line(b, "\r\nPath: ", c->path);
        side(b, "Old:", c->before, kinds[i].old);
        side(b, "New:", c->after, kinds[i].new_);
        return true;
    }
    return false;
}

char *vt_approval_text(const char *caller, const char *command, const char *summary,
                       const char *details, const vt_change *changes, size_t count) {
    builder b = {0};
    line(&b, "Caller:  ", caller);
    line(&b, "\r\nCommand: ", command);
    lit(&b, "\r\n");
    block(&b, "Summary:", summary);
    /* what was recorded comes before what the caller says about it */
    for (size_t i = 0; i < count; i++)
        if (!change(&b, i + 1, count, &changes[i])) b.failed = true;
    lit(&b, "\r\n");
    block(&b, "Details:", details);
    if (b.failed) { free(b.s); return NULL; }
    return b.s;
}

char *vt_answer_json(const char *id, bool approved) {
    builder b = {0};
    lit(&b, "{\"id\":\"");
    for (const unsigned char *p = (const unsigned char *)id; *p; p++) {
        if (*p < 0x20) {
            char code[8];
            snprintf(code, sizeof code, "\\u%04x", *p);
            lit(&b, code);
        } else {
            if (*p == '"' || *p == '\\') lit(&b, "\\");
            add(&b, (const char *)p, 1);
        }
    }
    lit(&b, approved ? "\",\"approved\":true}" : "\",\"approved\":false}");
    if (b.failed) { free(b.s); return NULL; }
    return b.s;
}

bool vt_may_approve(uint32_t armed_time, uint32_t msg_time) {
    return (int32_t)(msg_time - armed_time) >= VC_ARM_MS;
}
