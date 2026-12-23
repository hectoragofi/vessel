/* The bounded event queue. Messages can be dropped, CLOSED and READY cannot. */
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "vessel_win.h"

#define SLOTS (VC_MAX_QUEUED_MESSAGES + 2)

static void append(vq_queue *q, vq_event e) {
    q->ring[(q->head + q->count++) % SLOTS] = e;
}

bool vq_push_message(vq_queue *q, const uint8_t *data, size_t len) {
    if (!len || len > VC_MAX_MESSAGE || q->messages >= VC_MAX_QUEUED_MESSAGES ||
        len > VC_MAX_QUEUED_BYTES - q->bytes)
        return false;
    uint8_t *copy = malloc(len);
    if (!copy) return false;
    memcpy(copy, data, len);
    append(q, (vq_event){copy, len, VESSEL_WIN_MESSAGE});
    q->messages++;
    q->bytes += len;
    return true;
}

void vq_push_control(vq_queue *q, int32_t kind) {
    bool *pending = kind == VESSEL_WIN_CLOSED ? &q->has_closed : &q->has_ready;
    if (*pending) return;
    *pending = true;
    append(q, (vq_event){NULL, 0, kind});
}

const vq_event *vq_peek(const vq_queue *q) {
    return q->count ? &q->ring[q->head] : NULL;
}

void vq_pop(vq_queue *q) {
    if (!q->count) return;
    vq_event *e = &q->ring[q->head];
    if (e->kind == VESSEL_WIN_MESSAGE) {
        q->messages--;
        q->bytes -= e->len;
    } else if (e->kind == VESSEL_WIN_CLOSED) q->has_closed = false;
    else q->has_ready = false;
    free(e->data);
    *e = (vq_event){0};
    q->head = (q->head + 1) % SLOTS;
    q->count--;
}

void vq_clear(vq_queue *q) {
    while (q->count) vq_pop(q);
}
