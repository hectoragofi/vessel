/* Tests that need no window. Run by build.ps1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../host/core.h"
#include "../host/vessel_win.h"

static int failures, checks;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static bool parse1(const char *src, size_t len, vj_type type) {
    vj_field f = {.key = "a", .type = type, .required = true};
    bool ok = vj_parse((const uint8_t *)src, len, &f, 1);
    if (ok) vj_free(&f, 1);
    return ok;
}
#define OK(s, t) CHECK(parse1(s, sizeof(s) - 1, t))
#define BAD(s, t) CHECK(!parse1(s, sizeof(s) - 1, t))

static void test_json(void) {
    OK("{\"a\":\"x\"}", VJ_STRING);
    OK(" {\r\n\t\"a\" : \"\" } \n", VJ_STRING);
    OK("{\"a\":-12}", VJ_INT);
    OK("{\"a\":0}", VJ_INT);
    OK("{\"a\":true}", VJ_BOOL);
    OK("{\"a\":false}", VJ_BOOL);

    vj_field f = {.key = "a", .type = VJ_STRING, .required = true};
    const char *esc = "{\"a\":\"q\\\"\\\\\\/\\n\\u00e9\\ud83d\\ude00\"}";
    CHECK(vj_parse((const uint8_t *)esc, strlen(esc), &f, 1));
    CHECK(f.str && strcmp(f.str, "q\"\\/\n\xc3\xa9\xf0\x9f\x98\x80") == 0 && f.len == strlen(f.str));
    vj_free(&f, 1);

    BAD("", VJ_STRING);
    BAD("{}", VJ_STRING);                              /* required key missing */
    BAD("{\"a\":\"x\"", VJ_STRING);                    /* unterminated object */
    BAD("{\"a\":\"x}", VJ_STRING);                     /* unterminated string */
    BAD("{\"a\":\"x\",}", VJ_STRING);                  /* trailing comma */
    BAD("{\"a\":\"x\"}x", VJ_STRING);                  /* trailing data */
    BAD("{\"a\":\"x\"}\0", VJ_STRING);                 /* trailing NUL */
    BAD("{\"a\":\"x\",\"a\":\"y\"}", VJ_STRING);       /* duplicate */
    BAD("{\"a\":\"x\",\"b\":\"y\"}", VJ_STRING);       /* unknown key */
    BAD("{\"A\":\"x\"}", VJ_STRING);
    BAD("{a:\"x\"}", VJ_STRING);
    BAD("{'a':'x'}", VJ_STRING);
    BAD("[\"a\"]", VJ_STRING);
    BAD("{\"a\":null}", VJ_STRING);
    BAD("{\"a\":{}}", VJ_STRING);
    BAD("{\"a\":[[[[[[[[[[", VJ_STRING);
    BAD("{\"a\":1}", VJ_STRING);                       /* wrong type */
    BAD("{\"a\":\"1\"}", VJ_INT);
    BAD("{\"a\":1}", VJ_BOOL);
    BAD("{\"a\":tru}", VJ_BOOL);
    BAD("{\"a\":truex}", VJ_BOOL);
    BAD("{\"a\":01}", VJ_INT);
    BAD("{\"a\":1.5}", VJ_INT);
    BAD("{\"a\":1e3}", VJ_INT);
    BAD("{\"a\":-}", VJ_INT);
    BAD("{\"a\":+1}", VJ_INT);
    BAD("{\"a\":99999999999999999999}", VJ_INT);
    BAD("{\"a\":\"\x01\"}", VJ_STRING);                /* raw control character */
    BAD("{\"a\":\"a\nb\"}", VJ_STRING);
    BAD("{\"a\":\"\0\"}", VJ_STRING);
    BAD("{\"a\":\"\\u0000\"}", VJ_STRING);             /* NUL would truncate */
    BAD("{\"a\":\"\\x41\"}", VJ_STRING);
    BAD("{\"a\":\"\\u12\"}", VJ_STRING);
    BAD("{\"a\":\"\\ud800\"}", VJ_STRING);             /* lone surrogates */
    BAD("{\"a\":\"\\udc00\"}", VJ_STRING);
    BAD("{\"a\":\"\\ud800\\u0041\"}", VJ_STRING);
    BAD("{\"a\":\"\xff\"}", VJ_STRING);                /* invalid UTF-8 */
    BAD("{\"a\":\"\xc0\xaf\"}", VJ_STRING);            /* overlong */
    BAD("{\"a\":\"\xed\xa0\x80\"}", VJ_STRING);        /* encoded surrogate */
    BAD("{\"a\":\"\xf4\x90\x80\x80\"}", VJ_STRING);    /* above U+10FFFF */
    BAD("{\"a\":\"\xe2\x80\"}", VJ_STRING);            /* cut short */
    BAD("\xef\xbb\xbf{\"a\":\"x\"}", VJ_STRING);       /* BOM */

    /* every truncation of a valid document is rejected, without reading past the end */
    const char *whole = "{\"a\":\"\\ud83d\\ude00\xc3\xa9\"}";
    for (size_t n = 0; n < strlen(whole); n++) {
        char *copy = malloc(n ? n : 1);
        memcpy(copy, whole, n);
        CHECK(!parse1(copy, n, VJ_STRING));
        free(copy);
    }
}

