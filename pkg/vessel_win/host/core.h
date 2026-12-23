/* Pure logic with no window and no Win32, so it can be tested anywhere. Internal. */
#ifndef VESSEL_CORE_H
#define VESSEL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VC_MAX_MESSAGE ((size_t)4 * 1024 * 1024)
#define VC_MAX_QUEUED_MESSAGES 256
#define VC_MAX_QUEUED_BYTES ((size_t)16 * 1024 * 1024)
#define VC_MAX_CONFIG ((size_t)64 * 1024)
#define VC_ARM_MS 700
#define VC_MAX_ASK ((size_t)16 * 1024 * 1024)       /* one approval request */
#define VC_MAX_ASK_TOTAL ((size_t)32 * 1024 * 1024) /* all unanswered ones together */
#define VC_MAX_ASKS 17                              /* one shown and 16 waiting */
#define VC_MAX_CHANGES 1000
#define VC_MAX_ID 128
#define VC_ORIGIN_CAP 300

/* ---- json.c: a strict parser for one flat object with a known set of keys ---- */
/* VJ_OBJECTS is an array of flat objects: one level, no deeper. */
typedef enum { VJ_STRING, VJ_INT, VJ_BOOL, VJ_OBJECTS } vj_type;
typedef struct vj_field {
    const char *key;
    vj_type type;
    bool required;
    /* results */
    bool present;
    char *str; /* NUL-terminated, never contains NUL; freed by vj_free */
    size_t len;
    int64_t num;
    bool boolean;
    /* VJ_OBJECTS: the keys of each object, the most objects, and the results:
     * rows[i * width + k] is key k of object i */
    const struct vj_field *item;
    size_t width, max;
    struct vj_field *rows;
    size_t count;
} vj_field;
/* true only if the whole input is one object whose keys are all known, unique and typed
 * right, and every required key is there. On false nothing needs freeing. */
bool vj_parse(const uint8_t *src, size_t len, vj_field *fields, size_t count);
void vj_free(vj_field *fields, size_t count);

/* ---- policy.c: origins and navigation ---- */
/* Writes "scheme://host[:port]" in canonical form. Only http and https; anything odd fails. */
bool vp_origin(const char *url, char out[VC_ORIGIN_CAP]);
bool vp_is_origin(const char *url, const char *app_origin);
typedef enum { VP_ALLOW, VP_EXTERNAL, VP_BLOCK } vp_decision;
/* Top-level navigation or new window. EXTERNAL = open in the default browser. */
vp_decision vp_navigate(const char *app_origin, const char *url, bool user_initiated);
bool vp_frame_allowed(const char *app_origin, const char *url);
/* The only address a development build may load: http on this PC, with the port written out. */
bool vp_dev_url(const char *url);

/* ---- text.c: UTF-8 and the approval text ---- */
bool vt_utf8_valid(const uint8_t *s, size_t len);
bool vt_is_hidden(uint32_t cp);
typedef struct { const char *path, *kind, *before, *after; } vt_change;
/* The read-only box of the approval window (UTF-8, CRLF). Inputs must be valid UTF-8.
 * malloc'd; NULL on failure or for a kind of change we don't know. */
char *vt_approval_text(const char *caller, const char *command, const char *summary,
                       const char *details, const vt_change *changes, size_t count);
/* {"id":...,"approved":...}, malloc'd. */
char *vt_answer_json(const char *id, bool approved);
/* true if a click made at msg_time may approve a dialog armed at armed_time (ms ticks). */
bool vt_may_approve(uint32_t armed_time, uint32_t msg_time);

/* ---- queue.c ---- */
typedef struct { uint8_t *data; size_t len; int32_t kind; } vq_event;
typedef struct {
    /* messages plus at most one pending CLOSED and one pending READY */
    vq_event ring[VC_MAX_QUEUED_MESSAGES + 2];
    size_t head, count, messages, bytes;
    bool has_closed, has_ready;
} vq_queue;
bool vq_push_message(vq_queue *q, const uint8_t *data, size_t len); /* false = dropped */
void vq_push_control(vq_queue *q, int32_t kind);                    /* never dropped */
const vq_event *vq_peek(const vq_queue *q);
void vq_pop(vq_queue *q);
void vq_clear(vq_queue *q);

#endif
