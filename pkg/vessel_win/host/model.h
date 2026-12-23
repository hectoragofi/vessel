/* What the approval window shows, with no window and no Win32: the sentence, the line diff,
 * folding and wrapping. Internal. All strings are UTF-8. */
#ifndef VESSEL_MODEL_H
#define VESSEL_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core.h"

/* Around every code such as <U+202E> that stands for a hidden character, so it can be drawn
 * differently from the same letters typed by the caller. Neither byte can come from input. */
#define VM_CODE_ON '\x01'
#define VM_CODE_OFF '\x02'

typedef enum {
    VM_GAP,   /* empty line between parts */
    VM_HEAD,  /* a file: what happens to it, and its path */
    VM_SAME,
    VM_ADD,
    VM_DEL,
    VM_FOLD,  /* unchanged lines that are folded away; vm_open shows them */
    VM_NOTE,  /* a remark by Vessel */
    VM_LABEL, /* the heading of what the caller sent */
    VM_ARG,   /* command, arguments and so on, as sent */
} vm_type;

typedef struct {
    vm_type type;
    bool first;        /* first visual row of its line (a long line wraps over several) */
    bool destructive;  /* a header of a deleted file */
    uint32_t number;   /* line number (old for removed lines); for VM_FOLD the lines hidden */
    const char *key;   /* VM_HEAD: what happens; VM_ARG: the field's name. Vessel's own words */
    const char *text;  /* not NUL-terminated */
    size_t len;
} vm_row;

typedef struct {
    const char *caller, *command, *summary, *details;
    const vt_change *changes;
    size_t count;
    bool preview, page; /* page: the app's own page is asking, not an agent */
    bool bare;          /* the files only, without what the caller sent: the history window */
} vm_input;

typedef struct vm vm;

/* NULL on failure or for a kind of change we don't know. Copies all it needs. */
vm *vm_build(const vm_input *in);
void vm_free(vm *m);

const char *vm_sentence(const vm *m);
const char *vm_note(const vm *m);      /* what Vessel can and can't vouch for */
const char *vm_action(const vm *m);    /* the label of the approving button */
bool vm_preview(const vm *m);
bool vm_destructive(const vm *m);      /* a file will be deleted */

/* Lays the lines out in visual rows of at most cols character cells. Cheap if unchanged.
 * Returns false only when out of memory. */
bool vm_wrap(vm *m, unsigned cols);
size_t vm_count(const vm *m);          /* visual rows */
bool vm_get(const vm *m, size_t i, vm_row *out);
bool vm_open(vm *m, size_t i);         /* opens the fold at row i; true if one was there */
size_t vm_files(const vm *m);
size_t vm_file_row(const vm *m, size_t file); /* the row of its header */
/* What a screen reader says for row i: plain text, NUL-terminated, cut to cap. */
void vm_spoken(const vm *m, size_t i, char *out, size_t cap);

/* ---- words for the history window. Hidden characters are marked with VM_CODE_ON/OFF, and a
 * name that isn't a plain word is quoted. ---- */
typedef struct { const char *path, *kind; } vm_file;
/* The agent behind "agent:<name>". */
void vm_who(const char *caller, char *out, size_t cap);
/* "Changed ideas.md and created plan.md"; more = files not listed. */
void vm_did(const vm_file *files, size_t count, size_t more, char *out, size_t cap);
/* One path, quoted and cut in the middle like those in vm_did. */
void vm_path(const char *path, char *out, size_t cap);

#endif
