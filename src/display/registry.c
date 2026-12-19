#define _GNU_SOURCE
#include "display/registry.h"
#include "core/cmdq.h"
#include "core/env.h"
#include "core/log.h"
#include "core/settings.h"
#include "core/status.h"
#include "core/util.h"
#include "display/gfx.h"
#include "display/screens.h"
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "display"

static const pf_display_ops *g_ops;
static void *g_inst;
static pf_env g_env;

/* ---- none ---- */
static void *none_create(const char *cfg, const pf_env *env) { (void)cfg; (void)env; return (void *)1; }
static void none_destroy(void *self) { (void)self; }
static void none_status(void *self, const char *json) { (void)self; (void)json; }
static void none_text(void *self, const char *msg) { (void)self; (void)msg; }
static pf_key none_poll(void *self) { (void)self; return PF_KEY_NONE; }
static const pf_display_ops none_ops = { .abi = PF_DISPLAY_ABI, .id = "none", .name = "None", .create = none_create, .destroy = none_destroy, .status = none_status, .text = none_text, .poll_input = none_poll };
const pf_display_ops *pf_display_none(void) { return &none_ops; }

static const pf_display_ops *find(const char *id)
{
	if (!id || !*id || !strcmp(id, "none")) return &none_ops;
	if (!strcmp(id, "ili9341e") || !strcmp(id, "ili9341")) return pf_display_ili9341();
	/* out-of-tree drivers: /usr/lib/pifire/display/<id>.so exporting pf_display_export */
	char path[256];
	snprintf(path, sizeof path, "/usr/lib/pifire/display/%s.so", id);
	void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	if (!h) { LOGW(TAG, "display '%s' not available (%s); using none", id, dlerror()); return &none_ops; }
	const pf_display_ops *(*fn)(void) = (const pf_display_ops * (*)(void))dlsym(h, "pf_display_export");
	const pf_display_ops *ops = fn ? fn() : NULL;
	if (!ops || ops->abi != PF_DISPLAY_ABI) { LOGE(TAG, "%s: bad or missing pf_display_export", path); dlclose(h); return &none_ops; }
	return ops;
}

int pf_display_init(void)
{
	char id[32];
	pf_set_str("modules.display", id, sizeof id, "none");
	g_ops = find(id);
	pf_env_init(&g_env, "display");
	cJSON *cfg = pf_set_dup("display");
	cJSON *pins = pf_set_dup("platform.devices");
	if (!cfg) cfg = cJSON_CreateObject();
	if (pins) cJSON_AddItemToObject(cfg, "devices", pins);
	cJSON_AddBoolToObject(cfg, "encoder", strcmp(id, "ili9341") != 0);
	char *js = cJSON_PrintUnformatted(cfg);
	cJSON_Delete(cfg);
	g_inst = g_ops->create(js, &g_env);
	free(js);
	if (!g_inst) { LOGW(TAG, "display '%s' failed to initialise; using none", g_ops->id); g_ops = &none_ops; g_inst = none_create("", &g_env); }
	if (strcmp(g_ops->id, "none")) LOGI(TAG, "display: %s", g_ops->name);
	return 0;
}

void pf_display_shutdown(void)
{
	if (g_ops && g_inst) g_ops->destroy(g_inst);
	g_inst = NULL;
}

void pf_display_tick(const char *status_json)
{
	if (!g_ops || !g_inst) return;
	g_ops->status(g_inst, status_json);
	pf_key k = g_ops->poll_input(g_inst);
	if (k == PF_KEY_LONG_ENTER) pf_cmd_simple(PF_CMD_STOP);
	/* UP/DOWN/ENTER are for a future on-device menu; a long press is always the e-stop */
}

void pf_display_text(const char *msg)
{
	if (g_ops && g_inst) g_ops->text(g_inst, msg);
}

static void put_le16(unsigned char *p, uint16_t v)
{
	p[0] = (unsigned char)(v & 0xFF);
	p[1] = (unsigned char)((v >> 8) & 0xFF);
}

static void put_le32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)(v & 0xFF);
	p[1] = (unsigned char)((v >> 8) & 0xFF);
	p[2] = (unsigned char)((v >> 16) & 0xFF);
	p[3] = (unsigned char)((v >> 24) & 0xFF);
}

