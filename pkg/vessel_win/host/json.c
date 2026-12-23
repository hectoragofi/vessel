/* A strict, bounded parser for one JSON object whose values are strings, integers, booleans
 * or an array of flat objects. No deeper nesting, no floats, no null. */
#include <stdlib.h>
#include <string.h>

#include "core.h"

typedef struct { const uint8_t *p, *end; } cursor;

static void skip_space(cursor *c) {
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n')) c->p++;
}

static bool eat(cursor *c, char ch) {
    skip_space(c);
    if (c->p >= c->end || *c->p != (uint8_t)ch) return false;
    c->p++;
    return true;
}

static int hex4(cursor *c) {
    if (c->end - c->p < 4) return -1;
    int v = 0;
    for (int i = 0; i < 4; i++) {
        int h = *c->p++;
        int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10
              : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v * 16 + d;
    }
    return v;
}

static size_t put_utf8(char *out, uint32_t cp) {
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | cp >> 6);
        out[1] = (char)(0x80 | (cp & 63));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | cp >> 12);
        out[1] = (char)(0x80 | (cp >> 6 & 63));
        out[2] = (char)(0x80 | (cp & 63));
        return 3;
    }
    out[0] = (char)(0xf0 | cp >> 18);
    out[1] = (char)(0x80 | (cp >> 12 & 63));
    out[2] = (char)(0x80 | (cp >> 6 & 63));
    out[3] = (char)(0x80 | (cp & 63));
    return 4;
}

/* The whole input was already checked to be valid UTF-8. Returns a malloc'd string. */
static char *string(cursor *c, size_t *len) {
    if (!eat(c, '"')) return NULL;
    /* decoded text is never longer than its source */
    const uint8_t *q = c->p;
    while (q < c->end && *q != '"') q += *q == '\\' ? 2 : 1;
    if (q >= c->end) return NULL;
    char *out = malloc((size_t)(q - c->p) + 1);
    if (!out) return NULL;
    size_t n = 0;
    while (c->p < c->end) {
        uint8_t b = *c->p++;
        if (b == '"') {
            out[n] = 0;
            *len = n;
            return out;
        }
        if (b < 0x20) break;
        if (b != '\\') { out[n++] = (char)b; continue; }
        if (c->p >= c->end) break;
        uint8_t e = *c->p++;
        if (e == '"' || e == '\\' || e == '/') out[n++] = (char)e;
        else if (e == 'b') out[n++] = '\b';
        else if (e == 'f') out[n++] = '\f';
        else if (e == 'n') out[n++] = '\n';
        else if (e == 'r') out[n++] = '\r';
        else if (e == 't') out[n++] = '\t';
        else if (e == 'u') {
            int u = hex4(c);
            uint32_t cp = (uint32_t)u;
            if (u <= 0 || (u >= 0xdc00 && u <= 0xdfff)) break;
            if (u >= 0xd800 && u <= 0xdbff) {
                if (c->end - c->p < 2 || c->p[0] != '\\' || c->p[1] != 'u') break;
                c->p += 2;
                int low = hex4(c);
                if (low < 0xdc00 || low > 0xdfff) break;
                cp = 0x10000 + ((uint32_t)(u - 0xd800) << 10) + (uint32_t)(low - 0xdc00);
            }
            n += put_utf8(out + n, cp);
        } else break;
    }
    free(out);
    return NULL;
}

static bool word(cursor *c, const char *w) {
    size_t n = strlen(w);
    if ((size_t)(c->end - c->p) < n || memcmp(c->p, w, n)) return false;
    c->p += n;
    return true;
}

static bool integer(cursor *c, int64_t *out) {
    bool neg = c->p < c->end && *c->p == '-';
    if (neg) c->p++;
    const uint8_t *start = c->p;
    int64_t v = 0;
    while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
        if (c->p - start >= 15) return false;
        v = v * 10 + (*c->p++ - '0');
    }
    if (c->p == start || (*start == '0' && c->p - start > 1)) return false;
    *out = neg ? -v : v;
    return true; /* "1.5" and "1e3" fail at the next ',' or '}' */
}

static bool member(cursor *c, vj_field *fields, size_t count, bool nested);

static bool object(cursor *c, vj_field *fields, size_t count, bool nested) {
    bool ok = eat(c, '{');
    if (ok && !eat(c, '}')) {
        do ok = member(c, fields, count, nested);
        while (ok && eat(c, ','));
        ok = ok && eat(c, '}');
    }
    for (size_t i = 0; ok && i < count; i++) ok = fields[i].present || !fields[i].required;
    return ok;
}

static bool objects(cursor *c, vj_field *f) {
    if (!eat(c, '[')) return false;
    if (eat(c, ']')) return true;
    size_t cap = 0;
    do {
        if (f->count >= f->max) return false;
        if (f->count == cap) {
            cap = cap ? cap * 2 : 4;
            vj_field *grown = realloc(f->rows, cap * f->width * sizeof *grown);
            if (!grown) return false;
            f->rows = grown;
        }
        vj_field *row = f->rows + f->count++ * f->width; /* counted now, so it gets freed */
        memcpy(row, f->item, f->width * sizeof *row);
        for (size_t i = 0; i < f->width; i++) {
            row[i].str = NULL;
            row[i].rows = NULL;
            row[i].present = false;
        }
        if (!object(c, row, f->width, true)) return false;
    } while (eat(c, ','));
    return eat(c, ']');
}

static bool member(cursor *c, vj_field *fields, size_t count, bool nested) {
    size_t klen;
    char *key = string(c, &klen);
    if (!key) return false;
    vj_field *f = NULL;
    for (size_t i = 0; i < count; i++)
        if (strlen(fields[i].key) == klen && !memcmp(fields[i].key, key, klen)) f = &fields[i];
    free(key);
    if (!f || f->present || !eat(c, ':')) return false;
    skip_space(c);
    if (f->type == VJ_STRING) {
        f->str = string(c, &f->len);
        if (!f->str) return false;
    } else if (f->type == VJ_OBJECTS) {
        if (nested || !objects(c, f)) return false;
    } else if (f->type == VJ_INT) {
        if (!integer(c, &f->num)) return false;
    } else if (word(c, "true")) f->boolean = true;
    else if (word(c, "false")) f->boolean = false;
    else return false;
    f->present = true;
    return true;
}

static void release(vj_field *f) {
    free(f->str);
    f->str = NULL;
    f->present = false;
}

void vj_free(vj_field *fields, size_t count) {
    for (size_t i = 0; i < count; i++) {
        for (size_t k = 0; k < fields[i].count * fields[i].width; k++) release(&fields[i].rows[k]);
        free(fields[i].rows);
        fields[i].rows = NULL;
        fields[i].count = 0;
        free(fields[i].str);
        fields[i].str = NULL;
        fields[i].present = false;
    }
}

bool vj_parse(const uint8_t *src, size_t len, vj_field *fields, size_t count) {
    for (size_t i = 0; i < count; i++) {
        fields[i].str = NULL;
        fields[i].rows = NULL;
        fields[i].count = 0;
        fields[i].present = false;
    }
    if (!src || !vt_utf8_valid(src, len)) return false;
    cursor c = {src, src + len};
    bool ok = object(&c, fields, count, false);
    skip_space(&c);
    ok = ok && c.p == c.end;
    if (!ok) vj_free(fields, count);
    return ok;
}
