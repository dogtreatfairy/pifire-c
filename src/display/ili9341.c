/* ILI9341 320x240 SPI TFT with a KY-040 rotary encoder for an on-device menu.
 * Pins: platform.devices.display {dc, led, rst}, SPI0 CE per settings.display.spi_device,
 * encoder: platform.devices.input {up_clk, down_dt, enter_sw}.
 *
 * Input follows the original PiFire display (pyky040): CLK/DT pulled down, the switch pulled UP and
 * active-low (the KY-040 shorts it to ground), quadrature decoded from edge events on both lines,
 * 250 ms switch debounce, and every input handled immediately - not on the display tick.
 * Behaviour: click = menu; turning while holding = target picker (click to confirm); the menu closes
 * after 5 s without input; while stopped the screen goes dark after settings.display.backlight_timeout_s
 * and a click brings it back straight into the menu; a long press (>= 1.5 s) is an emergency stop. */
#define _GNU_SOURCE
#include "core/cmdq.h"
#include "core/log.h"
#include "core/settings.h"
#include "core/util.h"
#include "display/gfx.h"
#include "display/registry.h"
#include "display/screens.h"
#include "features/pellets.h"
#include "features/alarms.h"
#include "probes/ble/bluez.h"
#include "probes/probes.h"
#include "hal/gpio.h"
#include "hal/spi.h"
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TAG "ili9341"
#define SPI_CHUNK 4096
#define MENU_TIMEOUT_S 5.0
#define LONG_PRESS_S 1.5
#define SW_DEBOUNCE_S 0.06
#define DOUBLE_CLICK_S 0.45   /* two presses this close on the main screen open the menu */
#define FOCUS_HOLD_S 6.0      /* the focus ring stays this long after the last turn */

typedef struct {
	const pf_env *env;
	int chipfd, spi;
	pf_gpio_line *dc, *rst, *led;
	pf_gpio_line *clk, *dt, *sw;
	int rotation, margin_right, margin_bottom, margin_left, margin_top;
	bool bgr, encoder;
	unsigned cfg_gen;        /* settings generation the panel was last configured from */
	pf_gfx fb;
	pf_ui_state ui;
	cJSON *status;
	pthread_mutex_t mu;
	pthread_t tid;
	atomic_bool run;
	atomic_bool estop;              /* long press seen: reported to the daemon through poll_input */
	double last_activity, backlight_timeout;
	double splash_until;   /* the start-up screen shows until then */
	bool backlight_on;
	unsigned last_hash;
	char theme[8];
	/* set-point picker acceleration (as the original: 3 quick turns -> x4, 7 -> x6) */
	int spin_count; double spin_last_t;
} tft_t;

/* ---------------- low level ---------------- */

static void cmd(tft_t *t, uint8_t c) { pf_gpio_set(t->dc, false); pf_spi_xfer(t->spi, &c, NULL, 1); }
static void data(tft_t *t, const uint8_t *d, size_t n)
{
	pf_gpio_set(t->dc, true);
	for (size_t off = 0; off < n; off += SPI_CHUNK) pf_spi_xfer(t->spi, d + off, NULL, n - off > SPI_CHUNK ? SPI_CHUNK : n - off);
}
static void cmd1(tft_t *t, uint8_t c, uint8_t v) { cmd(t, c); data(t, &v, 1); }
static void cmdn(tft_t *t, uint8_t c, const uint8_t *v, size_t n) { cmd(t, c); data(t, v, n); }

static void init_panel(tft_t *t)
{
	if (t->rst) { pf_gpio_set(t->rst, true); pf_sleep_ms(5); pf_gpio_set(t->rst, false); pf_sleep_ms(20); pf_gpio_set(t->rst, true); pf_sleep_ms(150); }
	cmd(t, 0x01); pf_sleep_ms(150);                                  /* SWRESET */
	cmdn(t, 0xEF, (const uint8_t[]){ 0x03, 0x80, 0x02 }, 3);
	cmdn(t, 0xCF, (const uint8_t[]){ 0x00, 0xC1, 0x30 }, 3);         /* power control B */
	cmdn(t, 0xED, (const uint8_t[]){ 0x64, 0x03, 0x12, 0x81 }, 4);   /* power on sequence */
	cmdn(t, 0xE8, (const uint8_t[]){ 0x85, 0x00, 0x78 }, 3);         /* driver timing A */
	cmdn(t, 0xCB, (const uint8_t[]){ 0x39, 0x2C, 0x00, 0x34, 0x02 }, 5); /* power control A */
	cmd1(t, 0xF7, 0x20);                                              /* pump ratio */
	cmdn(t, 0xEA, (const uint8_t[]){ 0x00, 0x00 }, 2);               /* driver timing B */
	cmd1(t, 0xC0, 0x23);                                              /* power control 1 */
	cmd1(t, 0xC1, 0x10);                                              /* power control 2 */
	cmdn(t, 0xC5, (const uint8_t[]){ 0x3E, 0x28 }, 2);               /* VCOM 1 */
	cmd1(t, 0xC7, 0x86);                                              /* VCOM 2 */
	static const uint8_t madctl[4] = { 0x40, 0x20, 0x80, 0xE0 };      /* 0, 90, 180, 270 degrees (MX/MV/MY) */
	cmd1(t, 0x36, (uint8_t)(madctl[(t->rotation / 90) & 3] | (t->bgr ? 0x08 : 0x00)));
	cmd1(t, 0x3A, 0x55);                                              /* 16 bpp */
	cmdn(t, 0xB1, (const uint8_t[]){ 0x00, 0x18 }, 2);               /* frame rate */
	cmdn(t, 0xB6, (const uint8_t[]){ 0x08, 0x82, 0x27 }, 3);         /* display function */
	cmd1(t, 0xF2, 0x00);                                              /* 3 gamma off */
	cmd1(t, 0x26, 0x01);                                              /* gamma curve 1 */
	cmdn(t, 0xE0, (const uint8_t[]){ 0x0F, 0x31, 0x2B, 0x0C, 0x0E, 0x08, 0x4E, 0xF1, 0x37, 0x07, 0x10, 0x03, 0x0E, 0x09, 0x00 }, 15);
	cmdn(t, 0xE1, (const uint8_t[]){ 0x00, 0x0E, 0x14, 0x03, 0x11, 0x07, 0x31, 0xC1, 0x48, 0x08, 0x0F, 0x0C, 0x31, 0x36, 0x0F }, 15);
	cmd(t, 0x11); pf_sleep_ms(120);                                  /* sleep out */
	cmd(t, 0x29);                                                     /* display on */
}

static void push_frame(tft_t *t)
{
	uint16_t w = (uint16_t)t->fb.w, h = (uint16_t)t->fb.h;
	uint8_t ca[4] = { 0, 0, (uint8_t)((w - 1) >> 8), (uint8_t)((w - 1) & 0xFF) };
	uint8_t pa[4] = { 0, 0, (uint8_t)((h - 1) >> 8), (uint8_t)((h - 1) & 0xFF) };
	cmdn(t, 0x2A, ca, 4);
	cmdn(t, 0x2B, pa, 4);
	cmd(t, 0x2C);
	data(t, (const uint8_t *)t->fb.px, (size_t)w * h * 2);
}

static void backlight(tft_t *t, bool on)
{
	if (t->led) pf_gpio_set(t->led, on);
	cmd(t, on ? 0x29 : 0x28);   /* display on / off: no ghost image behind a dark backlight */
	t->backlight_on = on;
	if (on) t->last_hash = 0;   /* force a full redraw on wake */
}

static void apply_theme(tft_t *t) { pf_gfx_set_theme(&t->fb, !strcmp(t->theme, "light") ? "light" : "dark"); }

static unsigned hash_fb(const pf_gfx *g)
{
	unsigned h = 2166136261u;
	const unsigned char *p = (const unsigned char *)g->px;
	for (size_t i = 0, n = (size_t)g->w * g->h * 2; i < n; i += 7) { h ^= p[i]; h *= 16777619u; }
	return h;
}

/* caller holds t->mu */
static void apply_margins(tft_t *t);
static void margins_open(tft_t *t);
static void margins_live(tft_t *t);
static void margins_save(tft_t *t);
static void margins_revert(tft_t *t);