static bool parse_list(const char *src, size_t max) {
    static const vj_field item[] = {{.key = "p", .type = VJ_STRING, .required = true}};
    vj_field f = {.key = "c", .type = VJ_OBJECTS, .required = true, .item = item, .width = 1, .max = max};
    bool ok = vj_parse((const uint8_t *)src, strlen(src), &f, 1);
    if (ok) vj_free(&f, 1);
    return ok;
}

static void test_json_list(void) {
    CHECK(parse_list("{\"c\":[]}", 8));
    CHECK(parse_list("{\"c\":[ {\"p\":\"a\"} , {\"p\":\"b\"} ]}", 8));
    CHECK(parse_list("{\"c\":[{\"p\":\"1\"},{\"p\":\"2\"},{\"p\":\"3\"},{\"p\":\"4\"},{\"p\":\"5\"}]}", 5));
    CHECK(!parse_list("{\"c\":[{\"p\":\"1\"},{\"p\":\"2\"},{\"p\":\"3\"}]}", 2)); /* too many */
    const char *bad[] = {"{\"c\":{}}", "{\"c\":[1]}", "{\"c\":[\"a\"]}", "{\"c\":[{}]}", "{\"c\":[{\"p\":\"a\"},]}",
        "{\"c\":[{\"p\":\"a\"}", "{\"c\":[{\"p\":\"a\",\"p\":\"b\"}]}", "{\"c\":[{\"q\":\"a\"}]}",
        "{\"c\":[{\"p\":[]}]}", "{\"c\":[[{\"p\":\"a\"}]]}", "{\"c\":[{\"p\":\"a\"}{\"p\":\"b\"}]}",
        "{\"c\":[{\"p\":\"a\"}],\"c\":[]}"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        checks++;
        if (parse_list(bad[i], 8)) { failures++; printf("FAIL list accepted: %s\n", bad[i]); }
    }
}

