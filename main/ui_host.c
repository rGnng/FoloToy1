#include "ui_host.h"
#include "bsp_display.h"
#include "bsp_audio.h"
#include "bsp_i2c.h"
#include "svc_settings.h"
#include "svc_wifi.h"
#include "svc_ble_hid.h"
#include "svc_storage.h"
#include "svc_tts.h"
#include "folo_fonts.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include <stdio.h>
#include <string.h>

// Rounded-corner safe geometry on 240x320 (global content alignment x=20..220)
#define SAFE_X          12
#define SAFE_W          216
#define STATUS_Y        18
#define CONTENT_Y       46
#define CONTENT_H       256
#define MAX_VIS_ROWS    6

// Dark OLED palette (pure black blends seamlessly with rounded bezel)
#define HEX_BG          0x000000
#define HEX_CARD        0x141822
#define HEX_CARD_SEL    0x1C2B3E
#define HEX_CARD_EDIT   0x382814
#define HEX_BORDER      0x2A3548
#define HEX_ACCENT      0x38BDF8
#define HEX_TEXT        0xF1F5F9
#define HEX_TEXT_DIM    0x94A3B8
#define HEX_TEXT_MUTED  0x5C6A7E
#define HEX_GREEN       0x34D399
#define HEX_AMBER       0xFBBF24
#define HEX_RED         0xF87171
#define HEX_BAR_BG      0x222A38

typedef enum {
    PAGE_NONE = -1,
    PAGE_HOME = 0,
    PAGE_WIRELESS,
} ui_page_t;

typedef struct {
    lv_obj_t *card;
    lv_obj_t *title;
    lv_obj_t *val;
    lv_obj_t *bar;
} ui_row_t;

typedef enum {
    NET_ACT_WIFI = 0,
    NET_ACT_BT_POWER,
    NET_ACT_BT_SCAN,
    NET_ACT_BT_CONNECT,
    NET_ACT_BT_FORGET,
    NET_ACT_BACK,
} net_act_t;

typedef struct {
    net_act_t act;
    int dev_idx;
} net_row_t;

static ui_page_t s_page = PAGE_HOME;
static ui_page_t s_built_page = PAGE_NONE;
static int s_home_sel = 0;
static int s_home_top = 0;
static int s_built_home_top = -1;
static bool s_home_editing = false;
static int s_sub_sel = 0;
static volatile bool s_dirty = true;
static volatile bool s_full_rebuild = true;
static volatile bool s_sleep_req = false;
static char s_launch_path[64] = {0};
static folo_elf_entry_t s_apps[FOLO_MAX_ELF_APPS];
static int s_app_count = 0;

// Top status bar widgets (icons only)
static lv_obj_t *s_wf_icon = NULL;
static lv_obj_t *s_bt_icon = NULL;
static const lv_point_precise_t s_bt_pts[] = {
    { 1, 3 }, { 9, 9 }, { 5, 12 }, { 5, 0 }, { 9, 3 }, { 1, 9 }
};
static lv_obj_t *s_bat_body = NULL;
static lv_obj_t *s_bat_fill = NULL;
static lv_obj_t *s_bat_nub = NULL;
static lv_obj_t *s_body = NULL;
static lv_obj_t *s_sb_track = NULL;
static lv_obj_t *s_sb_thumb = NULL;

// Cached active page widgets for instant partial redraw (<5ms)
static ui_row_t s_rows[MAX_VIS_ROWS];
static int s_row_count = 0;

static void trunc_str(char *dst, size_t dst_sz, const char *src, int max_chars)
{
    if (!src || max_chars <= 0) {
        dst[0] = '\0';
        return;
    }
    int len = (int)strlen(src);
    if (len <= max_chars) {
        snprintf(dst, dst_sz, "%s", src);
    } else if (max_chars > 2) {
        snprintf(dst, dst_sz, "%.*s..", max_chars - 2, src);
    } else {
        snprintf(dst, dst_sz, "%.*s", max_chars, src);
    }
}

static const uint8_t k_sleep_timer_opts[] = { 0, 5, 10, 15, 30, 60 };

static int home_total_items(void)
{
    return s_app_count + 6; // [0..app_count-1]=ELF apps, +0=Wireless, +1=Bright, +2=Vol, +3=Voice, +4=Sleep Timer, +5=Sleep
}

static void clamp_home_window(void)
{
    int total = home_total_items();
    if (total <= 0) { s_home_sel = 0; s_home_top = 0; return; }
    if (s_home_sel < 0) s_home_sel = 0;
    if (s_home_sel >= total) s_home_sel = total - 1;
    s_home_top = (s_home_sel / MAX_VIS_ROWS) * MAX_VIS_ROWS;
}

static int build_wireless_model(const folo_ble_status_t *ble, net_row_t *out)
{
    int n = 0;
    out[n++] = (net_row_t){ NET_ACT_WIFI, -1 };
    out[n++] = (net_row_t){ NET_ACT_BT_POWER, -1 };
    out[n++] = (net_row_t){ NET_ACT_BT_SCAN, -1 };

    int reserved = (ble->bond_count > 0 ? 1 : 0) + 1;
    int max_devs = MAX_VIS_ROWS - n - reserved;
    if (max_devs < 0) max_devs = 0;
    int devs = ble->scan_count < max_devs ? ble->scan_count : max_devs;
    for (int i = 0; i < devs; i++) {
        out[n++] = (net_row_t){ NET_ACT_BT_CONNECT, i };
    }

    if (ble->bond_count > 0 && n < MAX_VIS_ROWS - 1) {
        out[n++] = (net_row_t){ NET_ACT_BT_FORGET, -1 };
    }
    out[n++] = (net_row_t){ NET_ACT_BACK, -1 };
    return n;
}