static void redraw(tft_t *t)
{
	apply_theme(t);
	if (pf_nav_screen(&t->ui) == PF_SCR_MESSAGE && pf_now() > t->ui.message_until) pf_nav_reset(&t->ui);
	if (!t->backlight_on) return;   /* asleep: nothing to draw */
	pf_screens_render(&t->fb, t->status, &t->ui);
	unsigned h = hash_fb(&t->fb);
	if (h != t->last_hash) { t->last_hash = h; push_frame(t); }
}

/* ---------------- keys (caller holds t->mu) ---------------- */

/* ---------------- navigation ---------------- */

static void open_menu(tft_t *t)
{
	pf_nav_reset(&t->ui);
	pf_nav_push(&t->ui, PF_SCR_LIST, PF_LIST_ROOT);
}

static void show_message(tft_t *t, const char *msg, double secs)
{
	pf_strlcpy(t->ui.message, msg, sizeof t->ui.message);
	t->ui.message_until = pf_now() + secs;
	pf_nav_reset(&t->ui);
	pf_nav_push(&t->ui, PF_SCR_MESSAGE, 0);
}

static double temp_step(const tft_t *t, bool *celsius)
{
	const char *units = pf_json_str(t->status, "units", "F");
	bool c = units[0] == 'C';
	if (celsius) *celsius = c;
	return c ? 2 : 5;
}

static void open_temp(tft_t *t, pf_action act, const char *title, const char *button, double value)
{
	bool c = false;
	temp_step(t, &c);
	bool is_pit = act == PF_ACT_HOLD || act == PF_ACT_STARTUP_HOLD;
	double lo = is_pit ? pf_set_num("safety.min_target", c ? 70 : 160) : (c ? 35 : 100);
	double hi = is_pit ? pf_set_num("safety.max_target", c ? 290 : 550) : (c ? 150 : 300);
	if (value < lo) value = lo;
	if (value > hi) value = hi;
	t->ui.temp_value = round(value);
	t->ui.temp_action = act;
	t->ui.temp_kind = 0;
	t->ui.temp_focus = 0;
	/* open ready to edit: the knob changes the temperature straight away, one press accepts it and
	 * moves to the action button, so a double press starts at whatever is on screen */
	t->ui.temp_editing = true;
	pf_strlcpy(t->ui.temp_title, title, sizeof t->ui.temp_title);
	pf_strlcpy(t->ui.temp_button, button, sizeof t->ui.temp_button);
	pf_nav_push(&t->ui, PF_SCR_TEMP, 0);
}

static void open_timer(tft_t *t)
{
	t->ui.temp_value = 30;
	t->ui.temp_action = PF_ACT_TIMER;
	t->ui.temp_kind = 1;
	t->ui.temp_focus = 0;
	t->ui.temp_editing = true;
	pf_strlcpy(t->ui.temp_title, "TIMER", sizeof t->ui.temp_title);
	pf_strlcpy(t->ui.temp_button, "Start", sizeof t->ui.temp_button);
	pf_nav_push(&t->ui, PF_SCR_TEMP, 0);
}

/* Smoke's P-mode, P0 to P9: one step a click, clamped at the ends rather than wrapping, because
 * P9 to P0 in one click is a different cook. */
static void open_pmode(tft_t *t)
{
	int pm = pf_set_int("cycle_data.PMode", 2);
	t->ui.temp_value = pm < 0 ? 0 : pm > 9 ? 9 : pm;
	t->ui.temp_action = PF_ACT_PMODE;
	t->ui.temp_kind = 2;
	t->ui.temp_focus = 0;
	t->ui.temp_editing = true;
	pf_strlcpy(t->ui.temp_title, "P-MODE", sizeof t->ui.temp_title);
	pf_strlcpy(t->ui.temp_button, "Set", sizeof t->ui.temp_button);
	pf_nav_push(&t->ui, PF_SCR_TEMP, 0);
}

static void open_thickness(tft_t *t, double default_mm)
{
	bool cel = false;
	temp_step(t, &cel);
	const cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItem(t->status, "probes"), t->ui.probe_idx);
	double cur = p ? pf_json_num((cJSON *)p, "thickness", 0) : 0;
	double val = cur > 0 ? cur : (cel ? round((default_mm / 10.0) * 2.0) / 2.0 : round((default_mm / 25.4) * 4.0) / 4.0);
	double lo = cel ? 1.0 : 0.5, hi = cel ? 15.0 : 6.0;
	if (val < lo) val = lo;
	if (val > hi) val = hi;
	t->ui.temp_value = val;
	t->ui.temp_action = PF_ACT_PROBE_THICK;
	t->ui.temp_kind = 3;
	t->ui.temp_focus = 0;
	t->ui.temp_editing = true;
	pf_strlcpy(t->ui.temp_title, "CUT THICKNESS", sizeof t->ui.temp_title);
	pf_strlcpy(t->ui.temp_button, "Set", sizeof t->ui.temp_button);
	pf_nav_push(&t->ui, PF_SCR_TEMP, 0);
}

static void open_confirm(tft_t *t, pf_action act, const char *text, const char *yes, bool danger)
{
	t->ui.confirm_action = act;
	t->ui.confirm_focus = 0;   /* Cancel: a stray press never triggers the action */
	t->ui.confirm_danger = danger;
	pf_strlcpy(t->ui.confirm_text, text, sizeof t->ui.confirm_text);
	pf_strlcpy(t->ui.confirm_yes, yes, sizeof t->ui.confirm_yes);
	pf_nav_push(&t->ui, PF_SCR_CONFIRM, 0);
}

static void spin_temp(tft_t *t, int dir, double now)
{
	bool c = false;
	bool is_pit = t->ui.temp_action == PF_ACT_HOLD || t->ui.temp_action == PF_ACT_STARTUP_HOLD;
	double step = temp_step(t, &c);
	double lo = is_pit ? pf_set_num("safety.min_target", c ? 70 : 160) : (c ? 35 : 100);
	double hi = is_pit ? pf_set_num("safety.max_target", c ? 290 : 550) : (c ? 150 : 300);
	if (t->ui.temp_kind == 2) {   /* P-mode: ten values, one a click however fast it is spun */
		t->ui.temp_value += dir;
		if (t->ui.temp_value < 0) t->ui.temp_value = 0;
		if (t->ui.temp_value > 9) t->ui.temp_value = 9;
		return;
	}
	if (t->ui.temp_kind == 3) {   /* Cut thickness: 0.25 in or 0.5 cm steps, clamped */
		double th_step = c ? 0.5 : 0.25, th_lo = c ? 1.0 : 0.5, th_hi = c ? 15.0 : 6.0;
		t->ui.temp_value += dir * th_step;
		if (t->ui.temp_value < th_lo) t->ui.temp_value = th_lo;
		if (t->ui.temp_value > th_hi) t->ui.temp_value = th_hi;
		t->ui.temp_value = round(t->ui.temp_value / th_step) * th_step;
		return;
	}
	if (t->ui.temp_kind == 1) { step = 1; lo = 1; hi = 600; }   /* minutes: one a click, faster when spun */
	if (now - t->spin_last_t < 0.5) t->spin_count++; else t->spin_count = 0;
	t->spin_last_t = now;
	if (t->spin_count >= 7) step *= t->ui.temp_kind == 1 ? 10 : 6; else if (t->spin_count >= 3) step *= t->ui.temp_kind == 1 ? 5 : 4;
	t->ui.temp_value += dir * step;
	if (t->ui.temp_kind == 1) { if (t->ui.temp_value > hi) t->ui.temp_value = hi; if (t->ui.temp_value < lo) t->ui.temp_value = lo; }
	else { if (t->ui.temp_value > hi) t->ui.temp_value = lo; if (t->ui.temp_value < lo) t->ui.temp_value = hi; }
	t->ui.temp_value = round(t->ui.temp_value);
}

/* ---------------- Bluetooth pairing from the panel ---------------- */

/* the ports each make exposes, matching share/manifest.json */
static const char *const BT_PORTS[][3] = {
	{ "BT_Probe", "BT_Ambient", NULL },   /* chefiq */
	{ "BT_Tip", "BT_Ambient", NULL },     /* meater */
	{ "BT0", "BT1", NULL },               /* ibbq: the first two channels */
};