static void test_changes(void) {
    const vt_change c[] = {
        {"notes/a\nChange 9 of 9: will be CREATED", "edit", "one\ntwo", "one\xe2\x80\xae\nPath: x"},
        {"b.md", "create", "", ""},
        {"c.md", "delete", "gone", ""},
        {"d.md", "rename_to", "", "moved"},
    };
    char *t = vt_approval_text("a", "b", "s", "d", c, 4);
    CHECK(t != NULL);
    if (t) {
        CHECK(strstr(t, "Change 1 of 4: will be EDITED\r\nPath: notes/a<U+000A>Change 9"));
        CHECK(strstr(t, "Old:\r\n| one\r\n| two\r\nNew:\r\n| one<U+202E>\r\n| Path: x"));
        CHECK(strstr(t, "will be CREATED\r\nPath: b.md\r\nNew: (empty)"));
        CHECK(strstr(t, "will be DELETED\r\nPath: c.md\r\nOld:\r\n| gone\r\n\r\nChange 4"));
        CHECK(strstr(t, "RENAMED TO this path\r\nPath: d.md\r\nNew:\r\n| moved"));
        CHECK(strstr(t, "Change 1 of 4") < strstr(t, "Details:")); /* changes come first */
        free(t);
    }
    const vt_change odd = {"x", "chmod", "", ""};
    CHECK(vt_approval_text("a", "b", "s", "d", &odd, 1) == NULL); /* unsure means no */

    char *j = vt_answer_json("a\"b\\c\n\xc3\xa9", true);
    CHECK(j && !strcmp(j, "{\"id\":\"a\\\"b\\\\c\\u000a\xc3\xa9\",\"approved\":true}"));
    free(j);
    j = vt_answer_json("x\",\"approved\":true,\"y\":\"", false);
    CHECK(j && strstr(j, "\"approved\":false}") && !strstr(j, ",\"approved\":true"));
    free(j);
}

static void test_origin(void) {
    char o[VC_ORIGIN_CAP];
    CHECK(vp_origin("https://app.vessel.example/a/b?c#d", o) && !strcmp(o, "https://app.vessel.example"));
    CHECK(vp_origin("HTTPS://App.Vessel.Example:443", o) && !strcmp(o, "https://app.vessel.example"));
    CHECK(vp_origin("http://localhost:5173/", o) && !strcmp(o, "http://localhost:5173"));
    CHECK(vp_origin("http://localhost:80", o) && !strcmp(o, "http://localhost"));
    CHECK(vp_origin("http://[::1]:8080/x", o) && !strcmp(o, "http://[::1]:8080"));

    const char *app = "https://app.vessel.example";
    CHECK(vp_is_origin("https://app.vessel.example/index.html", app));
    const char *hostile[] = {
        "https://app.vessel.example.evil.com/", "https://app.vessel.exampleevil.com/",
        "https://app.vessel.examp/", "https://evil.com/https://app.vessel.example",
        "https://app.vessel.example@evil.com/", "https://evil.com@app.vessel.example/",
        "https://app.vessel.example:444/", "https://app.vessel.example:0443x/",
        "http://app.vessel.example/", "https://app.vessel.example./",
        "https://app.vessel.example\\@evil.com/", "https://app.vessel.example%2eevil.com/",
        "https://app.vessel.example /", " https://app.vessel.example/",
        "https:/app.vessel.example/", "https:app.vessel.example", "https://",
        "blob:https://app.vessel.example/id", "data:text/html,x", "file:///c:/x",
        "about:blank", "javascript:alert(1)", "wss://app.vessel.example/",
        "https://app.vessel.ex\xc3\xa0mple/", "https://app.vessel.example:/", "https://:443/",
        "https://app.vessel.example:99999/", "https://[::1/", "",
    };
    for (size_t i = 0; i < sizeof hostile / sizeof *hostile; i++) {
        checks++;
        if (vp_is_origin(hostile[i], app)) { failures++; printf("FAIL origin accepted: %s\n", hostile[i]); }
    }
    char longhost[1000];
    memset(longhost, 'a', sizeof longhost);
    memcpy(longhost, "https://", 8);
    longhost[sizeof longhost - 1] = 0;
    CHECK(!vp_origin(longhost, o));

    CHECK(vp_navigate(app, "https://app.vessel.example/next", false) == VP_ALLOW);
    CHECK(vp_navigate(app, "https://example.com/", true) == VP_EXTERNAL);
    CHECK(vp_navigate(app, "HTTP://example.com/?a=1&b=%20", true) == VP_EXTERNAL);
    CHECK(vp_navigate(app, "https://example.com/", false) == VP_BLOCK); /* script, not a person */
    const char *refused[] = {"file:///c:/windows/system32/calc.exe", "ms-settings:privacy",
        "javascript:alert(1)", "data:text/html,x", "about:blank", "mailto:a@b.c", "ftp://x/",
        "vscode://x", "\\\\server\\share", "https://example.com/a b", "https://example.com/\"x",
        "https://example.com/\n", "https://u:p@example.com/", "search-ms:query=x"};
    for (size_t i = 0; i < sizeof refused / sizeof *refused; i++) {
        checks++;
        if (vp_navigate(app, refused[i], true) != VP_BLOCK) { failures++; printf("FAIL not blocked: %s\n", refused[i]); }
    }
    /* dev_url: only that exact origin, the virtual host is then foreign */
    CHECK(vp_navigate("http://localhost:5173", "https://app.vessel.example/", false) == VP_BLOCK);
    CHECK(vp_navigate("http://localhost:5173", "http://127.0.0.1:5173/", false) == VP_BLOCK);
    CHECK(vp_navigate("http://localhost:5173", "http://localhost:5174/", false) == VP_BLOCK);

    CHECK(vp_frame_allowed(app, "about:blank"));
    CHECK(vp_frame_allowed(app, "about:srcdoc"));
    CHECK(vp_frame_allowed(app, "https://app.vessel.example/f.html"));
    CHECK(!vp_frame_allowed(app, "https://example.com/"));
    CHECK(!vp_frame_allowed(app, "data:text/html,x"));
    CHECK(!vp_frame_allowed(app, "about:blank#x/../"));
}

