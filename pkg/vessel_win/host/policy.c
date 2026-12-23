/* Which URLs are the app, which go to the browser, which are refused. Unsure means no. */
#include <string.h>

#include "core.h"

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static bool starts(const char *s, const char *prefix) {
    while (*prefix)
        if (lower(*s++) != *prefix++) return false;
    return true;
}

/* Printable ASCII without spaces or quotes. WebView2 hands us URLs already encoded. */
static bool clean(const char *url) {
    size_t n = 0;
    for (; url[n]; n++) {
        unsigned char c = (unsigned char)url[n];
        if (c <= 0x20 || c >= 0x7f || c == '"' || n >= 8192) return false;
    }
    return n > 0;
}

bool vp_origin(const char *url, char out[VC_ORIGIN_CAP]) {
    out[0] = 0;
    if (!url) return false;
    const char *scheme;
    int standard_port;
    if (starts(url, "https://")) { scheme = "https://"; standard_port = 443; }
    else if (starts(url, "http://")) { scheme = "http://"; standard_port = 80; }
    else return false;
    const char *a = url + strlen(scheme);
    const char *end = a + strcspn(a, "/?#");
    size_t n = strlen(scheme);
    memcpy(out, scheme, n);

    const char *p = a;
    bool ipv6 = p < end && *p == '[';
    if (ipv6) {
        out[n++] = *p++;
        while (p < end && *p != ']' && n < 280) {
            char c = lower(*p++);
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == ':' || c == '.')) goto bad;
            out[n++] = c;
        }
        if (p >= end || *p != ']') goto bad;
        out[n++] = *p++;
    } else {
        while (p < end && *p != ':' && n < 280) {
            char c = lower(*p++);
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '.' || c == '-' || c == '_')) goto bad;
            out[n++] = c;
        }
        if (p == a || (p < end && *p != ':')) goto bad;
    }
    if (p < end) {
        if (*p++ != ':' || p == end) goto bad;
        long port = 0;
        while (p < end) {
            if (*p < '0' || *p > '9') goto bad;
            port = port * 10 + (*p++ - '0');
            if (port > 65535) goto bad;
        }
        if (port == 0) goto bad;
        if (port != standard_port) {
            char digits[6];
            int d = 0;
            while (port) { digits[d++] = (char)('0' + port % 10); port /= 10; }
            out[n++] = ':';
            while (d) out[n++] = digits[--d];
        }
    }
    out[n] = 0;
    return true;
bad:
    out[0] = 0;
    return false;
}

bool vp_is_origin(const char *url, const char *app_origin) {
    char o[VC_ORIGIN_CAP];
    return app_origin && *app_origin && vp_origin(url, o) && strcmp(o, app_origin) == 0;
}

vp_decision vp_navigate(const char *app_origin, const char *url, bool user_initiated) {
    if (vp_is_origin(url, app_origin)) return VP_ALLOW;
    char o[VC_ORIGIN_CAP];
    /* vp_origin also refuses user:password@ and non-http schemes */
    if (user_initiated && url && clean(url) && vp_origin(url, o)) return VP_EXTERNAL;
    return VP_BLOCK;
}

bool vp_dev_url(const char *url) {
    static const char *const hosts[] = {"http://127.0.0.1:", "http://localhost:", "http://[::1]:"};
    if (!url || !clean(url)) return false;
    for (int i = 0; i < 3; i++) {
        size_t n = strlen(hosts[i]);
        if (strncmp(url, hosts[i], n)) continue;
        const char *p = url + n;
        long port = 0;
        for (; *p >= '0' && *p <= '9' && port <= 65535; p++) port = port * 10 + (*p - '0');
        return port > 0 && port <= 65535 && (*p == 0 || *p == '/');
    }
    return false;
}

bool vp_frame_allowed(const char *app_origin, const char *url) {
    return url && (!strcmp(url, "about:blank") || !strcmp(url, "about:srcdoc") ||
                   vp_is_origin(url, app_origin));
}