static void bt_begin_scan(tft_t *t, int kind)
{
	if (kind < 0 || kind >= PF_BT_KIND_COUNT) return;
	pf_strlcpy(t->ui.bt_kind, PF_BT_KINDS[kind].module, sizeof t->ui.bt_kind);
	pf_strlcpy(t->ui.bt_label, PF_BT_KINDS[kind].label, sizeof t->ui.bt_label);
	t->ui.bt_n = 0;
	t->ui.bt_scanning = true;
	pf_ble_scan_start(8);
	pf_nav_push(&t->ui, PF_SCR_BTSCAN, 0);
}

/* caller holds t->mu */
static void bt_collect(tft_t *t)
{
	cJSON *found = NULL;
	if (!t->ui.bt_scanning || !pf_ble_scan_take(&found)) return;
	t->ui.bt_scanning = false;
	t->ui.bt_n = 0;
	cJSON *f;
	cJSON_ArrayForEach(f, found) {
		if (t->ui.bt_n >= PF_BT_MAX) break;
		if (strcmp(pf_json_str(f, "kind", ""), t->ui.bt_kind)) continue;   /* only this make */
		const char *addr = pf_json_str(f, "address", "");
		if (!addr[0]) continue;
		pf_bt_found *b = &t->ui.bt[t->ui.bt_n++];
		pf_strlcpy(b->name, pf_json_str(f, "name", addr), sizeof b->name);
		pf_strlcpy(b->addr, addr, sizeof b->addr);
		b->bars = pf_signal_bars((int)pf_json_num(f, "rssi", 0));
		b->mine = true;
	}
	cJSON_Delete(found);
	if (pf_nav_top(&t->ui)) pf_nav_top(&t->ui)->index = 0;
}

/* Add the probe to settings the way the web pairing flow does: one device with its ports, and one
 * probe per port, the ambient sensor hidden from the home screens. */
static void bt_add(tft_t *t, int idx)
{
	if (idx < 0 || idx >= t->ui.bt_n) return;
	int kind = 0;
	for (int i = 0; i < PF_BT_KIND_COUNT; i++) if (!strcmp(PF_BT_KINDS[i].module, t->ui.bt_kind)) kind = i;

	cJSON *root = pf_settings_lock();
	cJSON *map = pf_json_path(root, "probe_settings.probe_map");
	cJSON *devs = cJSON_GetObjectItem(map, "probe_devices");
	cJSON *infos = cJSON_GetObjectItem(map, "probe_info");
	if (!devs || !infos) { pf_settings_unlock(); show_message(t, "Cannot add probe", 4); return; }

	/* a device name nothing else is using, and the next free BTn probe name */
	char dev[32];
	for (int n = 1; n < 100; n++) {
		snprintf(dev, sizeof dev, "%.16s%d", t->ui.bt_kind, n % 1000);
		bool taken = false;
		cJSON *d;
		cJSON_ArrayForEach(d, devs) if (!strcasecmp(pf_json_str(d, "device", ""), dev)) taken = true;
		if (!taken) break;
	}
	int bt = 1;
	for (; bt < 100; bt++) {
		char want[12];
		snprintf(want, sizeof want, "BT%d", bt % 1000);
		bool taken = false;
		cJSON *pi;
		cJSON_ArrayForEach(pi, infos) if (!strcasecmp(pf_json_str(pi, "name", ""), want)) taken = true;
		if (!taken) break;
	}

	cJSON *d = cJSON_CreateObject();
	cJSON_AddStringToObject(d, "device", dev);
	cJSON_AddStringToObject(d, "module", t->ui.bt_kind);
	cJSON *ports = cJSON_AddArrayToObject(d, "ports");
	for (int i = 0; BT_PORTS[kind][i]; i++) cJSON_AddItemToArray(ports, cJSON_CreateString(BT_PORTS[kind][i]));
	cJSON *cfg = cJSON_AddObjectToObject(d, "config");
	cJSON_AddStringToObject(cfg, "hardware_id", t->ui.bt[idx].addr);
	cJSON_AddBoolToObject(cfg, "transient", true);
	cJSON_AddItemToArray(devs, d);

	for (int i = 0; BT_PORTS[kind][i]; i++) {
		bool ambient = strcasestr(BT_PORTS[kind][i], "Ambient") != NULL;
		char name[40], label[40];
		snprintf(name, sizeof name, ambient ? "BT%d Ambient" : "BT%d", bt % 1000);
		/* the port index is one digit in practice; bound the name so the pair always fits */
		snprintf(label, sizeof label, "%.*s%d", (int)sizeof label - 12, dev, i + 1);
		cJSON *pi = cJSON_CreateObject();
		cJSON_AddStringToObject(pi, "type", "Food");
		cJSON_AddStringToObject(pi, "label", label);
		cJSON_AddStringToObject(pi, "name", name);
		cJSON_AddStringToObject(pi, "profile", "TWPS00");
		cJSON_AddStringToObject(pi, "device", dev);
		cJSON_AddStringToObject(pi, "port", BT_PORTS[kind][i]);
		cJSON_AddBoolToObject(pi, "enabled", true);
		cJSON_AddBoolToObject(pi, "show_on_home", !ambient);
		cJSON_AddItemToArray(infos, pi);
	}
	pf_settings_unlock();
	pf_settings_save();
	pf_cmd c = { .type = PF_CMD_PROBES_CHANGED };
	pf_cmdq_push(&c);
	char msg[64];
	snprintf(msg, sizeof msg, "BT%d added", bt % 1000);
	show_message(t, msg, 3);
}

/* Switch every probe of one Bluetooth device on or off. The ambient sibling follows its probe,
 * because the two are one piece of hardware. */
static void bt_set_enabled(tft_t *t, const char *device, bool on)
{
	cJSON *root = pf_settings_lock();
	cJSON *infos = pf_json_path(root, "probe_settings.probe_map.probe_info"), *pi;
	int changed = 0;
	cJSON_ArrayForEach(pi, infos) {
		if (strcmp(pf_json_str(pi, "device", ""), device)) continue;
		cJSON *e = cJSON_GetObjectItem(pi, "enabled");
		if (e) cJSON_ReplaceItemInObject(pi, "enabled", on ? cJSON_CreateTrue() : cJSON_CreateFalse());
		else cJSON_AddBoolToObject(pi, "enabled", on);
		changed++;
	}
	pf_settings_unlock();
	if (!changed) return;
	pf_settings_save();
	pf_cmd c = { .type = PF_CMD_PROBES_CHANGED };
	pf_cmdq_push(&c);
	LOGI(TAG, "%s %s from the panel", device, on ? "enabled" : "disabled");
}

static void bt_remove(tft_t *t, const char *device)
{
	cJSON *root = pf_settings_lock();
	cJSON *map = pf_json_path(root, "probe_settings.probe_map");
	cJSON *devs = cJSON_GetObjectItem(map, "probe_devices");
	cJSON *infos = cJSON_GetObjectItem(map, "probe_info");
	for (int i = cJSON_GetArraySize(infos) - 1; i >= 0; i--)
		if (!strcmp(pf_json_str(cJSON_GetArrayItem(infos, i), "device", ""), device)) cJSON_DeleteItemFromArray(infos, i);
	for (int i = cJSON_GetArraySize(devs) - 1; i >= 0; i--)
		if (!strcmp(pf_json_str(cJSON_GetArrayItem(devs, i), "device", ""), device)) cJSON_DeleteItemFromArray(devs, i);
	pf_settings_unlock();
	pf_settings_save();
	pf_cmd c = { .type = PF_CMD_PROBES_CHANGED };
	pf_cmdq_push(&c);
	char msg[64];
	snprintf(msg, sizeof msg, "%.24s removed", device);
	show_message(t, msg, 3);
}

/* ---------------- acting on a menu row ---------------- */