static void style_row_selected(ui_row_t *r, bool selected, bool editing, uint32_t border_hex)
{
    if (!r->card) return;
    uint32_t bg = HEX_CARD;
    uint32_t bcol = HEX_CARD; // Keep constant 1px border width so label text never shifts on selection
    uint32_t tcol = HEX_TEXT_DIM;
    uint32_t bar_col = HEX_TEXT_DIM;
    if (selected && editing) {
        bg = HEX_CARD_EDIT;
        bcol = HEX_AMBER;
        tcol = HEX_AMBER;
        bar_col = HEX_AMBER;
    } else if (selected) {
        bg = HEX_CARD_SEL;
        bcol = border_hex;
        tcol = HEX_TEXT;
        bar_col = HEX_ACCENT;
    }
    lv_obj_set_style_bg_color(r->card, lv_color_hex(bg), 0);
    lv_obj_set_style_border_color(r->card, lv_color_hex(bcol), 0);
    lv_obj_set_style_border_width(r->card, 1, 0);
    if (r->title) {
        lv_obj_set_style_text_color(r->title, lv_color_hex(tcol), 0);
    }
    if (r->bar) {
        lv_obj_set_style_bg_color(r->bar, lv_color_hex(bar_col), LV_PART_INDICATOR);
    }
}

