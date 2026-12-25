#pragma once
/* RGB565 framebuffer renderer for SPI TFT panels with anti-aliased TrueType text (Inter, embedded). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Colour tokens, mirrored from web/style.css so the panel and the web app share one look.
 * Both palettes are tuned for a transmissive TFT read outdoors: full-contrast text, no dim greys. */
typedef struct {
	uint16_t bg, card, card2, line, text, muted, accent, accent_text, ok, warn, danger, info;
	uint16_t fan, auger, igniter;   /* status tile fills */
	bool light;
} pf_gfx_theme;

typedef struct {
	int w, h;        /* framebuffer */
	int ox, oy;      /* origin: everything drawn is shifted by this, so a bezel can hide the left/top */
	int vw, vh;      /* visible area used for layout (panels hide a few px under the bezel) */
	uint16_t *px;    /* w*h, big-endian RGB565 as the ILI9341 expects (byte-swapped on little-endian hosts) */
	pf_gfx_theme th;
} pf_gfx;

typedef enum { PF_FONT_REGULAR = 0, PF_FONT_SEMIBOLD = 1 } pf_font;

#define PF_RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

int  pf_gfx_init(pf_gfx *g, int w, int h);
void pf_gfx_free(pf_gfx *g);
/* "dark" (default) or "light" (high-contrast, best in direct sun). */
void pf_gfx_set_theme(pf_gfx *g, const char *name);
void pf_gfx_clear(pf_gfx *g, uint16_t c);
void pf_gfx_rect(pf_gfx *g, int x, int y, int w, int h, uint16_t c);
/* filled rectangle with rounded corners of radius r */
void pf_gfx_rrect(pf_gfx *g, int x, int y, int w, int h, int r, uint16_t c);
void pf_gfx_frame(pf_gfx *g, int x, int y, int w, int h, uint16_t c);
/* anti-aliased line segment with the given thickness in pixels */
void pf_gfx_line(pf_gfx *g, double x0, double y0, double x1, double y1, double thick, uint16_t c);
/* Bluetooth rune, 8 x 12 px with its top-left at (x, y) */
void pf_gfx_bt_rune(pf_gfx *g, int x, int y, uint16_t c);
/* four signal bars (0..4 lit), 15 x 13 px with the top-left at (x, y) */
void pf_gfx_signal(pf_gfx *g, int x, int y, int bars, uint16_t on, uint16_t off);
/* compact vertical battery icon, 8 x 13 px with the top-left at (x, y); pct < 0 draws empty */
void pf_gfx_battery(pf_gfx *g, int x, int y, int pct, uint16_t fill, uint16_t frame);
void pf_gfx_disc(pf_gfx *g, int cx, int cy, int r, uint16_t c);
/* anti-aliased ring segment: radii [r_in, r_out], angles in degrees clockwise from 3 o'clock */
void pf_gfx_arc(pf_gfx *g, int cx, int cy, int r_in, int r_out, double a0, double a1, uint16_t c);
/* horizontal bar 0..1 */
void pf_gfx_bar(pf_gfx *g, int x, int y, int w, int h, double frac, uint16_t fg, uint16_t bg);

/* Text. `px` is the font size in pixels (cap height ~0.73 px); y is the TOP of the line box, and
 * pf_gfx_line_height() gives the box height so callers can stack lines. UTF-8 in; the embedded
 * subset covers ASCII plus ° · – → •. Returns the advance width. */
int  pf_gfx_text(pf_gfx *g, pf_font f, int px, int x, int y, const char *s, uint16_t c);
int  pf_gfx_text_width(pf_font f, int px, const char *s);
/* How wide a reading of this shape could possibly be: the same string with every digit replaced by
 * the widest one. Digits differ in width, so fitting a live reading to a space by measuring the
 * digits actually on screen puts the test right at a boundary the next reading crosses, and the
 * number visibly changes size as the grill warms through it. Measure this instead and every reading
 * of the same length is drawn at the same size. */
int  pf_gfx_number_width(pf_font f, int px, const char *s);
int  pf_gfx_line_height(pf_font f, int px);
int  pf_gfx_ascent(pf_font f, int px);
/* Exact painted vertical bounds of s relative to text y: top_off is the first lit row, vis_h is height. */
void pf_gfx_text_vbounds(pf_font f, int px, const char *s, int *top_off, int *vis_h);
void pf_gfx_text_center(pf_gfx *g, pf_font f, int px, int cx, int y, const char *s, uint16_t c);
void pf_gfx_text_right(pf_gfx *g, pf_font f, int px, int rx, int y, const char *s, uint16_t c);
/* Write as binary PPM (for tests / previews). */
int  pf_gfx_write_ppm(const pf_gfx *g, const char *path);