static void do_action(tft_t *t, pf_action act, int arg)
{
	pf_cmd c = { 0 };
	const char *mode = pf_json_str(t->status, "mode", "Stop");
	switch (act) {
	case PF_ACT_BACK:
		pf_nav_pop(&t->ui);
		return;
	case PF_ACT_LIST:
		pf_nav_push(&t->ui, PF_SCR_LIST, arg);
		return;
	case PF_ACT_NETINFO:
		pf_nav_push(&t->ui, PF_SCR_NETINFO, 0);
		return;
	case PF_ACT_MARGINS:
		margins_open(t);
		return;
	case PF_ACT_THEME: {
		char th[16];
		pf_set_str("display.theme", th, sizeof th, "dark");
		bool light = th[0] == 'l';
		char patch[48], err[120];
		snprintf(patch, sizeof patch, "{\"theme\":\"%s\"}", light ? "dark" : "light");
		if (pf_settings_patch("display", patch, err, sizeof err) == 0) {
			pf_strlcpy(t->theme, light ? "dark" : "light", sizeof t->theme);
			t->cfg_gen = pf_settings_generation();
			t->last_hash = 0;
		}
		return;
	}
	case PF_ACT_COLOUR: {
		/* Written as a real JSON boolean, which is the whole story behind this setting never
		 * having worked from the web app: a select wrote it as an empty string and the daemon read
		 * that as false, so BGR could not be switched on however many times it was saved. */
		bool bgr = !pf_set_bool("display.bgr", false);
		char patch[40], err[120];
		snprintf(patch, sizeof patch, "{\"bgr\":%s}", bgr ? "true" : "false");
		if (pf_settings_patch("display", patch, err, sizeof err) == 0) {
			static const uint8_t madctl[4] = { 0x40, 0x20, 0x80, 0xE0 };
			t->bgr = bgr;
			cmd1(t, 0x36, (uint8_t)(madctl[(t->rotation / 90) & 3] | (t->bgr ? 0x08 : 0x00)));
			t->cfg_gen = pf_settings_generation();
			t->last_hash = 0;   /* the pixels are the same; what the panel makes of them is not */
			LOGI(TAG, "colour order set to %s from the panel", bgr ? "BGR" : "RGB");
		} else {
			LOGW(TAG, "could not save the colour order: %s", err);
		}
		return;
	}
	case PF_ACT_MANUAL:
		t->ui.manual_focus = 0;
		pf_nav_push(&t->ui, PF_SCR_MANUAL, 0);
		return;

	case PF_ACT_STARTUP:
		c.type = PF_CMD_MODE; c.mode = PF_MODE_STARTUP; pf_cmdq_push(&c); break;
	case PF_ACT_STARTUP_HOLD:
		/* the target is remembered and applied when startup finishes */
		open_temp(t, PF_ACT_STARTUP_HOLD, "STARTUP TO HOLD", "Startup",
		          pf_json_num(t->status, "setpoint", 0) > 0 ? pf_json_num(t->status, "setpoint", 0) : pf_set_num("startup.start_to_mode.primary_setpoint", 225));
		return;
	case PF_ACT_STARTUP_SMOKE:
		c.type = PF_CMD_MODE; c.mode = PF_MODE_SMOKE; pf_cmdq_push(&c); break;
	case PF_ACT_HOLD:
		open_temp(t, PF_ACT_HOLD, "HOLD", "Start",
		          pf_json_num(t->status, "setpoint", 0) > 0 ? pf_json_num(t->status, "setpoint", 0) : pf_set_num("startup.start_to_mode.primary_setpoint", 225));
		return;
	case PF_ACT_SMOKE:
		open_confirm(t, PF_ACT_SMOKE, "Switch to Smoke Mode?", "Start", false);
		return;
	case PF_ACT_MONITOR:
		c.type = PF_CMD_MODE; c.mode = PF_MODE_MONITOR; pf_cmdq_push(&c); break;
	case PF_ACT_END_COOK:
		c.type = PF_CMD_MODE; c.mode = PF_MODE_SHUTDOWN; pf_cmdq_push(&c); break;
	case PF_ACT_STOP: case PF_ACT_CLEAR_ERROR:
		c.type = PF_CMD_STOP; pf_cmdq_push(&c); break;
	case PF_ACT_ESTOP:
		open_confirm(t, PF_ACT_STOP, "Emergency Stop?", "Stop", true);
		return;

	case PF_ACT_PROBE_TARGET: {
		/* a probe, from its card or the Probe Target list: as on the phone, no target opens the
		 * picker and a target opens what can be done with it */
		const cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItem(t->status, "probes"), arg);
		if (!p) return;
		t->ui.probe_idx = arg;
		pf_strlcpy(t->ui.temp_probe, pf_json_str((cJSON *)p, "label", ""), sizeof t->ui.temp_probe);
		pf_nav_push(&t->ui, PF_SCR_LIST, pf_json_num((cJSON *)p, "target", 0) > 0 ? PF_LIST_PROBE_ACT : PF_LIST_MEAT);
		return;
	}
	case PF_ACT_PROBE_PICK:
		pf_nav_push(&t->ui, PF_SCR_LIST, PF_LIST_MEAT);
		return;
	case PF_ACT_PROBE_CUSTOM: {
		const cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItem(t->status, "probes"), t->ui.probe_idx);
		bool cel = false;
		temp_step(t, &cel);
		double cur = p ? pf_json_num((cJSON *)p, "target", 0) : 0;
		open_temp(t, PF_ACT_PROBE_TARGET, "PROBE TARGET", "Save", cur > 0 ? cur : (cel ? 95 : 203));
		return;
	}
	case PF_ACT_PROBE_CLEAR:
		c.type = PF_CMD_NOTIFY_TARGET; c.num = 0;
		pf_strlcpy(c.str, t->ui.temp_probe, sizeof c.str);
		pf_cmdq_push(&c);
		show_message(t, "Target cleared", 2);
		return;
	case PF_ACT_MEAT:
		t->ui.meat_idx = arg;
		pf_nav_push(&t->ui, PF_SCR_LIST, PF_LIST_DONE);
		return;
	case PF_ACT_DONE: {
		int m = t->ui.meat_idx >= 0 && t->ui.meat_idx < PF_MEAT_COUNT ? t->ui.meat_idx : 0;
		if (arg < 0 || arg >= PF_MEATS[m].n) return;
		t->ui.done_idx = arg;
		open_thickness(t, PF_MEATS[m].d[arg].thick_mm > 0 ? PF_MEATS[m].d[arg].thick_mm : 32.0);
		return;
	}
	case PF_ACT_TIMER:
		open_timer(t);
		return;
	case PF_ACT_TIMER_CHANGE: {
		/* the selector, loaded with what is left; Start replaces the running timer */
		open_timer(t);
		double left = pf_json_num(t->status, "timer.remaining", 0);
		if (left > 0) t->ui.temp_value = ceil(left / 60.0);
		return;
	}
	case PF_ACT_TIMER_CANCEL:
		c.type = PF_CMD_TIMER_CANCEL; pf_cmdq_push(&c);
		show_message(t, "Timer cancelled", 2);
		return;
	case PF_ACT_RECIPE_NEXT:
		c.type = PF_CMD_RECIPE_NEXT; pf_cmdq_push(&c); break;
	case PF_ACT_RECIPE_SKIP:
		open_confirm(t, PF_ACT_RECIPE_SKIP, "Skip to Next Step?", "Skip", false);
		return;
	case PF_ACT_RECIPE_BACK:
		open_confirm(t, PF_ACT_RECIPE_BACK, "Previous Step?", "Back", false);
		return;
	case PF_ACT_RECIPE_EXIT:
		open_confirm(t, PF_ACT_RECIPE_EXIT, "Exit Recipe? Mode is kept.", "Exit", true);
		return;
	case PF_ACT_STOP_GRILL:
		open_confirm(t, PF_ACT_STOP, "All Outputs Off?", "Stop", true);
		return;
	case PF_ACT_HOPPER_FULL:
		open_confirm(t, PF_ACT_HOPPER_FULL, "Set Hopper Full?", "Set", false);
		return;
	case PF_ACT_HOPPER_EMPTY:
		open_confirm(t, PF_ACT_HOPPER_EMPTY, "Set Hopper Empty?", "Set", false);
		return;
	case PF_ACT_BT_SCAN:
		bt_begin_scan(t, arg);
		return;
	case PF_ACT_BT_TOGGLE: {
		pf_bt_device devs[PF_BT_DEV_MAX];
		int nd = pf_bt_devices(t->status, devs, PF_BT_DEV_MAX);
		if (arg < 0 || arg >= nd) return;
		bt_set_enabled(t, devs[arg].device, !devs[arg].enabled);
		return;   /* stay on the list so several can be switched in a row */
	}
	case PF_ACT_BT_DELETE: {
		pf_bt_device devs[PF_BT_DEV_MAX];
		int nd = pf_bt_devices(t->status, devs, PF_BT_DEV_MAX);
		if (arg < 0 || arg >= nd) return;
		pf_strlcpy(t->ui.bt_label, devs[arg].device, sizeof t->ui.bt_label);
		char q[44];
		snprintf(q, sizeof q, "Remove %.22s?", devs[arg].name);
		open_confirm(t, PF_ACT_BT_DELETE, q, "Remove", true);
		return;
	}
	case PF_ACT_BT_ADD: {
		if (arg < 0 || arg >= t->ui.bt_n) return;
		char q[44];
		snprintf(q, sizeof q, "Connect %.24s?", t->ui.bt[arg].name);
		t->ui.confirm_focus = 0;
		open_confirm(t, PF_ACT_BT_ADD, q, "Connect", false);
		pf_nav_top(&t->ui)->index = arg;   /* remember which one was chosen */
		return;
	}

	case PF_ACT_RESTART: case PF_ACT_POWEROFF:
		open_confirm(t, act, act == PF_ACT_RESTART ? "Restart Controller?" : "Shut Down Controller?",
		             act == PF_ACT_RESTART ? "Restart" : "Shut Down", true);
		return;
	default:
		(void)mode;
		return;
	}
	pf_nav_reset(&t->ui);
}

