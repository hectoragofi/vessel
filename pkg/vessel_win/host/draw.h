/* Flat drawing for the approval window with plain GDI: colours, fonts, rounded boxes, buttons
 * and the rows of the change list. Internal. */
#ifndef VESSEL_DRAW_H
#define VESSEL_DRAW_H

#include <windows.h>

#include "model.h"

/* The colours of the notes app, light and dark; system colours in high contrast. */
typedef struct {
    COLORREF window, paper, raised, ink, quiet, line, hover, accent, primary, on_primary;
    COLORREF warn, warn_fill;
    COLORREF add_fill, add_sign, del_fill, del_sign, danger, on_danger;
    COLORREF fold_fill, code_fill;
    bool dark, contrast;
} vd_palette;

typedef struct {
    HFONT title, heading, body, strong, note, note_strong, mono, mono_strong;
    int cell;  /* width of one monospace character */
    int row;   /* height of a row of the list */
    int gutter;
    UINT dpi;
} vd_fonts;

#define VD(v, dpi) MulDiv((v), (int)(dpi), 96)

/* theme: 0 follow Windows, 1 light, 2 dark, 3 high contrast (tests) */
void vd_palette_load(vd_palette *p, int theme);
void vd_fonts_load(vd_fonts *f, UINT dpi);
void vd_fonts_free(vd_fonts *f);

void vd_fill(HDC dc, const RECT *r, COLORREF colour);
/* A rounded box with smooth corners on a background of colour behind. edge 0 = no border. */
void vd_box(HDC dc, const RECT *r, int radius, COLORREF behind, COLORREF fill, COLORREF border, int edge);
void vd_text(HDC dc, const RECT *r, const char *utf8, HFONT font, COLORREF colour, UINT format);

typedef enum { VD_PLAIN, VD_PRIMARY, VD_DANGER, VD_LINK, VD_PREVIOUS, VD_NEXT } vd_button_kind;
void vd_button(HDC dc, const vd_palette *p, const vd_fonts *f, const RECT *r, const wchar_t *label,
               vd_button_kind kind, COLORREF behind, bool disabled, bool pressed, bool ring);

void vd_row(HDC dc, const vd_palette *p, const vd_fonts *f, const RECT *r, const vm_row *row, bool focused);

/* Words with marked codes (see model.h), wrapped to at most `lines` lines and cut with an
 * ellipsis. Each word is drawn by itself, so right-to-left names can't reorder the rest. Returns
 * how many lines they took. */
int vd_marked(HDC dc, const vd_palette *p, const RECT *r, const char *utf8, HFONT font,
               COLORREF colour, int line, int lines);

#endif