unsigned char *pf_display_render_bmp(size_t *out_len, const char *orient)
{
	if (out_len) *out_len = 0;

	cJSON *d = pf_set_dup("display");
	int rot = pf_json_int(d, "rotation", 90);
	int ml = pf_json_int(d, "margin_left", 0);
	int mr = pf_json_int(d, "margin_right", 0);
	int mt = pf_json_int(d, "margin_top", 0);
	int mb = pf_json_int(d, "margin_bottom", 0);
	char theme[16];
	pf_strlcpy(theme, pf_json_str(d, "theme", "dark"), sizeof theme);
	cJSON_Delete(d);

	bool landscape;
	if (orient && !strcmp(orient, "landscape")) landscape = true;
	else if (orient && !strcmp(orient, "portrait")) landscape = false;
	else landscape = (rot == 90 || rot == 270);

	int w = landscape ? 320 : 240;
	int h = landscape ? 240 : 320;
	if (ml < 0 || ml > PF_MARGIN_MAX) ml = 0;
	if (mr < 0 || mr > PF_MARGIN_MAX) mr = 0;
	if (mt < 0 || mt > PF_MARGIN_MAX) mt = 0;
	if (mb < 0 || mb > PF_MARGIN_MAX) mb = 0;

	pf_gfx fb;
	if (pf_gfx_init(&fb, w, h) != 0) return NULL;
	if (w - ml - mr > 64 && h - mt - mb > 64) {
		fb.ox = ml;
		fb.oy = mt;
		fb.vw = w - ml - mr;
		fb.vh = h - mt - mb;
	}
	pf_gfx_set_theme(&fb, !strcmp(theme, "light") ? "light" : "dark");

	pf_status st;
	pf_status_get(&st);
	cJSON *sj = pf_status_to_json(&st, pf_settings_units());

	pf_ui_state ui = { 0 };
	pf_nav_reset(&ui);
	unsigned tick = (unsigned)(pf_now() * 2.0);
	ui.tick = tick;
	ui.blink = (tick & 1u) != 0;

	pf_screens_render(&fb, sj, &ui);
	cJSON_Delete(sj);

	/* Both 320*3 (960) and 240*3 (720) are multiples of 4, so zero BMP row padding is needed. */
	size_t img_bytes = (size_t)w * (size_t)h * 3;
	size_t total = 54 + img_bytes;
	unsigned char *buf = malloc(total);
	if (!buf) { pf_gfx_free(&fb); return NULL; }

	memset(buf, 0, 54);
	/* BITMAPFILEHEADER (14 bytes) */
	buf[0] = 'B'; buf[1] = 'M';
	put_le32(buf + 2, (uint32_t)total);
	put_le32(buf + 10, 54);
	/* BITMAPINFOHEADER (40 bytes) */
	put_le32(buf + 14, 40);
	put_le32(buf + 18, (uint32_t)w);
	put_le32(buf + 22, (uint32_t)(-h)); /* top-down DIB */
	put_le16(buf + 26, 1);              /* planes */
	put_le16(buf + 28, 24);             /* 24-bit BGR */
	put_le32(buf + 34, (uint32_t)img_bytes);

	unsigned char *dst = buf + 54;
	size_t n = (size_t)w * (size_t)h;
	for (size_t i = 0; i < n; i++) {
		/* pf_gfx stores big-endian RGB565 (byte-swapped on little-endian hosts). */
		uint16_t p = fb.px[i];
		uint16_t v = (uint16_t)((p >> 8) | (p << 8));
		uint8_t r = (uint8_t)((v >> 8) & 0xF8); r |= (uint8_t)(r >> 5);
		uint8_t g = (uint8_t)((v >> 3) & 0xFC); g |= (uint8_t)(g >> 6);
		uint8_t b = (uint8_t)((v << 3) & 0xF8); b |= (uint8_t)(b >> 5);
		*dst++ = b;
		*dst++ = g;
		*dst++ = r;
	}

	pf_gfx_free(&fb);
	if (out_len) *out_len = total;
	return buf;
}