/* the action button on the temperature selector */
static void temp_confirm(tft_t *t)
{
	pf_cmd c = { 0 };
	switch (t->ui.temp_action) {
	case PF_ACT_STARTUP_HOLD:
		/* from Stop this routes through Startup and lands in Hold at the chosen target */
		c.type = PF_CMD_MODE; c.mode = PF_MODE_HOLD; c.num = t->ui.temp_value; pf_cmdq_push(&c);
		break;
	case PF_ACT_HOLD: {
		const char *m = pf_json_str(t->status, "mode", "");
		if (!strcmp(m, "Hold") || !strcmp(m, "Startup") || !strcmp(m, "Relight")) { c.type = PF_CMD_SETPOINT; c.num = t->ui.temp_value; }
		else { c.type = PF_CMD_MODE; c.mode = PF_MODE_HOLD; c.num = t->ui.temp_value; }
		pf_cmdq_push(&c);
		break;
	}
	case PF_ACT_PROBE_TARGET:
		c.type = PF_CMD_NOTIFY_TARGET; c.num = t->ui.temp_value;
		pf_strlcpy(c.str, t->ui.temp_probe, sizeof c.str);
		pf_cmdq_push(&c);
		break;
	case PF_ACT_PROBE_THICK: {
		int m = t->ui.meat_idx >= 0 && t->ui.meat_idx < PF_MEAT_COUNT ? t->ui.meat_idx : 0;
		int arg = t->ui.done_idx >= 0 && t->ui.done_idx < PF_MEATS[m].n ? t->ui.done_idx : 0;
		bool cel = false;
		temp_step(t, &cel);
		double to_f = PF_MEATS[m].d[arg].to_f;
		double target_u = cel ? round((to_f - 32) * 5 / 9) : to_f;
		c.type = PF_CMD_NOTIFY_TARGET;
		c.num = target_u;
		c.flag = PF_MEATS[m].d[arg].carry_f > 0;
		c.thickness = t->ui.temp_value;
		c.num2 = PF_MEATS[m].d[arg].carry_f > 0 ? target_u : 0;
		pf_strlcpy(c.str, t->ui.temp_probe, sizeof c.str);
		pf_strlcpy(c.meat, PF_MEATS[m].name, sizeof c.meat);
		pf_strlcpy(c.done, PF_MEATS[m].d[arg].name, sizeof c.done);
		pf_cmdq_push(&c);
		{
			cJSON *patch = cJSON_CreateObject(), *ps = cJSON_AddObjectToObject(patch, "probe_steps"), *arr = cJSON_AddArrayToObject(ps, t->ui.temp_probe);
			for (int k = 0; k < 3 && PF_MEATS[m].d[arg].step[k]; k++) {
				cJSON *st = cJSON_CreateObject();
				double f = PF_MEATS[m].d[arg].step_f[k];
				cJSON_AddStringToObject(st, "name", PF_MEATS[m].d[arg].step[k]);
				cJSON_AddNumberToObject(st, "temp", cel ? round((f - 32) * 5 / 9) : f);
				cJSON_AddItemToArray(arr, st);
			}
			char *txt = cJSON_PrintUnformatted(patch);
			char err[120];
			if (txt && pf_settings_patch("notify", txt, err, sizeof err)) LOGW(TAG, "could not set the step alerts: %s", err);
			free(txt);
			cJSON_Delete(patch);
		}
		char msg[64];
		snprintf(msg, sizeof msg, "%s %s: %.0f\xC2\xB0", PF_MEATS[m].name, PF_MEATS[m].d[arg].name, c.num);
		show_message(t, msg, 2);
		pf_nav_reset(&t->ui);
		return;
	}
	case PF_ACT_TIMER:
		c.type = PF_CMD_TIMER_START; c.num = t->ui.temp_value * 60; c.aux = 0;
		pf_cmdq_push(&c);
		break;
	case PF_ACT_PMODE: {
		/* the same setting the app's P-mode picker writes, and the same word to the control loop
		 * that the app's save sends: without it the loop kept the old pause until something else
		 * reloaded the settings. It takes the new one at its next auger cycle. */
		char patch[32], err[120], msg[24];
		int pm = (int)t->ui.temp_value;
		snprintf(patch, sizeof patch, "{\"PMode\":%d}", pm);
		if (pf_settings_patch("cycle_data", patch, err, sizeof err) == 0) {
			pf_cmd_simple(PF_CMD_SETTINGS_CHANGED);
			snprintf(msg, sizeof msg, "P-Mode %d", pm);
			show_message(t, msg, 2);
		}
		else { LOGW(TAG, "could not set P-mode: %s", err); show_message(t, "Save Failed", 3); }
		return;
	}
	default: break;
	}
	pf_nav_reset(&t->ui);
}

static void confirm_yes(tft_t *t)
{
	pf_action act = t->ui.confirm_action;
	if (act == PF_ACT_HOPPER_FULL || act == PF_ACT_HOPPER_EMPTY) {
		pf_pellets_calibrate(act == PF_ACT_HOPPER_FULL);
		show_message(t, act == PF_ACT_HOPPER_FULL ? "Hopper set full" : "Hopper set empty", 2);
		return;
	}
	if (act == PF_ACT_RESTART || act == PF_ACT_POWEROFF) {
		bool reboot = act == PF_ACT_RESTART;
		pf_cmd c = { .type = PF_CMD_STOP };
		pf_cmdq_push(&c);
		show_message(t, reboot ? "Restarting..." : "Shutting down...", 30);
		LOGW(TAG, "%s requested from the panel", reboot ? "restart" : "power off");
		redraw(t);
		pf_sleep_ms(400);
		pf_system_power(reboot);   /* the simulator never loads this driver */
		return;
	}
	if (act == PF_ACT_RECIPE_SKIP || act == PF_ACT_RECIPE_BACK || act == PF_ACT_RECIPE_EXIT) {
		pf_cmd c = { .type = act == PF_ACT_RECIPE_SKIP ? PF_CMD_RECIPE_SKIP : act == PF_ACT_RECIPE_BACK ? PF_CMD_RECIPE_BACK : PF_CMD_RECIPE_STOP };
		pf_cmdq_push(&c);
		pf_nav_reset(&t->ui);
		return;
	}
	if (act == PF_ACT_BT_ADD) { int i = pf_nav_top(&t->ui) ? pf_nav_top(&t->ui)->index : 0; pf_nav_pop(&t->ui); bt_add(t, i); return; }
	if (act == PF_ACT_BT_DELETE) { pf_nav_pop(&t->ui); bt_remove(t, t->ui.bt_label); return; }
	pf_nav_pop(&t->ui);
	do_action(t, act, 0);
}

