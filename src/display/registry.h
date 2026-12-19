#pragma once
#include "pifire/display.h"
#include <stddef.h>

/* Instantiate settings.modules.display ("none" today; SPI/OLED drivers plug in here). */
int  pf_display_init(void);
void pf_display_shutdown(void);
/* Called ~2 Hz from the services thread with the status JSON the UI receives. */
void pf_display_tick(const char *status_json);
void pf_display_text(const char *msg);
/* Render the current ILI9341 screen as a 24-bit BMP image (caller frees).
 * orient: NULL/"auto" (matches settings.display.rotation), "landscape" (320x240), or "portrait" (240x320). */
unsigned char *pf_display_render_bmp(size_t *out_len, const char *orient);
const pf_display_ops *pf_display_none(void);
const pf_display_ops *pf_display_ili9341(void);