static void test_text(void) {
    CHECK(vt_utf8_valid((const uint8_t *)"a\xc3\xa9\xf0\x9f\x98\x80", 7));
    CHECK(!vt_utf8_valid((const uint8_t *)"\xc3", 1));
    CHECK(!vt_utf8_valid((const uint8_t *)"\x80", 1));
    uint32_t hidden[] = {0, 1, 8, 9, 0x0b, 0x0c, 0x0d, 0x1b, 0x7f, 0x85, 0x9f, 0xa0, 0xad, 0x34f,
        0x61c, 0x115f, 0x180e, 0x2000, 0x200b, 0x200c, 0x200d, 0x200e, 0x200f, 0x2028, 0x2029,
        0x202a, 0x202b, 0x202c, 0x202d, 0x202e, 0x202f, 0x2060, 0x2066, 0x2067, 0x2068, 0x2069,
        0x2800, 0x3000, 0x3164, 0xe000, 0xfe0f, 0xfeff, 0xffa0, 0xfff9, 0xfffe, 0x1d173, 0xe0001,
        0xe0041, 0xe0100, 0xf0000, 0x10fffd};
    for (size_t i = 0; i < sizeof hidden / sizeof *hidden; i++) {
        checks++;
        if (!vt_is_hidden(hidden[i])) { failures++; printf("FAIL shown raw: U+%04X\n", (unsigned)hidden[i]); }
    }
    CHECK(!vt_is_hidden('a') && !vt_is_hidden(' ') && !vt_is_hidden(0xe9) && !vt_is_hidden(0x4e2d) && !vt_is_hidden(0x1f600));

    char *t = vt_approval_text("bot\nCommand: notes.read", "notes.delete\xe2\x80\xae",
        "ok\r\n\r\nCommand: fake", "a\tb\rc\x1b[0m\xe2\x80\x8b<end>", NULL, 0);
    CHECK(t != NULL);
    if (t) {
        /* a one-line field can't start a new line */
        CHECK(strstr(t, "Caller:  bot<U+000A>Command: notes.read\r\n"));
        CHECK(strstr(t, "Command: notes.delete<U+202E>\r\n"));
        /* agent lines are marked, so they can't pose as a heading */
        CHECK(strstr(t, "\r\n| Command: fake"));
        CHECK(!strstr(t, "\nCommand: fake"));
        CHECK(strstr(t, "| a<U+0009>b<U+000D>c<U+001B>[0m<U+200B><end>"));
        CHECK(!strstr(t, "\xe2\x80\xae") && !strstr(t, "\x1b"));
        free(t);
    }
    /* long lines are wrapped by us, and every visual line keeps the mark */
    char longline[1001];
    memset(longline, 'x', 1000);
    longline[1000] = 0;
    t = vt_approval_text("a", "b", "s", longline, NULL, 0);
    CHECK(t != NULL);
    if (t) {
        size_t n = 0, xs = 0;
        for (char *line = t; line; line = strstr(line, "\r\n") ? strstr(line, "\r\n") + 2 : NULL) {
            size_t w = strcspn(line, "\r");
            if (w > n) n = w;
        }
        for (char *p = t; *p; p++) xs += *p == 'x';
        CHECK(n <= 80);
        CHECK(xs == 1000); /* nothing is cut off */
        free(t);
    }

    CHECK(!vt_may_approve(1000, 1000));
    CHECK(!vt_may_approve(1000, 1699));
    CHECK(vt_may_approve(1000, 1700));
    CHECK(!vt_may_approve(1000, 999));             /* typed before the dialog existed */
    CHECK(!vt_may_approve(1000, 0));
    CHECK(vt_may_approve(0xffffff00u, 0x00000400u)); /* tick counter wrap */
}