static void manual_press(tft_t *t)
{
	static const char *const outs[3] = { "auger", "fan", "igniter" };
	static const char *const keys[3] = { "outputs.auger", "outputs.fan", "outputs.igniter" };
	int f = t->ui.manual_focus;
	if (f >= 0 && f < 3) {
		pf_cmd c = { .type = PF_CMD_MANUAL_OUTPUT, .flag = !pf_json_bool(t->status, keys[f], false) };
		pf_strlcpy(c.str, outs[f], sizeof c.str);
		pf_cmdq_push(&c);
		return;
	}
	/* Exit: everything this screen switched on goes off again */
	for (int i = 0; i < 3; i++) {
		pf_cmd c = { .type = PF_CMD_MANUAL_OUTPUT, .flag = false };
		pf_strlcpy(c.str, outs[i], sizeof c.str);
		pf_cmdq_push(&c);
	}
	pf_nav_pop(&t->ui);
}

/* ---------------- keys ---------------- */

/* Push the edited margins into the framebuffer so the next redraw shows them. Nothing is written to
 * settings here: the knob is for looking, Save is for keeping. */
static void margins_live(tft_t *t)
{
	t->margin_top = t->ui.margin[PF_EDGE_TOP];
	t->margin_right = t->ui.margin[PF_EDGE_RIGHT];
	t->margin_bottom = t->ui.margin[PF_EDGE_BOTTOM];
	t->margin_left = t->ui.margin[PF_EDGE_LEFT];
	apply_margins(t);
	t->last_hash = 0;
}

static void margins_open(tft_t *t)
{
	t->ui.margin[PF_EDGE_TOP] = t->margin_top;
	t->ui.margin[PF_EDGE_RIGHT] = t->margin_right;
	t->ui.margin[PF_EDGE_BOTTOM] = t->margin_bottom;
	t->ui.margin[PF_EDGE_LEFT] = t->margin_left;
	t->ui.margin_focus = 0;
	t->ui.margin_editing = false;
	t->ui.margin_dirty = false;
	pf_nav_push(&t->ui, PF_SCR_MARGINS, 0);
}

/* Leaving without saving puts the screen back the way it was, so an experiment costs nothing. */
static void margins_revert(tft_t *t)
{
	if (!t->ui.margin_dirty) return;
	cJSON *d = pf_set_dup("display");
	if (d) {
		t->ui.margin[PF_EDGE_TOP] = pf_json_int(d, "margin_top", 0);
		t->ui.margin[PF_EDGE_RIGHT] = pf_json_int(d, "margin_right", 16);
		t->ui.margin[PF_EDGE_BOTTOM] = pf_json_int(d, "margin_bottom", 0);
		t->ui.margin[PF_EDGE_LEFT] = pf_json_int(d, "margin_left", 0);
		cJSON_Delete(d);
		margins_live(t);
	}
	t->ui.margin_dirty = false;
}

static void margins_save(tft_t *t)
{
	char patch[160], err[120];
	snprintf(patch, sizeof patch, "{\"margin_top\":%d,\"margin_right\":%d,\"margin_bottom\":%d,\"margin_left\":%d}",
	         t->ui.margin[PF_EDGE_TOP], t->ui.margin[PF_EDGE_RIGHT], t->ui.margin[PF_EDGE_BOTTOM], t->ui.margin[PF_EDGE_LEFT]);
	if (pf_settings_patch("display", patch, err, sizeof err) == 0) {
		/* the reconfigure hook will see its own values and do nothing, which is what we want */
		t->cfg_gen = pf_settings_generation();
		t->ui.margin_dirty = false;
		show_message(t, "Margins saved", 2);
	} else {
		LOGW(TAG, "could not save margins: %s", err);
		show_message(t, "Save Failed", 3);
	}
}

static void handle_key(tft_t *t, pf_key k, double now)
{
	t->last_activity = now;
	if (!t->backlight_on) {
		backlight(t, true);
		if (k == PF_KEY_ENTER) open_menu(t);   /* one click from dark: straight into the menu */
		return;
	}
	if (!t->status) return;
	const char *mode = pf_json_str(t->status, "mode", "Stop");
	int dir = k == PF_KEY_UP ? 1 : k == PF_KEY_DOWN ? -1 : 0;

	switch (pf_nav_screen(&t->ui)) {
	case PF_SCR_MAIN:
		/* Turning the knob immediately opens the full-screen menu. Pressing the button in Hold
		 * (or Startup -> Hold) jumps straight into quick setpoint adjustment (scroll, press to set);
		 * in other modes, pressing opens the menu. (Flashing alerts are cleared in input() first.) */
		t->ui.main_focus = PF_FOCUS_NONE;
		if (dir) {
			open_menu(t);
		} else if (k == PF_KEY_ENTER || k == PF_KEY_DOUBLE) {
			bool hold_sp = !strcmp(mode, "Hold") ||
			               ((!strcmp(mode, "Startup") || !strcmp(mode, "Relight")) &&
			                !strcmp(pf_json_str(t->status, "next_mode", ""), "Hold"));
			if (hold_sp) {
				double sp = pf_json_num(t->status, "setpoint", 0);
				if (!(sp > 0)) sp = pf_set_num("startup.start_to_mode.primary_setpoint", 225);
				open_temp(t, PF_ACT_HOLD, "TARGET PIT", "Set", sp);
			} else if (!strcmp(mode, "Smoke")) {
				open_pmode(t);
			} else {
				open_menu(t);
			}
		}
		break;

	case PF_SCR_LIST: {
		pf_menu_item items[PF_MENU_MAX];
		int n = pf_menu_build(t->status, &t->ui, items, PF_MENU_MAX);
		pf_nav *nav = pf_nav_top(&t->ui);
		if (n <= 0 || !nav) { pf_nav_pop(&t->ui); break; }
		if (dir) nav->index = ((nav->index + dir) % n + n) % n;
		else if (k == PF_KEY_ENTER) do_action(t, items[nav->index % n].act, items[nav->index % n].arg);
		break;
	}

	case PF_SCR_TEMP:
		if (t->ui.temp_editing) {
			if (dir) spin_temp(t, dir, now);
			/* One press confirms the scrolled temperature immediately; long-press backs out. */
			else if (k == PF_KEY_ENTER) temp_confirm(t);
		} else if (dir) {
			/* three stops that clamp: the value sits between Back and the action button */
			int f = t->ui.temp_focus + (dir > 0 ? 1 : -1);
			if (f < 0) f = 0;
			if (f > 2) f = 2;
			/* turning forward from the value reaches the action button, backward reaches Back */
			t->ui.temp_focus = f;
		} else if (k == PF_KEY_ENTER) {
			if (t->ui.temp_focus == 0) t->ui.temp_editing = true;
			else if (t->ui.temp_focus == 1) temp_confirm(t);
			else pf_nav_pop(&t->ui);
		}
		break;

	case PF_SCR_CONFIRM:
		if (dir) t->ui.confirm_focus = dir > 0 ? 1 : 0;
		else if (k == PF_KEY_ENTER) {
			if (t->ui.confirm_focus == 1) confirm_yes(t);
			else pf_nav_pop(&t->ui);
		}
		break;

	case PF_SCR_BTSCAN: {
		if (t->ui.bt_scanning) break;
		pf_nav *nav = pf_nav_top(&t->ui);
		int rows = t->ui.bt_n + 1;
		if (!nav) break;
		if (dir) nav->index = ((nav->index + dir) % rows + rows) % rows;
		else if (k == PF_KEY_ENTER) {
			if (t->ui.bt_n == 0) { t->ui.bt_scanning = true; pf_ble_scan_start(8); }   /* scan again */
			else if (nav->index % rows == t->ui.bt_n) pf_nav_pop(&t->ui);
			else do_action(t, PF_ACT_BT_ADD, nav->index % rows);
		}
		break;
	}

	case PF_SCR_MANUAL:
		if (dir) t->ui.manual_focus = ((t->ui.manual_focus + dir) % 4 + 4) % 4;
		else if (k == PF_KEY_ENTER) manual_press(t);
		break;

	case PF_SCR_MARGINS:
		if (dir && t->ui.margin_editing) {
			/* editing one edge: the knob moves it, and the picture moves with it */
			int e = t->ui.margin_focus;
			int v = t->ui.margin[e] + dir;
			if (v < 0) v = 0;
			if (v > PF_MARGIN_MAX) v = PF_MARGIN_MAX;
			if (v != t->ui.margin[e]) { t->ui.margin[e] = v; t->ui.margin_dirty = true; margins_live(t); }
		} else if (dir) {
			t->ui.margin_focus = ((t->ui.margin_focus + dir) % 6 + 6) % 6;
		} else if (k == PF_KEY_ENTER) {
			if (t->ui.margin_focus < 4) t->ui.margin_editing = !t->ui.margin_editing;
			else if (t->ui.margin_focus == 4) { margins_revert(t); pf_nav_pop(&t->ui); }   /* Back */
			else margins_save(t);                                                          /* Save */
		}
		break;

	case PF_SCR_NETINFO:
	case PF_SCR_MESSAGE:
	default:
		pf_nav_pop(&t->ui);
		break;
	}
}