static void create_menu_row(int slot, int y, int h, bool selected, bool editing,
                            const char *title, const char *val, uint32_t val_hex,
                            int bar_pct, const lv_font_t *title_font, uint32_t ind_hex)
{
    ui_row_t *r = &s_rows[slot];
    memset(r, 0, sizeof(*r));

    r->card = lv_obj_create(s_body);
    lv_obj_set_pos(r->card, 0, y);
    lv_obj_set_size(r->card, SAFE_W, h);
    lv_obj_set_style_bg_opa(r->card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(r->card, 10, 0);
    lv_obj_set_style_border_color(r->card, lv_color_hex(ind_hex), 0);
    lv_obj_set_style_pad_all(r->card, 0, 0);
    lv_obj_set_scrollable(r->card, false);

    r->title = lv_label_create(r->card);
    lv_label_set_text(r->title, title);
    lv_obj_set_style_text_font(r->title, title_font, 0);
    lv_obj_align(r->title, LV_ALIGN_LEFT_MID, 8, bar_pct >= 0 ? -5 : 0);

    r->val = lv_label_create(r->card);
    lv_label_set_text(r->val, val ? val : "");
    lv_obj_set_style_text_font(r->val, &folo_font_16, 0);
    lv_obj_set_style_text_color(r->val, lv_color_hex(val_hex), 0);
    lv_obj_align(r->val, LV_ALIGN_RIGHT_MID, -8, bar_pct >= 0 ? -5 : 0);

    if (bar_pct >= 0) {
        r->bar = lv_bar_create(r->card);
        lv_obj_set_size(r->bar, SAFE_W - 16, 4);
        lv_obj_align(r->bar, LV_ALIGN_BOTTOM_MID, 0, -6);
        lv_bar_set_range(r->bar, 0, 100);
        lv_bar_set_value(r->bar, bar_pct, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(r->bar, lv_color_hex(HEX_BAR_BG), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(r->bar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(r->bar, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(r->bar, 2, LV_PART_INDICATOR);
    }

    style_row_selected(r, selected, editing, ind_hex);
}

static void get_home_item_info(int idx, const folo_wifi_status_t *wifi, const folo_ble_status_t *ble,
                               uint8_t bright, uint8_t vol,
                               char *title, size_t title_sz, char *val, size_t val_sz,
                               uint32_t *val_col, int *bar_pct, uint32_t *ind_col)
{
    *bar_pct = -1;
    *ind_col = HEX_ACCENT;

    if (idx < s_app_count) {
        trunc_str(title, title_sz, s_apps[idx].name, 14);
        val[0] = '\0';
        *val_col = HEX_GREEN;
        *ind_col = HEX_GREEN;
        return;
    }

    int sidx = idx - s_app_count;
    switch (sidx) {
    case 0: // Combined Wi-Fi & Bluetooth
        snprintf(title, title_sz, "Wireless");
        val[0] = '\0';
        *val_col = HEX_TEXT_MUTED;
        break;
    case 1: // Brightness
        snprintf(title, title_sz, "Brightness");
        snprintf(val, val_sz, "%u%%", bright);
        *val_col = HEX_TEXT;
        *bar_pct = bright;
        break;
    case 2: // Volume
        snprintf(title, title_sz, "Volume");
        if (vol == 0) { snprintf(val, val_sz, "MUTE"); *val_col = HEX_RED; }
        else { snprintf(val, val_sz, "%u%%", vol); *val_col = HEX_TEXT; }
        *bar_pct = vol;
        break;
    case 3: // Voice
        snprintf(title, title_sz, "Voice");
        if (svc_tts_is_enabled()) { snprintf(val, val_sz, "ON"); *val_col = HEX_GREEN; }
        else { snprintf(val, val_sz, "OFF"); *val_col = HEX_TEXT_MUTED; }
        break;
    case 4: { // Sleep Timer
        uint8_t mins = svc_settings_get()->sleep_timer_min;
        snprintf(title, title_sz, "Sleep Timer");
        if (mins == 0) { snprintf(val, val_sz, "OFF"); *val_col = HEX_TEXT_MUTED; }
        else { snprintf(val, val_sz, "%um", (unsigned)mins); *val_col = HEX_TEXT; }
        break;
    }
    default: // Sleep
        snprintf(title, title_sz, "Sleep");
        val[0] = '\0';
        *val_col = HEX_TEXT_MUTED;
        break;
    }
}

static void ui_click_sfx(void)
{
    if (!svc_tts_is_enabled()) bsp_audio_click();
}

static void speak_with_view(const char *view_prefix, const char *item_text)
{
    if (!svc_tts_is_enabled() || !item_text || !item_text[0]) return;
    if (view_prefix && view_prefix[0]) {
        char phrase[80];
        snprintf(phrase, sizeof(phrase), "%s, %s", view_prefix, item_text);
        svc_tts_speak(phrase);
    } else {
        svc_tts_speak(item_text);
    }
}

static void speak_home_item(int idx, const char *view_prefix)
{
    if (!svc_tts_is_enabled()) return;
    if (idx < s_app_count) {
        speak_with_view(view_prefix, s_apps[idx].name);
        return;
    }
    char buf[40];
    int sidx = idx - s_app_count;
    switch (sidx) {
    case 0:
        speak_with_view(view_prefix, "Wireless");
        break;
    case 1:
        snprintf(buf, sizeof(buf), "Brightness %u%%", bsp_display_get_brightness());
        speak_with_view(view_prefix, buf);
        break;
    case 2: {
        uint8_t v = bsp_audio_get_volume();
        if (v == 0) speak_with_view(view_prefix, "Volume mute");
        else {
            snprintf(buf, sizeof(buf), "Volume %u%%", v);
            speak_with_view(view_prefix, buf);
        }
        break;
    }
    case 3:
        speak_with_view(view_prefix, "Voice on");
        break;
    case 4: {
        uint8_t mins = svc_settings_get()->sleep_timer_min;
        if (mins == 0) {
            speak_with_view(view_prefix, "Sleep timer off");
        } else {
            snprintf(buf, sizeof(buf), "Sleep timer %u minutes", (unsigned)mins);
            speak_with_view(view_prefix, buf);
        }
        break;
    }
    default:
        speak_with_view(view_prefix, "Sleep");
        break;
    }
}

static void speak_wireless_item(const folo_wifi_status_t *wifi, const folo_ble_status_t *ble,
                                int sel, const char *view_prefix)
{
    if (!svc_tts_is_enabled()) return;
    net_row_t model[MAX_VIS_ROWS];
    int cnt = build_wireless_model(ble, model);
    if (sel < 0 || sel >= cnt) return;
    switch (model[sel].act) {
    case NET_ACT_WIFI:       speak_with_view(view_prefix, wifi->enabled ? "Wi-Fi on" : "Wi-Fi off"); break;
    case NET_ACT_BT_POWER:   speak_with_view(view_prefix, ble->enabled ? "Bluetooth on" : "Bluetooth off"); break;
    case NET_ACT_BT_SCAN:    speak_with_view(view_prefix, ble->scanning ? "Scanning" : "Scan"); break;
    case NET_ACT_BT_CONNECT:
        speak_with_view(view_prefix, ble->devs[model[sel].dev_idx].name[0] ? ble->devs[model[sel].dev_idx].name : "Device");
        break;
    case NET_ACT_BT_FORGET:  speak_with_view(view_prefix, "Unpair"); break;
    case NET_ACT_BACK:       speak_with_view(view_prefix, "Back"); break;
    }
}

static bool adjust_home_item(int idx, int delta)
{
    int sidx = idx - s_app_count;
    char buf[24];
    if (sidx == 1) { // Brightness
        int b = (int)bsp_display_get_brightness() + delta;
        if (b < 5) b = 5;
        if (b > 100) b = 100;
        bsp_display_set_brightness((uint8_t)b);
        svc_settings_mut()->brightness = (uint8_t)b;
        svc_settings_save();
        ui_click_sfx();
        snprintf(buf, sizeof(buf), "%d%%", b);
        svc_tts_speak(buf);
        return true;
    } else if (sidx == 2) { // Volume
        int v = (int)bsp_audio_get_volume() + delta;
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        bsp_audio_set_volume((uint8_t)v);
        svc_settings_mut()->volume = (uint8_t)v;
        svc_settings_save();
        if (svc_tts_is_enabled()) {
            if (v > 0) {
                snprintf(buf, sizeof(buf), "%d%%", v);
                svc_tts_speak(buf);
            }
        } else if (v > 0) {
            bsp_audio_play_tone(delta > 0 ? 880 : 660, 30);
        }
        return true;
    } else if (sidx == 3) { // Voice toggle
        bool en = !svc_tts_is_enabled();
        svc_tts_set_enabled(en);
        svc_settings_mut()->tts_enabled = en ? 1 : 0;
        svc_settings_save();
        if (en) svc_tts_speak("Voice on");
        else bsp_audio_play_tone(660, 30);
        return true;
    } else if (sidx == 4) { // Sleep Timer (OFF, 5m, 10m, 15m, 30m, 60m)
        const int n = (int)(sizeof(k_sleep_timer_opts) / sizeof(k_sleep_timer_opts[0]));
        uint8_t cur = svc_settings_get()->sleep_timer_min;
        int idx_opt = 0;
        for (int i = 0; i < n; i++) {
            if (k_sleep_timer_opts[i] == cur) { idx_opt = i; break; }
            if (k_sleep_timer_opts[i] < cur) idx_opt = i;
        }
        idx_opt = (idx_opt + (delta > 0 ? 1 : (n - 1))) % n;
        uint8_t nv = k_sleep_timer_opts[idx_opt];
        svc_settings_mut()->sleep_timer_min = nv;
        svc_settings_save();
        svc_sleep_timer_kick();
        ui_click_sfx();
        if (nv == 0) svc_tts_speak("Off");
        else {
            snprintf(buf, sizeof(buf), "%u minutes", (unsigned)nv);
            svc_tts_speak(buf);
        }
        return true;
    }
    return false;
}

static void update_home_dynamic(const folo_wifi_status_t *wifi, const folo_ble_status_t *ble,
                                uint8_t bright, uint8_t vol)
{
    for (int slot = 0; slot < s_row_count; slot++) {
        int idx = s_home_top + slot;
        char title[20], val[20];
        uint32_t vcol = HEX_TEXT, icol = HEX_ACCENT;
        int bar_pct = -1;
        get_home_item_info(idx, wifi, ble, bright, vol,
                           title, sizeof(title), val, sizeof(val), &vcol, &bar_pct, &icol);
        lv_label_set_text(s_rows[slot].val, val);
        lv_obj_set_style_text_color(s_rows[slot].val, lv_color_hex(vcol), 0);
        if (s_rows[slot].bar && bar_pct >= 0) {
            lv_bar_set_value(s_rows[slot].bar, bar_pct, LV_ANIM_OFF);
        }
        bool sel = (idx == s_home_sel);
        style_row_selected(&s_rows[slot], sel, sel && s_home_editing, icol);
    }
}

static void build_home(const folo_wifi_status_t *wifi, const folo_ble_status_t *ble,
                       uint8_t bright, uint8_t vol)
{
    s_app_count = svc_storage_list_apps(s_apps, FOLO_MAX_ELF_APPS);
    clamp_home_window();
    s_built_home_top = s_home_top;

    int total = home_total_items();
    int vis = total - s_home_top;
    if (vis > MAX_VIS_ROWS) vis = MAX_VIS_ROWS;

    const int h = 38;
    const int gap = 5;
    s_row_count = vis;

    for (int slot = 0; slot < vis; slot++) {
        int idx = s_home_top + slot;
        char title[20], val[20];
        uint32_t vcol = HEX_TEXT, icol = HEX_ACCENT;
        int bar_pct = -1;
        get_home_item_info(idx, wifi, ble, bright, vol,
                           title, sizeof(title), val, sizeof(val), &vcol, &bar_pct, &icol);
        bool sel = (idx == s_home_sel);
        create_menu_row(slot, slot * (h + gap), h, sel, sel && s_home_editing,
                        title, val, vcol, bar_pct, &folo_font_16, icol);
    }
}

static void build_wireless(const folo_wifi_status_t *wifi, const folo_ble_status_t *ble)
{
    lv_obj_t *hdr = lv_label_create(s_body);
    lv_label_set_text(hdr, "Wireless");
    lv_obj_set_style_text_font(hdr, &folo_font_16, 0);
    lv_obj_set_style_text_color(hdr, lv_color_hex(HEX_TEXT), 0);
    lv_obj_set_pos(hdr, 8, 0);

    // Compact right-aligned status: prioritize Wi-Fi IP for Web File Manager, else BLE peer
    char st[24];
    uint32_t st_col = HEX_TEXT_MUTED;
    if (wifi->connected && wifi->ip[0]) {
        snprintf(st, sizeof(st), "%s", wifi->ip);
        st_col = HEX_GREEN;
    } else if (wifi->connecting) {
        snprintf(st, sizeof(st), "WIFI..");
        st_col = HEX_AMBER;
    } else if (ble->connected) {
        char n[12];
        trunc_str(n, sizeof(n), ble->peer_name, 10);
        if (ble->remote_battery >= 0) snprintf(st, sizeof(st), "%s %d%%", n, ble->remote_battery);
        else snprintf(st, sizeof(st), "%s", n);
        st_col = HEX_TEXT;
    } else if (ble->scanning) {
        snprintf(st, sizeof(st), "SCAN (%d)", ble->scan_count);
        st_col = HEX_AMBER;
    } else {
        st[0] = '\0';
    }
    lv_obj_t *st_lbl = lv_label_create(s_body);
    lv_label_set_text(st_lbl, st);
    lv_obj_set_style_text_font(st_lbl, &folo_font_12, 0);
    lv_obj_set_style_text_color(st_lbl, lv_color_hex(st_col), 0);
    lv_obj_align(st_lbl, LV_ALIGN_TOP_RIGHT, -8, 3);

    net_row_t model[MAX_VIS_ROWS];
    int cnt = build_wireless_model(ble, model);
    if (s_sub_sel >= cnt) s_sub_sel = cnt - 1;

    const int rh = 33;
    const int gap = 5;
    int y = 28;
    s_row_count = cnt;

    for (int i = 0; i < cnt; i++) {
        switch (model[i].act) {
        case NET_ACT_WIFI:
            create_menu_row(i, y, rh, s_sub_sel == i, false, "Wi-Fi",
                            wifi->enabled ? "ON" : "OFF",
                            wifi->enabled ? HEX_GREEN : HEX_RED, -1, &folo_font_16, HEX_ACCENT);
            break;
        case NET_ACT_BT_POWER:
            create_menu_row(i, y, rh, s_sub_sel == i, false, "Bluetooth",
                            ble->enabled ? "ON" : "OFF",
                            ble->enabled ? HEX_GREEN : HEX_RED, -1, &folo_font_16, HEX_ACCENT);
            break;
        case NET_ACT_BT_SCAN:
            create_menu_row(i, y, rh, s_sub_sel == i, false,
                            ble->scanning ? "Scanning..." : "Scan",
                            ble->scanning ? "..." : "GO", HEX_ACCENT, -1, &folo_font_16, HEX_ACCENT);
            break;
        case NET_ACT_BT_CONNECT: {
            int d = model[i].dev_idx;
            char nm[16], rs[10];
            trunc_str(nm, sizeof(nm), ble->devs[d].name, 12);
            snprintf(rs, sizeof(rs), "%ddB", ble->devs[d].rssi);
            create_menu_row(i, y, rh, s_sub_sel == i, false, nm, rs, HEX_GREEN, -1, &folo_font_16, HEX_GREEN);
            break;
        }
        case NET_ACT_BT_FORGET:
            create_menu_row(i, y, rh, s_sub_sel == i, false, "Unpair", "CLEAR", HEX_AMBER, -1, &folo_font_16, HEX_ACCENT);
            break;
        case NET_ACT_BACK:
            create_menu_row(i, y, rh, s_sub_sel == i, false, "Back", "<", HEX_TEXT_DIM, -1, &folo_font_16, HEX_ACCENT);
            break;
        }
        y += rh + gap;
    }
}

void ui_host_init(void)
{
    s_page = PAGE_HOME;
    s_built_page = PAGE_NONE;
    s_home_sel = 0;
    s_home_top = 0;
    s_built_home_top = -1;
    s_home_editing = false;
    s_sub_sel = 0;
    s_dirty = true;
    s_full_rebuild = true;

    if (!lvgl_port_lock(0)) return;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(HEX_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    // Top status bar icons aligned to global content grid x=20..220 (matching row text)
    s_wf_icon = lv_label_create(scr);
    lv_label_set_text(s_wf_icon, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(s_wf_icon, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_wf_icon, 20, STATUS_Y);

    // Pure geometric Bluetooth rune (no circle/oval badge)
    s_bt_icon = lv_line_create(scr);
    lv_line_set_points(s_bt_icon, s_bt_pts, sizeof(s_bt_pts) / sizeof(s_bt_pts[0]));
    lv_obj_set_pos(s_bt_icon, 44, STATUS_Y + 1);
    lv_obj_set_style_line_width(s_bt_icon, 2, 0);
    lv_obj_set_style_line_rounded(s_bt_icon, true, 0);
    lv_obj_set_style_line_color(s_bt_icon, lv_color_hex(HEX_TEXT_MUTED), 0);

    // Neutral proportional battery icon on right (ends at x=220)
    s_bat_body = lv_obj_create(scr);
    lv_obj_set_pos(s_bat_body, 194, STATUS_Y + 1);
    lv_obj_set_size(s_bat_body, 23, 13);
    lv_obj_set_style_bg_color(s_bat_body, lv_color_hex(HEX_BG), 0);
    lv_obj_set_style_bg_opa(s_bat_body, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_bat_body, 1, 0);
    lv_obj_set_style_border_color(s_bat_body, lv_color_hex(HEX_TEXT_DIM), 0);
    lv_obj_set_style_radius(s_bat_body, 3, 0);
    lv_obj_set_style_pad_all(s_bat_body, 0, 0);
    lv_obj_set_scrollable(s_bat_body, false);

    s_bat_fill = lv_obj_create(s_bat_body);
    lv_obj_set_pos(s_bat_fill, 2, 2);
    lv_obj_set_size(s_bat_fill, 17, 7);
    lv_obj_set_style_bg_color(s_bat_fill, lv_color_hex(HEX_TEXT), 0);
    lv_obj_set_style_bg_opa(s_bat_fill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_bat_fill, 0, 0);
    lv_obj_set_style_radius(s_bat_fill, 1, 0);
    lv_obj_set_style_pad_all(s_bat_fill, 0, 0);

    s_bat_nub = lv_obj_create(scr);
    lv_obj_set_pos(s_bat_nub, 218, STATUS_Y + 4);
    lv_obj_set_size(s_bat_nub, 2, 7);
    lv_obj_set_style_bg_color(s_bat_nub, lv_color_hex(HEX_TEXT_DIM), 0);
    lv_obj_set_style_bg_opa(s_bat_nub, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_bat_nub, 0, 0);
    lv_obj_set_style_radius(s_bat_nub, 1, 0);

    lv_obj_t *div_top = lv_obj_create(scr);
    lv_obj_set_pos(div_top, 20, 38);
    lv_obj_set_size(div_top, 200, 1);
    lv_obj_set_style_bg_color(div_top, lv_color_hex(HEX_BORDER), 0);
    lv_obj_set_style_bg_opa(div_top, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(div_top, 0, 0);

    s_body = lv_obj_create(scr);
    lv_obj_set_pos(s_body, SAFE_X, CONTENT_Y);
    lv_obj_set_size(s_body, SAFE_W, CONTENT_H);
    lv_obj_set_style_bg_opa(s_body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_body, 0, 0);
    lv_obj_set_style_pad_all(s_body, 0, 0);
    lv_obj_set_scrollable(s_body, false);

    // Page-based scrollbar flush with rightmost screen edge (x=236..239, 0px gap)
    s_sb_track = lv_obj_create(scr);
    lv_obj_set_pos(s_sb_track, 236, 54);
    lv_obj_set_size(s_sb_track, 4, 236);
    lv_obj_set_style_bg_color(s_sb_track, lv_color_hex(0x1E2636), 0);
    lv_obj_set_style_bg_opa(s_sb_track, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_sb_track, 0, 0);
    lv_obj_set_style_radius(s_sb_track, 0, 0);
    lv_obj_set_style_pad_all(s_sb_track, 0, 0);
    lv_obj_set_scrollable(s_sb_track, false);
    lv_obj_set_hidden(s_sb_track, true);

    s_sb_thumb = lv_obj_create(s_sb_track);
    lv_obj_set_pos(s_sb_thumb, 0, 0);
    lv_obj_set_size(s_sb_thumb, 4, 118);
    lv_obj_set_style_bg_color(s_sb_thumb, lv_color_hex(HEX_ACCENT), 0);
    lv_obj_set_style_bg_opa(s_sb_thumb, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_sb_thumb, 0, 0);
    lv_obj_set_style_radius(s_sb_thumb, 0, 0);
    lv_obj_set_style_pad_all(s_sb_thumb, 0, 0);
    lv_obj_set_scrollable(s_sb_thumb, false);

    lvgl_port_unlock();
}

void ui_host_request_redraw(void)
{
    s_dirty = true;
    if (s_page == PAGE_WIRELESS) {
        s_full_rebuild = true;
    }
}

void ui_host_refresh_apps(void)
{
    s_full_rebuild = true;
    s_dirty = true;
}

void ui_host_announce_view(void)
{
    if (s_page == PAGE_WIRELESS) {
        folo_wifi_status_t wst = {0};
        folo_ble_status_t bst = {0};
        svc_wifi_get_status(&wst);
        svc_ble_hid_get_status(&bst);
        speak_wireless_item(&wst, &bst, s_sub_sel, "Wireless");
    } else {
        clamp_home_window();
        speak_home_item(s_home_sel, "Main menu");
    }
}

void ui_host_announce_boot(void)
{
    if (!svc_tts_is_enabled()) return;
    folo_battery_t bat = {0};
    bsp_battery_read(&bat);
    clamp_home_window();
    if (bat.valid) {
        char prefix[32];
        snprintf(prefix, sizeof(prefix), "Battery %u%%", (unsigned)bat.soc_pct);
        speak_home_item(s_home_sel, prefix);
    } else {
        speak_home_item(s_home_sel, "Main menu");
    }
}

bool ui_host_sleep_requested(void)
{
    return s_sleep_req;
}

void ui_host_clear_sleep_request(void)
{
    s_sleep_req = false;
}

const char *ui_host_launch_requested(void)
{
    return s_launch_path[0] ? s_launch_path : NULL;
}

void ui_host_clear_launch_request(void)
{
    s_launch_path[0] = '\0';
}

void ui_host_handle_remote(folo_remote_action_t act)
{
    folo_btn_evt_t evt = { .id = FOLO_BTN_NONE, .type = FOLO_BTN_EVT_PRESS, .voltage_mv = 0 };
    switch (act) {
    case FOLO_REM_ACT_UP:
        evt.id = FOLO_BTN_UP;
        ui_host_handle_button(&evt);
        break;
    case FOLO_REM_ACT_DOWN:
        evt.id = FOLO_BTN_DOWN;
        ui_host_handle_button(&evt);
        break;
    case FOLO_REM_ACT_LEFT:
        // Directly adjust Brightness / Volume / Voice on Home, or toggle Wi-Fi / BT in Wireless
        if (s_page == PAGE_HOME && adjust_home_item(s_home_sel, -5)) {
            s_dirty = true;
        } else if (s_page == PAGE_WIRELESS && (s_sub_sel == 0 || s_sub_sel == 1)) {
            evt.id = FOLO_BTN_OK;
            ui_host_handle_button(&evt);
        }
        break;
    case FOLO_REM_ACT_RIGHT:
        if (s_page == PAGE_HOME && adjust_home_item(s_home_sel, +5)) {
            s_dirty = true;
        } else if (s_page == PAGE_WIRELESS && (s_sub_sel == 0 || s_sub_sel == 1)) {
            evt.id = FOLO_BTN_OK;
            ui_host_handle_button(&evt);
        }
        break;
    case FOLO_REM_ACT_OK:
        evt.id = FOLO_BTN_OK;
        ui_host_handle_button(&evt);
        break;
    case FOLO_REM_ACT_HOME:
        if (s_home_editing) {
            s_home_editing = false;
            ui_click_sfx();
            svc_tts_speak("Done");
        } else if (s_page != PAGE_HOME) {
            svc_settings_save();
            ui_click_sfx();
            s_page = PAGE_HOME;
            s_full_rebuild = true;
            speak_home_item(s_home_sel, "Main menu");
        } else {
            s_home_sel = 0;
            clamp_home_window();
            ui_click_sfx();
            speak_home_item(s_home_sel, NULL);
        }
        s_dirty = true;
        break;
    default:
        s_dirty = true;
        if (s_page == PAGE_WIRELESS) s_full_rebuild = true;
        break;
    }
}

void ui_host_handle_button(const folo_btn_evt_t *evt)
{
    if (!evt) return;

    if (evt->id == FOLO_BTN_OK && evt->type == FOLO_BTN_EVT_LONG_PRESS) {
        if (s_home_editing) {
            s_home_editing = false;
            ui_click_sfx();
            svc_tts_speak("Done");
            s_dirty = true;
            return;
        }
        if (s_page != PAGE_HOME) {
            svc_settings_save();
            ui_click_sfx();
            s_page = PAGE_HOME;
            s_full_rebuild = true;
            s_dirty = true;
            speak_home_item(s_home_sel, "Main menu");
            return;
        }
    }

    switch (s_page) {
    case PAGE_HOME: {
        int total = home_total_items();
        if (total <= 0) break;
        if (s_home_editing) {
            if (evt->id == FOLO_BTN_UP && (evt->type == FOLO_BTN_EVT_PRESS || evt->type == FOLO_BTN_EVT_REPEAT || evt->type == FOLO_BTN_EVT_LONG_PRESS)) {
                adjust_home_item(s_home_sel, +5);
                s_dirty = true;
            } else if (evt->id == FOLO_BTN_DOWN && (evt->type == FOLO_BTN_EVT_PRESS || evt->type == FOLO_BTN_EVT_REPEAT || evt->type == FOLO_BTN_EVT_LONG_PRESS)) {
                adjust_home_item(s_home_sel, -5);
                s_dirty = true;
            } else if (evt->id == FOLO_BTN_OK && evt->type == FOLO_BTN_EVT_PRESS) {
                s_home_editing = false;
                if (!svc_tts_is_enabled()) bsp_audio_play_tone(1000, 22);
                svc_tts_speak("Done");
                s_dirty = true;
            }
            break;
        }
        if (evt->id == FOLO_BTN_UP && (evt->type == FOLO_BTN_EVT_PRESS || evt->type == FOLO_BTN_EVT_REPEAT)) {
            s_home_sel = (s_home_sel + total - 1) % total;
            clamp_home_window();
            ui_click_sfx();
            speak_home_item(s_home_sel, NULL);
            s_dirty = true;
        } else if (evt->id == FOLO_BTN_DOWN && (evt->type == FOLO_BTN_EVT_PRESS || evt->type == FOLO_BTN_EVT_REPEAT)) {
            s_home_sel = (s_home_sel + 1) % total;
            clamp_home_window();
            ui_click_sfx();
            speak_home_item(s_home_sel, NULL);
            s_dirty = true;
        } else if (evt->id == FOLO_BTN_OK && evt->type == FOLO_BTN_EVT_PRESS) {
            if (s_home_sel < s_app_count) {
                if (!svc_tts_is_enabled()) bsp_audio_play_tone(1000, 22);
                snprintf(s_launch_path, sizeof(s_launch_path), "%s", s_apps[s_home_sel].path);
                break;
            }
            int sidx = s_home_sel - s_app_count;
            if (sidx == 1 || sidx == 2 || sidx == 4) {
                // Inline edit for physical 3-button control (Brightness / Volume / Sleep Timer)
                if (!svc_tts_is_enabled()) bsp_audio_play_tone(1000, 22);
                s_home_editing = true;
                svc_tts_speak("Selected");
                s_dirty = true;
                break;
            }
            if (sidx == 3) {
                // Direct toggle for Voice
                adjust_home_item(s_home_sel, +1);
                s_dirty = true;
                break;
            }
            if (!svc_tts_is_enabled()) bsp_audio_play_tone(1000, 22);
            s_sub_sel = 0;
            switch (sidx) {
            case 0: {
                s_page = PAGE_WIRELESS;
                folo_wifi_status_t wst = {0};
                folo_ble_status_t bst = {0};
                svc_wifi_get_status(&wst);
                svc_ble_hid_get_status(&bst);
                speak_wireless_item(&wst, &bst, 0, "Wireless");
                break;
            }
            case 5: s_sleep_req = true; break;
            }
            s_full_rebuild = true;
            s_dirty = true;
        }
        break;
    }

    case PAGE_WIRELESS: {
        folo_wifi_status_t wst = {0};
        folo_ble_status_t bst = {0};
        svc_wifi_get_status(&wst);
        svc_ble_hid_get_status(&bst);
        net_row_t model[MAX_VIS_ROWS];
        int cnt = build_wireless_model(&bst, model);
        if (s_sub_sel >= cnt) s_sub_sel = cnt - 1;

        if (evt->id == FOLO_BTN_UP && (evt->type == FOLO_BTN_EVT_PRESS || evt->type == FOLO_BTN_EVT_REPEAT)) {
            s_sub_sel = (s_sub_sel + cnt - 1) % cnt;
            ui_click_sfx();
            speak_wireless_item(&wst, &bst, s_sub_sel, NULL);
            s_dirty = true;
        } else if (evt->id == FOLO_BTN_DOWN && (evt->type == FOLO_BTN_EVT_PRESS || evt->type == FOLO_BTN_EVT_REPEAT)) {
            s_sub_sel = (s_sub_sel + 1) % cnt;
            ui_click_sfx();
            speak_wireless_item(&wst, &bst, s_sub_sel, NULL);
            s_dirty = true;
        } else if (evt->id == FOLO_BTN_OK && evt->type == FOLO_BTN_EVT_PRESS) {
            ui_click_sfx();
            switch (model[s_sub_sel].act) {
            case NET_ACT_WIFI:
                svc_wifi_set_enabled(!wst.enabled);
                svc_tts_speak(!wst.enabled ? "Wi-Fi on" : "Wi-Fi off");
                break;
            case NET_ACT_BT_POWER:
                svc_ble_hid_set_enabled(!bst.enabled);
                svc_tts_speak(!bst.enabled ? "Bluetooth on" : "Bluetooth off");
                break;
            case NET_ACT_BT_SCAN:
                svc_ble_hid_scan_start();
                svc_tts_speak("Scanning");
                break;
            case NET_ACT_BT_CONNECT:
                svc_ble_hid_connect_index(model[s_sub_sel].dev_idx);
                svc_tts_speak("Connecting");
                break;
            case NET_ACT_BT_FORGET:
                svc_ble_hid_clear_bonds();
                svc_tts_speak("Unpaired");
                break;
            case NET_ACT_BACK:
                s_page = PAGE_HOME;
                speak_home_item(s_home_sel, "Main menu");
                break;
            }
            s_full_rebuild = true;
            s_dirty = true;
        }
        break;
    }

    default:
        break;
    }
}

void ui_host_render_if_needed(void)
{
    if (!s_dirty || !s_body) return;
    s_dirty = false;

    folo_battery_t bat = {0};
    folo_wifi_status_t wifi = {0};
    folo_ble_status_t ble = {0};
    bsp_battery_read(&bat);
    svc_wifi_get_status(&wifi);
    svc_ble_hid_get_status(&ble);
    uint8_t bright = bsp_display_get_brightness();
    uint8_t vol = bsp_audio_get_volume();

    if (!lvgl_port_lock(100)) {
        s_dirty = true;
        return;
    }

    // Top status bar icons (monochrome, left-packed starting at x=20 with no empty gap when hidden)
    int icon_x = 20;
    if (!wifi.enabled) {
        lv_obj_set_hidden(s_wf_icon, true);
    } else {
        lv_obj_set_pos(s_wf_icon, icon_x, STATUS_Y);
        lv_obj_set_hidden(s_wf_icon, false);
        uint32_t wf_col = wifi.connected ? HEX_TEXT : HEX_TEXT_MUTED;
        lv_obj_set_style_text_color(s_wf_icon, lv_color_hex(wf_col), 0);
        icon_x += 24;
    }

    if (!ble.enabled) {
        lv_obj_set_hidden(s_bt_icon, true);
    } else {
        lv_obj_set_pos(s_bt_icon, icon_x, STATUS_Y + 1);
        lv_obj_set_hidden(s_bt_icon, false);
        uint32_t bt_col = ble.connected ? HEX_TEXT : HEX_TEXT_MUTED;
        lv_obj_set_style_line_color(s_bt_icon, lv_color_hex(bt_col), 0);
    }

    if (bat.valid) {
        int fw = (17 * (int)bat.soc_pct) / 100;
        if (fw < 1 && bat.soc_pct > 0) fw = 1;
        lv_obj_set_width(s_bat_fill, fw);
        lv_obj_set_style_bg_color(s_bat_fill, lv_color_hex(HEX_TEXT), 0);
        lv_obj_set_hidden(s_bat_fill, false);
    } else {
        lv_obj_set_hidden(s_bat_fill, true);
    }

    // Update page-based scrollbar (visible only when Home has >1 page)
    if (s_sb_track && s_sb_thumb) {
        int total = home_total_items();
        int total_pages = (total + MAX_VIS_ROWS - 1) / MAX_VIS_ROWS;
        if (s_page == PAGE_HOME && total_pages > 1) {
            int cur_page = s_home_top / MAX_VIS_ROWS;
            int track_h = 236;
            int thumb_h = track_h / total_pages;
            if (thumb_h < 24) thumb_h = 24;
            int thumb_y = (cur_page == total_pages - 1) ? (track_h - thumb_h) : (cur_page * thumb_h);
            lv_obj_set_hidden(s_sb_track, false);
            lv_obj_set_size(s_sb_thumb, 4, thumb_h);
            lv_obj_set_pos(s_sb_thumb, 0, thumb_y);
        } else {
            lv_obj_set_hidden(s_sb_track, true);
        }
    }

    // Fast path: in-place style/value update when staying on same page & scroll window
    bool need_rebuild = s_full_rebuild || (s_page != s_built_page) ||
                        (s_page == PAGE_HOME && s_home_top != s_built_home_top);
    s_full_rebuild = false;

    if (!need_rebuild) {
        if (s_page == PAGE_HOME) {
            update_home_dynamic(&wifi, &ble, bright, vol);
        } else {
            for (int i = 0; i < s_row_count; i++) {
                style_row_selected(&s_rows[i], i == s_sub_sel, false, HEX_ACCENT);
            }
        }
        lvgl_port_unlock();
        return;
    }

    // Full page switch rebuild
    lv_obj_clean(s_body);
    memset(s_rows, 0, sizeof(s_rows));
    s_row_count = 0;
    s_built_page = s_page;

    switch (s_page) {
    case PAGE_HOME:
        build_home(&wifi, &ble, bright, vol);
        break;
    case PAGE_WIRELESS:
        build_wireless(&wifi, &ble);
        break;
    default:
        break;
    }

    lvgl_port_unlock();
}