static void test_queue(void) {
    static vq_queue q;
    CHECK(vq_peek(&q) == NULL);
    CHECK(vq_push_message(&q, (const uint8_t *)"one", 3));
    CHECK(vq_push_message(&q, (const uint8_t *)"two2", 4));
    CHECK(vq_peek(&q) && vq_peek(&q)->len == 3 && !memcmp(vq_peek(&q)->data, "one", 3));
    vq_pop(&q);
    CHECK(vq_peek(&q) && vq_peek(&q)->len == 4);
    vq_pop(&q);
    CHECK(!vq_push_message(&q, (const uint8_t *)"", 0));

    uint8_t *big = malloc(VC_MAX_MESSAGE + 1);
    memset(big, 'a', VC_MAX_MESSAGE + 1);
    CHECK(!vq_push_message(&q, big, VC_MAX_MESSAGE + 1)); /* over 4 MiB */
    CHECK(!vq_push_message(&q, big, (size_t)-1));
    int n = 0;
    while (n < 100 && vq_push_message(&q, big, VC_MAX_MESSAGE)) n++;
    CHECK(n == 4); /* 16 MiB in total */
    vq_clear(&q);

    n = 0;
    while (n < 100000 && vq_push_message(&q, (const uint8_t *)"m", 1)) n++;
    CHECK(n == VC_MAX_QUEUED_MESSAGES);
    vq_push_control(&q, VESSEL_WIN_READY);
    vq_push_control(&q, VESSEL_WIN_READY);
    vq_push_control(&q, VESSEL_WIN_CLOSED); /* must survive a full queue */
    vq_push_control(&q, VESSEL_WIN_CLOSED);
    int messages = 0, ready = 0, closed = 0, last = 0;
    while (vq_peek(&q)) {
        last = vq_peek(&q)->kind;
        messages += last == VESSEL_WIN_MESSAGE;
        ready += last == VESSEL_WIN_READY;
        closed += last == VESSEL_WIN_CLOSED;
        vq_pop(&q);
    }
    CHECK(messages == VC_MAX_QUEUED_MESSAGES && ready == 1 && closed == 1 && last == VESSEL_WIN_CLOSED);
    /* wraps around the ring many times */
    for (int i = 0; i < 2000; i++) {
        uint8_t b = (uint8_t)i;
        CHECK(vq_push_message(&q, &b, 1) && vq_peek(&q)->data[0] == b);
        vq_pop(&q);
    }
    vq_clear(&q);
    free(big);
}

int main(void) {
    test_json();
    test_json_list();
    test_changes();
    test_origin();
    test_text();
    test_queue();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