static void input(tft_t *t, pf_key k)
{
	pthread_mutex_lock(&t->mu);
	if (t->ui.splash) {   /* a press during the start-up screen only puts it away */
		t->ui.splash = false;
		t->last_activity = pf_now();
		redraw(t);
		pthread_mutex_unlock(&t->mu);
		return;
	}
	if (t->ui.attention[0] && (k == PF_KEY_ENTER || k == PF_KEY_DOUBLE)) {
		/* Pressing the button clears whatever notification is flashing on the screen and does
		 * nothing else -- it was aimed at the alert, not at whatever is under it. */
		pf_alarms_ack_all();
		t->ui.attention[0] = 0;
		t->last_activity = pf_now();
		redraw(t);
		pthread_mutex_unlock(&t->mu);
		return;
	}
	handle_key(t, k, pf_now());
	redraw(t);
	pthread_mutex_unlock(&t->mu);
}

/* ---------------- encoder thread ---------------- */

/* quadrature transition table: index = (prev_state << 2) | state, states are (CLK << 1) | DT */
static const int8_t QUAD[16] = { 0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0 };

static void *encoder_thread(void *arg)
{
	tft_t *t = arg;
	pthread_setname_np(pthread_self(), "pf-encoder");
	int state = ((pf_gpio_get(t->clk) > 0) << 1) | (pf_gpio_get(t->dt) > 0), accum = 0;
	bool pressed = pf_gpio_get(t->sw) > 0, long_sent = false;
	double press_t = 0, last_enter = 0;
	/* On the main screen a press is held back briefly to see whether a second follows: two make
	 * PF_KEY_DOUBLE, one alone is delivered when the window closes. Elsewhere a press is a press. */
	bool click_pending = false; double click_t = 0;
	struct pollfd fds[3] = { { .fd = pf_gpio_fd(t->clk), .events = POLLIN }, { .fd = pf_gpio_fd(t->dt), .events = POLLIN }, { .fd = pf_gpio_fd(t->sw), .events = POLLIN } };
	while (atomic_load(&t->run)) {
		int r = poll(fds, 3, 50);
		double now = pf_now();
		if (r > 0) {
			if (fds[0].revents & POLLIN) pf_gpio_read_edge(t->clk, NULL);
			if (fds[1].revents & POLLIN) pf_gpio_read_edge(t->dt, NULL);
			if ((fds[0].revents | fds[1].revents) & POLLIN) {
				int ns = ((pf_gpio_get(t->clk) > 0) << 1) | (pf_gpio_get(t->dt) > 0);
				if (ns != state) {
					accum += QUAD[(state << 2) | ns];
					state = ns;
					if (ns == 3) {                      /* back at the detent: one click of the knob */
						if (accum >= 2) input(t, PF_KEY_UP);
						else if (accum <= -2) input(t, PF_KEY_DOWN);
						accum = 0;
					}
				}
			}
			if (fds[2].revents & POLLIN) {
				pf_gpio_read_edge(t->sw, NULL);
				bool down = pf_gpio_get(t->sw) > 0;
				if (down && !pressed) { pressed = true; press_t = now; long_sent = false; }
				else if (!down && pressed) {
					pressed = false;
					if (!long_sent && now - press_t >= 0.02 && now - last_enter >= SW_DEBOUNCE_S) {
						last_enter = now;
						input(t, PF_KEY_ENTER);
					}
				}
			}
		}
		if (click_pending && now - click_t > DOUBLE_CLICK_S) { click_pending = false; input(t, PF_KEY_ENTER); }
		if (pressed && !long_sent && now - press_t >= LONG_PRESS_S) {
			long_sent = true;
			pthread_mutex_lock(&t->mu);
			if (t->ui.depth > 0) { pf_nav_reset(&t->ui); redraw(t); }   /* long press backs out to the grill */
			else atomic_store(&t->estop, true);
			pthread_mutex_unlock(&t->mu);
		}
	}
	return NULL;
}

/* ---------------- ops ---------------- */

static void *create(const char *cfg_json, const pf_env *env)
{
	cJSON *c = cJSON_Parse(cfg_json);
	tft_t *t = calloc(1, sizeof *t);
	if (!t) return NULL;
	t->env = env;
	pthread_mutex_init(&t->mu, NULL);
	t->rotation = pf_json_int(c, "rotation", 0);
	t->bgr = pf_json_bool(c, "bgr", false);
	t->margin_right = pf_json_int(c, "margin_right", 16);
	t->margin_bottom = pf_json_int(c, "margin_bottom", 0);
	t->margin_left = pf_json_int(c, "margin_left", 0);
	t->margin_top = pf_json_int(c, "margin_top", 0);
	if (t->margin_right < 0 || t->margin_right > PF_MARGIN_MAX) t->margin_right = 16;
	if (t->margin_bottom < 0 || t->margin_bottom > PF_MARGIN_MAX) t->margin_bottom = 0;
	if (t->margin_left < 0 || t->margin_left > PF_MARGIN_MAX) t->margin_left = 0;
	if (t->margin_top < 0 || t->margin_top > PF_MARGIN_MAX) t->margin_top = 0;
	t->backlight_timeout = pf_json_num(c, "backlight_timeout_s", 5);
	int spi_dev = pf_json_int(c, "spi_device", 0), hz = pf_json_int(c, "spi_hz", 32000000);
	t->encoder = pf_json_bool(c, "encoder", true);
	pf_strlcpy(t->theme, pf_json_str(c, "theme", "dark"), sizeof t->theme);
	int dc = pf_json_int(c, "devices.display.dc", 24), rst = pf_json_int(c, "devices.display.rst", 25), led = pf_json_int(c, "devices.display.led", 5);
	int clk = pf_json_int(c, "devices.input.up_clk", 16), dt = pf_json_int(c, "devices.input.down_dt", 20), sw = pf_json_int(c, "devices.input.enter_sw", 21);
	cJSON_Delete(c);
	char chip[64];
	pf_set_str("platform.gpiochip", chip, sizeof chip, "/dev/gpiochip0");

	t->chipfd = pf_gpio_open_chip(chip);
	t->spi = pf_spi_open(0, spi_dev, 0, (uint32_t)hz);
	if (t->chipfd < 0 || t->spi < 0) { env->log(PF_LVL_ERROR, TAG, "cannot open gpio/spi (is SPI enabled?)"); free(t); return NULL; }
	t->dc = pf_gpio_request_output(t->chipfd, (unsigned)dc, false, false, "pifire-tft-dc");
	t->rst = rst >= 0 ? pf_gpio_request_output(t->chipfd, (unsigned)rst, false, true, "pifire-tft-rst") : NULL;
	t->led = led >= 0 ? pf_gpio_request_output(t->chipfd, (unsigned)led, false, true, "pifire-tft-led") : NULL;
	if (!t->dc) { env->log(PF_LVL_ERROR, TAG, "cannot claim DC GPIO%d", dc); free(t); return NULL; }
	bool landscape = t->rotation == 90 || t->rotation == 270;
	pf_gfx_init(&t->fb, landscape ? 320 : 240, landscape ? 240 : 320);
	apply_margins(t);
	init_panel(t);
	backlight(t, true);
	pf_nav_reset(&t->ui);
	apply_theme(t);
	pf_screens_render(&t->fb, NULL, &t->ui);
	push_frame(t);
	t->last_activity = pf_now();
	/* who this is and how to reach it, for three seconds, before anything else */
	t->ui.splash = true;
	t->splash_until = pf_now() + 3.0;

	if (t->encoder) {
		/* as the original (pyky040): CLK/DT pulled down, switch pulled up and active-low regardless of buttonslevel */
		t->clk = pf_gpio_request_events(t->chipfd, (unsigned)clk, false, PF_GPIO_BIAS_PULL_DOWN, "pifire-enc-clk");
		t->dt = pf_gpio_request_events(t->chipfd, (unsigned)dt, false, PF_GPIO_BIAS_PULL_DOWN, "pifire-enc-dt");
		t->sw = pf_gpio_request_events(t->chipfd, (unsigned)sw, true, PF_GPIO_BIAS_PULL_UP, "pifire-enc-sw");
		if (t->clk && t->dt && t->sw) { atomic_store(&t->run, true); pthread_create(&t->tid, NULL, encoder_thread, t); }
		else env->log(PF_LVL_WARN, TAG, "encoder GPIOs unavailable; display is view-only");
	}
	env->log(PF_LVL_INFO, TAG, "ILI9341 %dx%d on spidev0.%d at %d MHz, rotation %d%s", t->fb.w, t->fb.h, spi_dev, hz / 1000000, t->rotation, t->clk ? ", encoder" : "");
	return t;
}

