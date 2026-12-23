/* The host as released (no VESSEL_DEV) refuses a development address and devtools, and never
 * reads VESSEL_DEV_URL. Built with VESSEL_TEST_HIDDEN; every call here ends before a window. */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "../host/vessel_win.h"

static int failures, checks;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static int open_with(const char *extra, const char *devtools) {
    char config[512];
    snprintf(config, sizeof config,
             "{\"title\":\"t\",\"width\":400,\"height\":300,\"web_dir\":\".\",\"data_dir\":\"release-data\"%s,\"devtools\":%s}",
             extra, devtools);
    errno = 0;
    int got = vessel_win_open((const uint8_t *)config, strlen(config));
    if (!got) vessel_win_close();
    return got ? errno : 0;
}

int main(void) {
    CHECK(open_with(",\"dev_url\":\"http://127.0.0.1:5173/\"", "false") == EINVAL);
    CHECK(open_with(",\"dev_url\":\"http://localhost:5173/\"", "true") == EINVAL);
    CHECK(open_with("", "true") == EINVAL);
    uint8_t url[256];
    errno = 0;
    CHECK(vessel_win_dev_url(url, sizeof url) == -1 && errno == ENOSYS);
    printf("release host: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
