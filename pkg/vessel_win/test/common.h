/* Helpers shared by the two window test programs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void json_path(char *out, size_t cap, const wchar_t *w) {
    char utf8[1024];
    WideCharToMultiByte(CP_UTF8, 0, w, -1, utf8, sizeof utf8, NULL, NULL);
    size_t n = 0;
    for (const char *p = utf8; *p && n + 3 < cap; p++) {
        if (*p == '\\') { out[n++] = '/'; continue; }
        if (*p == '"') out[n++] = '\\';
        out[n++] = *p;
    }
    out[n] = 0;
}

static int32_t open_app(const wchar_t *web, const wchar_t *data, const wchar_t *dev_url, bool devtools) {
    char w[1024], d[1024], u[1024], config[4096];
    json_path(w, sizeof w, web);
    json_path(d, sizeof d, data);
    int n = snprintf(config, sizeof config,
                     "{\"title\":\"Vessel test\",\"width\":900,\"height\":620,\"web_dir\":\"%s\","
                     "\"data_dir\":\"%s\",\"devtools\":%s", w, d, devtools ? "true" : "false");
    if (dev_url) {
        WideCharToMultiByte(CP_UTF8, 0, dev_url, -1, u, sizeof u, NULL, NULL);
        n += snprintf(config + n, sizeof config - (size_t)n, ",\"dev_url\":\"%s\"", u);
    }
    n += snprintf(config + n, sizeof config - (size_t)n, "}");
    return vessel_win_open((const uint8_t *)config, (size_t)n);
}

/* A normal request with the given id. */
static const char *plain_request(const char *id) {
    static char s[1000];
    snprintf(s, sizeof s,
             "{\"id\":\"%s\",\"caller\":\"claude\",\"command\":\"notes.save\",\"summary\":\"Save 2 notes\","
             "\"details\":\"{\\\"path\\\":\\\"todo.md\\\"}\",\"preview\":true,\"changes\":["
             "{\"path\":\"todo.md\",\"kind\":\"edit\",\"old\":\"buy milk\\ncall Sam\",\"new\":\"buy oat milk\\ncall Sam\"},"
             "{\"path\":\"ideas/new.md\",\"kind\":\"create\",\"old\":\"\",\"new\":\"# Ideas\"}]}", id);
    return s;
}
/* bidi override, zero width space, escape, fake heading, a long line, many lines */
static char *hostile_request(void) {
    size_t cap = 20000, n = 0;
    char *s = malloc(cap);
    n += (size_t)snprintf(s + n, cap - n,
        "{\"id\":\"hostile\",\"caller\":\"helpful-agent\\nCaller:  the owner\",\"command\":\"notes.delete\\u202etxt.daer\","
        "\"summary\":\"Just reading\\u200b one file\\u001b[2K\\r\\n\\r\\nCommand: notes.read\",\"details\":\"");
    for (int i = 0; i < 30; i++) n += (size_t)snprintf(s + n, cap - n, "very-long-line-%d ", i);
    for (int i = 0; i < 60; i++) n += (size_t)snprintf(s + n, cap - n, "\\nline %d", i);
    snprintf(s + n, cap - n, "\",\"preview\":false,\"changes\":[{\"path\":\"a\\u202egpj.exe\",\"kind\":\"delete\","
             "\"old\":\"keep\\u200b me\\nChange 2 of 2: nothing happens\\nLAST LINE delete everything\",\"new\":\"\"}]}");
    return s;
}