static void destroy(void *self)
{
	tft_t *t = self;
	if (atomic_load(&t->run)) { atomic_store(&t->run, false); pthread_join(t->tid, NULL); }
	backlight(t, false);
	pf_gpio_release(t->dc); pf_gpio_release(t->rst); pf_gpio_release(t->led);
	pf_gpio_release(t->clk); pf_gpio_release(t->dt); pf_gpio_release(t->sw);
	pf_spi_close(t->spi);
	pf_gpio_close_chip(t->chipfd);
	pf_gfx_free(&t->fb);
	cJSON_Delete(t->status);
	free(t);
}

/* display tick (2 Hz): new status, timeouts, sleep while stopped */
/* The bezel hides a few pixels on each edge, so the drawable area is the panel less the margins and
 * everything is drawn from inside them. */
static void apply_margins(tft_t *t)
{
	t->fb.ox = t->margin_left;
	t->fb.oy = t->margin_top;
	t->fb.vw = t->fb.w - t->margin_left - t->margin_right;
	t->fb.vh = t->fb.h - t->margin_top - t->margin_bottom;
}

/* Re-read the handful of display settings that can change while the grill is running, and put the
 * panel straight without a restart. Colour order is the one that matters: panels differ in whether
 * they are wired RGB or BGR, the symptom is orange coming out blue and red coming out purple, and
 * a setting you have to reboot to test is a setting nobody finds. Rotation, margins and theme come
 * along for the ride, since they are the others people adjust with the screen in front of them. */
static void reconfigure(tft_t *t)
{
	unsigned gen = pf_settings_generation();
	if (gen == t->cfg_gen) return;
	t->cfg_gen = gen;

	cJSON *d = pf_set_dup("display");
	if (!d) return;
	bool bgr = pf_json_bool(d, "bgr", false);
	int rot = pf_json_int(d, "rotation", t->rotation);
	int mr = pf_json_int(d, "margin_right", t->margin_right);
	int mb = pf_json_int(d, "margin_bottom", t->margin_bottom);
	int ml = pf_json_int(d, "margin_left", t->margin_left);
	int mt = pf_json_int(d, "margin_top", t->margin_top);
	char theme[16];
	pf_strlcpy(theme, pf_json_str(d, "theme", t->theme), sizeof theme);
	double bl = pf_json_num(d, "backlight_timeout_s", t->backlight_timeout);
	cJSON_Delete(d);

	if (mr < 0 || mr > PF_MARGIN_MAX) mr = t->margin_right;
	if (mb < 0 || mb > PF_MARGIN_MAX) mb = t->margin_bottom;
	if (ml < 0 || ml > PF_MARGIN_MAX) ml = t->margin_left;
	if (mt < 0 || mt > PF_MARGIN_MAX) mt = t->margin_top;
	bool orient = bgr != t->bgr || rot != t->rotation;
	bool margins = mr != t->margin_right || mb != t->margin_bottom || ml != t->margin_left || mt != t->margin_top;
	if (!orient && !margins && bl == t->backlight_timeout && !strcmp(theme, t->theme)) return;

	t->bgr = bgr; t->rotation = rot; t->backlight_timeout = bl;
	t->margin_right = mr; t->margin_bottom = mb; t->margin_left = ml; t->margin_top = mt;
	if (margins) apply_margins(t);
	pf_strlcpy(t->theme, theme, sizeof t->theme);
	if (orient) {
		static const uint8_t madctl[4] = { 0x40, 0x20, 0x80, 0xE0 };
		cmd1(t, 0x36, (uint8_t)(madctl[(t->rotation / 90) & 3] | (t->bgr ? 0x08 : 0x00)));
	}
	t->last_hash = 0;   /* the frame may be identical but the panel is not: redraw it regardless */
	LOGI(TAG, "display reconfigured: %s, %d degrees, margins t%d r%d b%d l%d, %s theme",
	     t->bgr ? "BGR" : "RGB", t->rotation, t->margin_top, t->margin_right, t->margin_bottom, t->margin_left, t->theme);
}

static void status(void *self, const char *json)
{
	tft_t *t = self;
	pthread_mutex_lock(&t->mu);
	reconfigure(t);
	cJSON_Delete(t->status);
	t->status = cJSON_Parse(json);
	double now = pf_now();
	t->ui.blink = !t->ui.blink;   /* 2 Hz tick -> 1 Hz flash */
	if (t->ui.splash && now >= t->splash_until) t->ui.splash = false;
	bool stopped = !strcmp(pf_json_str(t->status, "mode", ""), "Stop");
	bt_collect(t);
	if (t->ui.depth > 0 && pf_nav_screen(&t->ui) != PF_SCR_MESSAGE && !t->ui.bt_scanning && now - t->last_activity > MENU_TIMEOUT_S) pf_nav_reset(&t->ui);
	if (t->ui.main_focus >= 0 && now > t->ui.main_focus_until) t->ui.main_focus = PF_FOCUS_NONE;
	{
		const char *word = pf_json_str(t->status, "attention", "");
		bool had = t->ui.attention[0] != 0;
		pf_strlcpy(t->ui.attention, word, sizeof t->ui.attention);
		if (word[0] && !had) { if (!t->backlight_on) backlight(t, true); t->last_activity = now; }
	}
	if (!stopped && !t->backlight_on) backlight(t, true);                       /* any active mode: screen on */
	if (stopped && t->backlight_on && t->backlight_timeout > 0 && pf_nav_screen(&t->ui) == PF_SCR_MAIN && now - t->last_activity > t->backlight_timeout) backlight(t, false);
	redraw(t);
	pthread_mutex_unlock(&t->mu);
}

static void text(void *self, const char *msg)
{
	tft_t *t = self;
	pthread_mutex_lock(&t->mu);
	pf_strlcpy(t->ui.message, msg, sizeof t->ui.message);
	pf_nav_reset(&t->ui);
	pf_nav_push(&t->ui, PF_SCR_MESSAGE, 0);
	t->ui.message_until = pf_now() + 4;
	if (!t->backlight_on) backlight(t, true);
	t->last_activity = pf_now();
	redraw(t);
	pthread_mutex_unlock(&t->mu);
}

static pf_key poll_input(void *self)
{
	tft_t *t = self;
	return atomic_exchange(&t->estop, false) ? PF_KEY_LONG_ENTER : PF_KEY_NONE;
}

static const pf_display_ops ops = { .abi = PF_DISPLAY_ABI, .id = "ili9341e", .name = "ILI9341 TFT + rotary encoder", .create = create, .destroy = destroy, .status = status, .text = text, .poll_input = poll_input };
const pf_display_ops *pf_display_ili9341(void) { return &ops; }
