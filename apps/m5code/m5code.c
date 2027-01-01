#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "host_api.h"
#include "m5code_assets.h"

#define TAG "m5code"
#define NVS_NS "cwtrainer"

FOLO_APP_META_DEFINE("M5CODE", 0);

// Rounded-corner safe geometry on 240x320 dark OLED
// Global content alignment x=20..220; cards x=12..228; 6 rows x 38px + 5 gaps x 5px = 253px
#define SAFE_X          12
#define SAFE_W          216
#define HEADER_Y        18
#define BODY_Y          46
#define BODY_H          256
#define MENU_PER_PAGE   6
#define ROW_H           38
#define ROW_GAP         5

// Palette matching FoloPlay Host OS + M5Code semantics
#define HEX_BG          0x000000
#define HEX_CARD        0x141822
#define HEX_CARD_SEL    0x1C2B3E
#define HEX_CARD_EDIT   0x4A1824
#define HEX_BORDER      0x2A3548
#define HEX_ACCENT      0x38BDF8
#define HEX_TEXT        0xF1F5F9
#define HEX_TEXT_DIM    0x94A3B8
#define HEX_TEXT_MUTED  0x5C6A7E
#define HEX_GREEN       0x34D399
#define HEX_AMBER       0xFBBF24
#define HEX_RED         0xF87171

#define MAX_SESSION_ITEMS 99
#define MAX_MORSE_ELEMS   220

typedef enum {
    LESSON_LETTER_GROUPS = 0,
    LESSON_WORDS = 1,
    LESSON_CALLSIGNS = 2,
} lesson_t;

typedef enum {
    ITEM_ACTION = 0,
    ITEM_INT,
    ITEM_ENUM,
} item_kind_t;

typedef struct {
    const char *label;
    item_kind_t kind;
    int32_t *val;
    int32_t min_v;
    int32_t max_v;
    int32_t step;
    const char *const *opts;
    int opt_count;
    int action_id;
} menu_item_t;

enum {
    ACT_NONE = 0,
    ACT_TRAINING,
    ACT_EXIT_OS,
};

typedef struct {
    int freq;
    int duration_ms;
} morse_elem_t;

typedef enum {
    TR_NONE = 0,
    TR_TOGGLE_PAUSE,
    TR_PREV,
    TR_NEXT,
    TR_SPEAK,
    TR_EXIT,
} tr_cmd_t;

typedef struct {
    const folo_host_api_t *h;

    // Persistent settings
    int32_t cfg_tone;          // 300..900 Hz (step 5)
    int32_t cfg_wpm;           // 10..60
    int32_t cfg_eff_wpm;       // 5..60 (<= cfg_wpm)
    int32_t cfg_extra_ws;      // 0..10 extra word spaces
    int32_t cfg_lesson;        // 0..2
    int32_t cfg_groups;        // 1..99
    int32_t cfg_length;        // 1..10
    int32_t cfg_worddisp;      // 0=Word, 1=Lesson
    int32_t cfg_readout;       // 0=Manual (default), 1=Auto

    // Runtime state
    int cursor;
    int view_top;
    int built_top;
    bool editing;
    bool in_training;
    bool playing;
    bool stop_req;
    tr_cmd_t tr_cmd;
    bool exit_req;

    // Session items
    char items[MAX_SESSION_ITEMS][16];
    int item_total;

    // Sine LUT for click-free CW audio (240 samples = 15 ms aligned to I2S DMA desc)
    int16_t sine_lut[256];
    int16_t pcm_chunk[240];

    // Cached LVGL widget handles
    folo_ui_obj_t hdr_left;
    folo_ui_obj_t hdr_right;
    folo_ui_obj_t body;
    folo_ui_obj_t sb_track;
    folo_ui_obj_t sb_thumb;
    folo_ui_obj_t row_card[MENU_PER_PAGE];
    folo_ui_obj_t row_title[MENU_PER_PAGE];
    folo_ui_obj_t row_val[MENU_PER_PAGE];
    int row_map[MENU_PER_PAGE];
    int row_count;
} app_t;

static const char *const OPT_LESSON[3] = { "Ltr Grps", "Words", "Callsigns" };
static const char *const OPT_WORDDISP[2] = { "Word", "Lesson" };
static const char *const OPT_READOUT[2] = { "Manual", "Auto" };

// 12x12 MSB-first 1-bit icons (2 bytes/row = 24 bytes each, identical bounding box)
static const uint8_t ICON_PLAY_12[24] = {
    0x00, 0x00,
    0x30, 0x00,
    0x3C, 0x00,
    0x3F, 0x00,
    0x3F, 0xC0,
    0x3F, 0xE0,
    0x3F, 0xE0,
    0x3F, 0xC0,
    0x3F, 0x00,
    0x3C, 0x00,
    0x30, 0x00,
    0x00, 0x00,
};

static const uint8_t ICON_PAUSE_12[24] = {
    0x00, 0x00,
    0x39, 0xC0,
    0x39, 0xC0,
    0x39, 0xC0,
    0x39, 0xC0,
    0x39, 0xC0,
    0x39, 0xC0,
    0x39, 0xC0,
    0x39, 0xC0,
    0x39, 0xC0,
    0x39, 0xC0,
    0x00, 0x00,
};

// Authentic ITU amateur radio callsign prefix tables (flat strings -> zero PIE relocations!)
// Group A: Real 1-letter prefixes (USA, UK, France, Italy, Russia)
static const char ONE_CHAR_PREFIXES[] = "KNWGMFIR";

// Group B: Curated real-world active 2-letter prefixes (each paired with 1 digit 0-9)
static const char TWO_CHAR_PREFIXES[] =
    // China, Taiwan, Korea, Japan
    "BABDBGBHBIBY"
    "BVBMBXHLDS"
    "JAJEJFJGJHJIJJJKJLJMJNJOJPJQJRJS"
    // USA (balanced subset alongside K/N/W)
    "AAABACADAEAFAGAKKAKBKCKDKEKFKGKMWBWCWDWEWFWGNA"
    // Europe
    "DLDKDFDJDMDOEAEBCSONPAPDPEOZSMLAOHSPSQOKOMOEHAHG"
    "YOLZYUSVIKIZIU" "UARARNRURVRWRX" "URUTUSLYYLESEIGMGWGI"
    // Canada, Oceania, South America, Africa, Asia
    "VAVEVYVKZLPYLUXECEHKZSVUYBYCDUTA";

// Group C: Real fixed-digit / digit-letter-digit ITU prefixes (3 chars each, NO extra digit!)
static const char FIXED_3CHAR_PREFIXES[] =
    "2E02E12M02W0"
    "3A23B83D23V83W13W3"
    "4F14L14O74S74U14X14X44X64Z44Z5"
    "5B45H35N05R85Z4"
    "6K26K56W16Y5"
    "7J17K17L17M17N17Q77X27Z1"
    "8P68Q78R1"
    "9A29A39A59G59H19J29K29M29M69N19V19Y4"
    "HB9S51S52S57E73E74E77E20E21VR2XX9"
    "A41A61A71A92HZ1JY5SU1CN8Z31TF3LX1"
    "P40PJ2KH6KL7KP4VP9ZF1";

static const char SLASH_SUFFIXES[][5] = { "/P", "/M", "/QRP", "/MM", "/AM" };

static inline char ascii_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static uint32_t rand_range(app_t *app, uint32_t n)
{
    return n ? (app->h->random_u32() % n) : 0;
}

static const char *morse_lookup(char ch)
{
    static const struct { char ch; const char code[7]; } tbl[] = {
        {'A', ".-"},    {'B', "-..."},  {'C', "-.-."},  {'D', "-.."},   {'E', "."},
        {'F', "..-."},  {'G', "--."},   {'H', "...."},  {'I', ".."},    {'J', ".---"},
        {'K', "-.-"},   {'L', ".-.."},  {'M', "--"},    {'N', "-."},    {'O', "---"},
        {'P', ".--."},  {'Q', "--.-"},  {'R', ".-."},   {'S', "..."},   {'T', "-"},
        {'U', "..-"},   {'V', "...-"},  {'W', ".--"},   {'X', "-..-"},  {'Y', "-.--"},
        {'Z', "--.."},
        {'0', "-----"}, {'1', ".----"}, {'2', "..---"}, {'3', "...--"}, {'4', "....-"},
        {'5', "....."}, {'6', "-...."}, {'7', "--..."}, {'8', "---.."}, {'9', "----."},
        {'.', ".-.-.-"}, {',', "--..--"}, {'?', "..--.."}, {'/', "-..-."},
        {'-', "-....-"}, {'=', "-...-"}, {'+', ".-.-."}, {'!', "-.-.--"},
    };
    ch = ascii_upper(ch);
    for (size_t i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
        if (tbl[i].ch == ch) return tbl[i].code;
    }
    return NULL;
}

// ---- Settings persistence ----
static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void settings_load(app_t *app)
{
    const folo_host_api_t *h = app->h;
    app->cfg_tone          = clamp_i32(h->kv_get_i32(NVS_NS, "tone", 600), 300, 900);
    app->cfg_wpm           = clamp_i32(h->kv_get_i32(NVS_NS, "wpm", 25), 10, 60);
    app->cfg_eff_wpm       = clamp_i32(h->kv_get_i32(NVS_NS, "effwpm", 17), 5, app->cfg_wpm);
    app->cfg_extra_ws      = clamp_i32(h->kv_get_i32(NVS_NS, "ews", 0), 0, 10);
    app->cfg_groups        = clamp_i32(h->kv_get_i32(NVS_NS, "groups", 5), 1, 99);
    app->cfg_length        = clamp_i32(h->kv_get_i32(NVS_NS, "length", 5), 1, 10);
    app->cfg_lesson        = clamp_i32(h->kv_get_i32(NVS_NS, "lesson", 0), 0, 2);
    app->cfg_worddisp      = clamp_i32(h->kv_get_i32(NVS_NS, "wdisp", 0), 0, 1);
    app->cfg_readout       = clamp_i32(h->kv_get_i32(NVS_NS, "readout", 0), 0, 1);
}

static void settings_save(app_t *app)
{
    const folo_host_api_t *h = app->h;
    h->kv_set_i32(NVS_NS, "tone",    app->cfg_tone);
    h->kv_set_i32(NVS_NS, "wpm",     app->cfg_wpm);
    h->kv_set_i32(NVS_NS, "effwpm",  app->cfg_eff_wpm);
    h->kv_set_i32(NVS_NS, "ews",     app->cfg_extra_ws);
    h->kv_set_i32(NVS_NS, "groups",  app->cfg_groups);
    h->kv_set_i32(NVS_NS, "length",  app->cfg_length);
    h->kv_set_i32(NVS_NS, "lesson",  app->cfg_lesson);
    h->kv_set_i32(NVS_NS, "wdisp",   app->cfg_worddisp);
    h->kv_set_i32(NVS_NS, "readout", app->cfg_readout);
}

static void sfx_arrow(app_t *app)
{
    if (!app->h->tts_is_enabled()) app->h->play_tone(1250, 16);
}

static void sfx_select(app_t *app)
{
    if (!app->h->tts_is_enabled()) app->h->play_tone(920, 28);
}

// ---- Smooth CW Audio Generator (16 kHz ES8311 via Host PCM API) ----
static void cw_audio_init(app_t *app)
{
    for (int i = 0; i < 256; i++) {
        app->sine_lut[i] = (int16_t)(12000.0f * sinf(6.2831853f * (float)i / 256.0f));
    }
}

static inline int16_t lut_sample(const app_t *app, uint32_t phase)
{
    uint32_t idx = (phase >> 24) & 0xFFU;
    uint32_t nxt = (idx + 1U) & 0xFFU;
    int32_t frac = (int32_t)((phase >> 16) & 0xFFU);
    int32_t a = app->sine_lut[idx];
    int32_t b = app->sine_lut[nxt];
    return (int16_t)(a + (((b - a) * frac) >> 8));
}

static tr_cmd_t map_training_input(app_t *app, const folo_app_input_t *in)
{
    (void)app;
    if (!in) return TR_NONE;
    switch (in->key) {
    case FOLO_IN_OK:    return TR_TOGGLE_PAUSE;
    case FOLO_IN_LEFT:  return TR_PREV;
    case FOLO_IN_RIGHT: return TR_NEXT;
    case FOLO_IN_UP:
        if (in->from_remote) return TR_SPEAK;
        if (in->repeat)      return TR_NONE;
        return TR_PREV;
    case FOLO_IN_DOWN:
        if (in->from_remote) return TR_SPEAK;
        if (in->repeat)      return TR_NONE;
        return TR_NEXT;
    case FOLO_IN_BACK:  return TR_EXIT;
    default:            return TR_NONE;
    }
}

static bool poll_stop_during_play(app_t *app)
{
    folo_app_input_t in;
    while (app->h->poll_input(&in, 0)) {
        tr_cmd_t cmd = map_training_input(app, &in);
        if (cmd != TR_NONE) {
            app->tr_cmd = cmd;
            app->stop_req = true;
            return true;
        }
    }
    return app->stop_req;
}

static void cw_play_silence(app_t *app, int duration_ms)
{
    uint32_t sr = app->h->audio_sample_rate();
    int total = (int)((uint64_t)duration_ms * sr / 1000ULL);
    memset(app->pcm_chunk, 0, sizeof(app->pcm_chunk));
    int done = 0;
    while (done < total && !app->stop_req) {
        int n = total - done;
        if (n > 240) n = 240;
        app->h->audio_write_pcm_mono(app->pcm_chunk, (size_t)n);
        done += n;
        poll_stop_during_play(app);
    }
}

static void cw_play_string(app_t *app, const char *str)
{
    static morse_elem_t elems[MAX_MORSE_ELEMS];
    int nelems = 0;

    int dot_ms     = 1200 / (int)app->cfg_wpm;
    int eff_dot_ms = 1200 / (int)app->cfg_eff_wpm;
    int char_gap   = 3 * eff_dot_ms;
    int word_gap   = 7 * eff_dot_ms * (1 + (int)app->cfg_extra_ws);
    int freq       = (int)app->cfg_tone;

    for (int i = 0; str[i] && nelems < MAX_MORSE_ELEMS - 1; i++) {
        char ch = ascii_upper(str[i]);
        if (ch == ' ') {
            elems[nelems++] = (morse_elem_t){ 0, word_gap };
            continue;
        }
        const char *code = morse_lookup(ch);
        if (!code) continue;
        for (int j = 0; code[j] && nelems < MAX_MORSE_ELEMS - 1; j++) {
            int dur = (code[j] == '.') ? dot_ms : (3 * dot_ms);
            elems[nelems++] = (morse_elem_t){ freq, dur };
            if (code[j + 1]) {
                elems[nelems++] = (morse_elem_t){ 0, dot_ms };
            }
        }
        if (str[i + 1] && str[i + 1] != ' ' && nelems < MAX_MORSE_ELEMS - 1) {
            elems[nelems++] = (morse_elem_t){ 0, char_gap };
        }
    }
    if (nelems == 0) return;

    uint32_t sr = app->h->audio_sample_rate();
    int fade_samples = (int)(sr * 8U / 1000U); // 8 ms smooth quadratic ramp

    for (int e = 0; e < nelems && !app->stop_req; e++) {
        int total = (int)((uint64_t)elems[e].duration_ms * sr / 1000ULL);
        if (total <= 0) continue;

        if (elems[e].freq <= 0) {
            memset(app->pcm_chunk, 0, sizeof(app->pcm_chunk));
            int done = 0;
            while (done < total && !app->stop_req) {
                int n = total - done;
                if (n > 240) n = 240;
                app->h->audio_write_pcm_mono(app->pcm_chunk, (size_t)n);
                done += n;
                poll_stop_during_play(app);
            }
            continue;
        }

        int fade = fade_samples;
        if (fade * 2 > total) fade = total / 2;
        if (fade < 1) fade = 1;

        uint32_t phase = 0;
        uint32_t phase_inc = (uint32_t)(((uint64_t)elems[e].freq << 32) / sr);
        int32_t inv_fade_q16 = (256 * 256) / fade;
        int done = 0;
        while (done < total && !app->stop_req) {
            int n = total - done;
            if (n > 240) n = 240;
            for (int i = 0; i < n; i++) {
                int idx = done + i;
                int32_t raw = lut_sample(app, phase);
                phase += phase_inc;
                int32_t env = 256;
                if (idx < fade) {
                    int32_t r = (idx * inv_fade_q16) >> 8;
                    env = (r * r) >> 8;
                } else if (idx >= total - fade) {
                    int32_t rem = total - 1 - idx;
                    int32_t r = (rem * inv_fade_q16) >> 8;
                    env = (r * r) >> 8;
                }
                app->pcm_chunk[i] = (int16_t)((raw * env) >> 8);
            }
            app->h->audio_write_pcm_mono(app->pcm_chunk, (size_t)n);
            done += n;
            poll_stop_during_play(app);
        }
    }
}

// ---- Session Generators ----
static void gen_callsign(app_t *app, char *buf, size_t buf_sz)
{
    const int one_cnt   = (int)(sizeof(ONE_CHAR_PREFIXES) - 1);
    const int two_cnt   = (int)((sizeof(TWO_CHAR_PREFIXES) - 1) / 2);
    const int fixed_cnt = (int)((sizeof(FIXED_3CHAR_PREFIXES) - 1) / 3);

    char prefix[5];
    uint32_t fmt = rand_range(app, 100);
    int slen;

    if (fmt < 28) {
        // 1-letter + 1-digit (e.g. W1, K6, G3, F5, I2, R3)
        prefix[0] = ONE_CHAR_PREFIXES[rand_range(app, (uint32_t)one_cnt)];
        prefix[1] = (char)('0' + rand_range(app, 10));
        prefix[2] = '\0';
        // 1x3 (60%), 1x2 (35%), 1x1 (5%)
        uint32_t sr = rand_range(app, 100);
        slen = (sr < 60) ? 3 : ((sr < 95) ? 2 : 1);
    } else if (fmt < 82) {
        // 2-letter + 1-digit (e.g. BG1, JA1, DL2, VE3, VK2, KB9)
        int idx = (int)rand_range(app, (uint32_t)two_cnt);
        prefix[0] = TWO_CHAR_PREFIXES[idx * 2];
        prefix[1] = TWO_CHAR_PREFIXES[idx * 2 + 1];
        prefix[2] = (char)('0' + rand_range(app, 10));
        prefix[3] = '\0';
        // 2x3 (65%), 2x2 (30%), 2x1 (5%)
        uint32_t sr = rand_range(app, 100);
        slen = (sr < 65) ? 3 : ((sr < 95) ? 2 : 1);
    } else {
        // Fixed 3-char ITU prefix (e.g. 9A2, HB9, S57, 2E0, 4X4, VR2, KH6)
        int idx = (int)rand_range(app, (uint32_t)fixed_cnt);
        prefix[0] = FIXED_3CHAR_PREFIXES[idx * 3];
        prefix[1] = FIXED_3CHAR_PREFIXES[idx * 3 + 1];
        prefix[2] = FIXED_3CHAR_PREFIXES[idx * 3 + 2];
        prefix[3] = '\0';
        // 3-letter (70%) or 2-letter (30%)
        slen = (rand_range(app, 100) < 70) ? 3 : 2;
    }

    char suffix[5];
    for (int tries = 0; tries < 8; tries++) {
        for (int i = 0; i < slen; i++) {
            suffix[i] = (char)('A' + rand_range(app, 26));
        }
        suffix[slen] = '\0';
        // ITU RR 19.68: avoid 3-letter suffixes starting with Q (Q-codes) or SOS/XXX/TTT
        if (slen == 3 && (suffix[0] == 'Q' ||
                          strcmp(suffix, "SOS") == 0 ||
                          strcmp(suffix, "XXX") == 0 ||
                          strcmp(suffix, "TTT") == 0)) {
            continue;
        }
        break;
    }

    const char *ext = "";
    if (rand_range(app, 100) < 10) {
        ext = SLASH_SUFFIXES[rand_range(app, 5)];
    }
    snprintf(buf, buf_sz, "%s%s%s", prefix, suffix, ext);
}

static void session_generate(app_t *app)
{
    app->item_total = (int)clamp_i32(app->cfg_groups, 1, MAX_SESSION_ITEMS);
    if (app->cfg_lesson == LESSON_LETTER_GROUPS) {
        static const char alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ1234567890,./=-?";
        int alen = (int)(sizeof(alpha) - 1);
        for (int g = 0; g < app->item_total; g++) {
            for (int c = 0; c < app->cfg_length; c++) {
                app->items[g][c] = alpha[rand_range(app, (uint32_t)alen)];
            }
            app->items[g][app->cfg_length] = '\0';
        }
    } else if (app->cfg_lesson == LESSON_WORDS) {
        for (int g = 0; g < app->item_total; g++) {
            uint32_t idx = rand_range(app, M5C_WORD_COUNT);
            const char *w = &M5C_WORD_BLOB[M5C_WORD_OFF[idx]];
            strncpy(app->items[g], w, 15);
            app->items[g][15] = '\0';
        }
    } else {
        for (int g = 0; g < app->item_total; g++) {
            gen_callsign(app, app->items[g], 16);
        }
    }
}

// ---- Menu Table (11 items) ----
static int build_menu_items(app_t *app, menu_item_t *out)
{
    int n = 0;
    out[n++] = (menu_item_t){ "Training",     ITEM_ACTION, NULL,                  0,  0, 0, NULL,         0, ACT_TRAINING };
    out[n++] = (menu_item_t){ "Tone",         ITEM_INT,    &app->cfg_tone,      300,900, 5, NULL,         0, ACT_NONE };
    out[n++] = (menu_item_t){ "WPM",          ITEM_INT,    &app->cfg_wpm,        10, 60, 1, NULL,         0, ACT_NONE };
    out[n++] = (menu_item_t){ "Eff WPM",      ITEM_INT,    &app->cfg_eff_wpm,     5, 60, 1, NULL,         0, ACT_NONE };
    out[n++] = (menu_item_t){ "Extra WSp",    ITEM_INT,    &app->cfg_extra_ws,    0, 10, 1, NULL,         0, ACT_NONE };
    out[n++] = (menu_item_t){ "Lesson",       ITEM_ENUM,   &app->cfg_lesson,      0,  2, 1, OPT_LESSON,   3, ACT_NONE };
    out[n++] = (menu_item_t){ "Groups",       ITEM_INT,    &app->cfg_groups,      1, 99, 1, NULL,         0, ACT_NONE };
    out[n++] = (menu_item_t){ "Ltr Length",   ITEM_INT,    &app->cfg_length,      1, 10, 1, NULL,         0, ACT_NONE };
    out[n++] = (menu_item_t){ "Word Display", ITEM_ENUM,   &app->cfg_worddisp,    0,  1, 1, OPT_WORDDISP, 2, ACT_NONE };
    out[n++] = (menu_item_t){ "Readout",      ITEM_ENUM,   &app->cfg_readout,     0,  1, 1, OPT_READOUT,  2, ACT_NONE };
    out[n++] = (menu_item_t){ "Exit",         ITEM_ACTION, NULL,                  0,  0, 0, NULL,         0, ACT_EXIT_OS };
    return n;
}

static void format_val(const menu_item_t *it, char *buf, size_t sz)
{
    if (it->kind == ITEM_ACTION) {
        if (it->action_id == ACT_TRAINING)        snprintf(buf, sz, "START >");
        else if (it->action_id == ACT_EXIT_OS)    buf[0] = '\0';
        else                                      snprintf(buf, sz, "RUN");
        return;
    }
    if (it->kind == ITEM_ENUM && it->opts) {
        snprintf(buf, sz, "%s", it->opts[*it->val]);
        return;
    }
    if (strcmp(it->label, "Tone") == 0) snprintf(buf, sz, "%d Hz", (int)*it->val);
    else if (strcmp(it->label, "Extra WSp") == 0) {
        if (*it->val == 0) snprintf(buf, sz, "0");
        else snprintf(buf, sz, "+%d", (int)*it->val);
    } else snprintf(buf, sz, "%d", (int)*it->val);
}

// ---- UI Rendering ----
static void ui_init_shell(app_t *app)
{
    const folo_host_api_t *h = app->h;
    if (!h->ui_lock(200)) return;
    h->ui_clear(HEX_BG);

    // Unified vertical alignment grid: x=20..220 (matching row inner padding 12+8 .. 228-8)
    app->hdr_left = h->ui_label(NULL, 20, HEADER_Y - 1, 112, "M5CODE", 16, HEX_ACCENT, FOLO_ALIGN_LEFT);
    app->hdr_right = h->ui_label(NULL, 120, HEADER_Y + 2, 100, "", 12, HEX_TEXT_DIM, FOLO_ALIGN_RIGHT);
    h->ui_box(NULL, 20, 38, 200, 1, HEX_BORDER, HEX_BORDER, 0, 0);

    app->body = h->ui_box(NULL, SAFE_X, BODY_Y, SAFE_W, BODY_H, HEX_BG, HEX_BG, 0, 0);

    // Page-based scrollbar flush with rightmost screen edge (x=236..239, 0px gap)
    app->sb_track = h->ui_box(NULL, 236, 54, 4, 236, 0x1E2636, 0x1E2636, 0, 0);
    app->sb_thumb = h->ui_box(app->sb_track, 0, 0, 4, 118, HEX_ACCENT, HEX_ACCENT, 0, 0);
    h->ui_obj_set_hidden(app->sb_track, true);

    app->built_top = -1;
    app->row_count = 0;
    h->ui_unlock();
}

static void ui_style_row(app_t *app, int slot, bool sel, bool editing)
{
    const folo_host_api_t *h = app->h;
    uint32_t bg = HEX_CARD;
    uint32_t border = HEX_CARD; // Constant 1px border prevents 1px text shift on selection
    uint32_t tcol = HEX_TEXT_DIM;
    uint32_t vcol = HEX_ACCENT;

    if (sel && editing) {
        bg = HEX_CARD_EDIT;
        border = HEX_AMBER;
        tcol = HEX_AMBER;
        vcol = HEX_AMBER;
    } else if (sel) {
        bg = HEX_CARD_SEL;
        border = HEX_ACCENT;
        tcol = HEX_TEXT;
        vcol = HEX_GREEN;
    }

    h->ui_obj_set_style(app->row_card[slot], bg, border, 1);
    h->ui_label_set_color(app->row_title[slot], tcol);
    h->ui_label_set_color(app->row_val[slot], vcol);
}

static void clamp_menu_window(app_t *app, int count)
{
    if (count <= 0) { app->cursor = 0; app->view_top = 0; return; }
    if (app->cursor < 0) app->cursor = 0;
    if (app->cursor >= count) app->cursor = count - 1;
    app->view_top = (app->cursor / MENU_PER_PAGE) * MENU_PER_PAGE;
}

static void ui_render_menu(app_t *app, const menu_item_t *items, int count, bool force_rebuild)
{
    const folo_host_api_t *h = app->h;
    clamp_menu_window(app, count);

    if (!h->ui_lock(200)) return;

    char rbuf[24];
    snprintf(rbuf, sizeof(rbuf), "%d/%d WPM",
             (int)app->cfg_wpm, (int)app->cfg_eff_wpm);
    h->ui_label_set_text(app->hdr_left, "M5CODE");
    h->ui_label_set_color(app->hdr_left, HEX_ACCENT);
    h->ui_label_set_text(app->hdr_right, rbuf);

    int total_pages = (count + MENU_PER_PAGE - 1) / MENU_PER_PAGE;
    int cur_page = app->view_top / MENU_PER_PAGE;
    if (total_pages > 1) {
        int track_h = 236;
        int thumb_h = track_h / total_pages;
        if (thumb_h < 24) thumb_h = 24;
        int thumb_y = (cur_page == total_pages - 1) ? (track_h - thumb_h) : (cur_page * thumb_h);
        h->ui_obj_set_hidden(app->sb_track, false);
        h->ui_obj_set_size(app->sb_thumb, 4, thumb_h);
        h->ui_obj_set_pos(app->sb_thumb, 0, thumb_y);
    } else {
        h->ui_obj_set_hidden(app->sb_track, true);
    }

    if (force_rebuild || app->view_top != app->built_top) {
        h->ui_obj_clean(app->body);
        app->built_top = app->view_top;
        app->row_count = 0;

        int start = app->view_top;
        int end = start + MENU_PER_PAGE;
        if (end > count) end = count;

        for (int i = start; i < end; i++) {
            int slot = i - start;
            int y = slot * (ROW_H + ROW_GAP);
            char vbuf[24];
            format_val(&items[i], vbuf, sizeof(vbuf));

            folo_ui_obj_t card = h->ui_box(app->body, 0, y, SAFE_W, ROW_H, HEX_CARD, HEX_CARD, 1, 10);
            folo_ui_obj_t tl   = h->ui_label(card, 8, 10, 124, items[i].label, 16, HEX_TEXT_DIM, FOLO_ALIGN_LEFT);
            folo_ui_obj_t vl   = h->ui_label(card, 110, 10, 98, vbuf, 16, HEX_ACCENT, FOLO_ALIGN_RIGHT);

            app->row_card[slot]  = card;
            app->row_title[slot] = tl;
            app->row_val[slot]   = vl;
            app->row_map[slot]   = i;
            app->row_count++;
            ui_style_row(app, slot, i == app->cursor, app->editing);
        }
    } else {
        for (int slot = 0; slot < app->row_count; slot++) {
            int idx = app->row_map[slot];
            char vbuf[24];
            format_val(&items[idx], vbuf, sizeof(vbuf));
            h->ui_label_set_text(app->row_val[slot], vbuf);
            ui_style_row(app, slot, idx == app->cursor, app->editing);
        }
    }

    h->ui_unlock();
}

static void tts_speak_menu_item(app_t *app, const menu_item_t *it, bool val_only, const char *view_prefix)
{
    const folo_host_api_t *h = app->h;
    if (!h->tts_is_enabled() || !it) return;

    char vbuf[24];
    format_val(it, vbuf, sizeof(vbuf));

    if (val_only) {
        if (vbuf[0]) h->tts_speak(vbuf);
        return;
    }

    char item_str[56];
    if (it->kind == ITEM_ACTION) {
        snprintf(item_str, sizeof(item_str), "%s", it->label);
    } else if (vbuf[0]) {
        snprintf(item_str, sizeof(item_str), "%s %s", it->label, vbuf);
    } else {
        snprintf(item_str, sizeof(item_str), "%s", it->label);
    }

    if (view_prefix && view_prefix[0]) {
        char phrase[80];
        snprintf(phrase, sizeof(phrase), "%s, %s", view_prefix, item_str);
        h->tts_speak(phrase);
    } else {
        h->tts_speak(item_str);
    }
}

static void tts_speak_training_item(app_t *app, const char *item)
{
    const folo_host_api_t *h = app->h;
    if (!h->tts_is_enabled() || !item || !item[0]) return;
    if (app->cfg_lesson == LESSON_WORDS) {
        h->tts_speak(item);
    } else {
        h->tts_spell(item);
    }
}

static void tts_wait_interruptible(app_t *app)
{
    const folo_host_api_t *h = app->h;
    while (h->tts_is_speaking() && !app->stop_req && !app->exit_req) {
        poll_stop_during_play(app);
        if (app->stop_req || app->exit_req) break;
        h->delay_ms(12);
    }
    if (app->stop_req || app->exit_req) {
        h->tts_stop();
    }
}

// ---- Training Playback Screen (Music-player style controls) ----
static void format_revealed_words(const app_t *app, int count, char *buf, size_t buf_sz)
{
    buf[0] = '\0';
    if (count <= 0) return;
    if (count > app->item_total) count = app->item_total;
    for (int i = 0; i < count; i++) {
        size_t cur = strlen(buf);
        size_t add = strlen(app->items[i]) + (cur > 0 ? 1 : 0);
        if (cur + add + 1 >= buf_sz) {
            size_t drop = (cur + add + 1) - buf_sz + 32;
            if (drop > cur) drop = cur;
            memmove(buf, buf + drop, cur - drop + 1);
            cur = strlen(buf);
        }
        if (cur > 0) buf[cur++] = ' ';
        strcpy(buf + cur, app->items[i]);
    }
}

static void run_training_session(app_t *app)
{
    const folo_host_api_t *h = app->h;
    h->tts_stop();
    app->in_training = true;
    session_generate(app);

    static char reveal_buf[512];

    char lbuf[24], rbuf[24];
    if (app->cfg_lesson == LESSON_LETTER_GROUPS)
        snprintf(lbuf, sizeof(lbuf), "Ltr(%d/%d)", (int)app->cfg_length, app->item_total);
    else if (app->cfg_lesson == LESSON_WORDS)
        snprintf(lbuf, sizeof(lbuf), "Words(%d)", app->item_total);
    else
        snprintf(lbuf, sizeof(lbuf), "Call(%d)", app->item_total);
    snprintf(rbuf, sizeof(rbuf), "%d/%d",
             (int)app->cfg_wpm, (int)app->cfg_eff_wpm);

    folo_ui_obj_t icon_play = NULL;
    folo_ui_obj_t icon_pause = NULL;
    folo_ui_obj_t count_lbl = NULL;
    folo_ui_obj_t text_lbl = NULL;

    if (h->ui_lock(200)) {
        h->ui_label_set_text(app->hdr_left, lbuf);
        h->ui_label_set_color(app->hdr_left, HEX_AMBER);
        h->ui_label_set_text(app->hdr_right, rbuf);
        h->ui_obj_set_hidden(app->sb_track, true);
        h->ui_obj_clean(app->body);
        app->built_top = -1;

        // Frameless word area aligned to global grid x=20..220 (8..208 inside body)
        text_lbl   = h->ui_label(app->body, 8, 4, 200,
                                 app->cfg_worddisp == 1 ? "Listen carefully..." : "",
                                 16, app->cfg_worddisp == 1 ? HEX_TEXT_DIM : HEX_TEXT, FOLO_ALIGN_LEFT);

        // Bottom status row aligned to x=20 (8 inside body): normal white play / amber pause, fixed counter
        icon_play  = h->ui_mono_bitmap(app->body, 8, 236, 12, 12, ICON_PLAY_12, HEX_TEXT, HEX_BG);
        icon_pause = h->ui_mono_bitmap(app->body, 8, 236, 12, 12, ICON_PAUSE_12, HEX_AMBER, HEX_BG);
        h->ui_obj_set_hidden(icon_pause, true);

        count_lbl  = h->ui_label(app->body, 26, 233, 80, "", 16, HEX_TEXT, FOLO_ALIGN_LEFT);
        h->ui_unlock();
    }

    int eff_dot_ms = 1200 / (int)app->cfg_eff_wpm;
    int word_gap_ms = 7 * eff_dot_ms * (1 + (int)app->cfg_extra_ws);

    int idx = 0;
    int revealed = 0;
    bool paused = false;
    bool finished = false;
    bool lesson_spoken = false;
    bool speak_on_pause = false;
    bool exit_training = false;
    uint32_t last_prev_ms = 0;
    uint32_t ok_pause_ms = 0; // Tracks physical OK click timestamp for double-click readout

    while (!exit_training && !app->exit_req) {
        if (paused || finished) {
            app->playing = false;
            if (h->ui_lock(150)) {
                char st[16];
                h->ui_obj_set_hidden(icon_play, true);
                h->ui_obj_set_hidden(icon_pause, false);
                if (finished) {
                    snprintf(st, sizeof(st), "%d/%d", app->item_total, app->item_total);
                    format_revealed_words(app, revealed, reveal_buf, sizeof(reveal_buf));
                    h->ui_label_set_color(text_lbl, HEX_TEXT);
                    h->ui_label_set_text(text_lbl, reveal_buf);
                } else {
                    snprintf(st, sizeof(st), "%d/%d", idx + 1, app->item_total);
                    if (speak_on_pause && app->cfg_worddisp == 0) {
                        format_revealed_words(app, revealed, reveal_buf, sizeof(reveal_buf));
                        h->ui_label_set_color(text_lbl, HEX_TEXT);
                        h->ui_label_set_text(text_lbl, reveal_buf);
                    }
                }
                h->ui_label_set_text(count_lbl, st);
                h->ui_unlock();
            }

            if (speak_on_pause) {
                speak_on_pause = false;
                if (h->tts_is_enabled()) {
                    tts_speak_training_item(app, app->items[idx]);
                }
            }

            // Auto readout for Word Display = Lesson only when Readout = Auto (1)
            int speak_idx = 0;
            uint32_t next_speak_ms = 0;
            bool speaking_lesson = (finished && app->cfg_worddisp == 1 && app->cfg_readout == 1 &&
                                    !lesson_spoken && h->tts_is_enabled());
            if (speaking_lesson) {
                lesson_spoken = true;
                next_speak_ms = h->millis() + 120;
            }

            while (paused || finished) {
                if (speaking_lesson && !h->tts_is_speaking()) {
                    if (speak_idx < revealed) {
                        if ((int32_t)(h->millis() - next_speak_ms) >= 0) {
                            tts_speak_training_item(app, app->items[speak_idx++]);
                            next_speak_ms = h->millis() + 180;
                        }
                    } else {
                        speaking_lesson = false;
                    }
                }

                folo_app_input_t in;
                if (!h->poll_input(&in, 25)) continue;
                tr_cmd_t cmd = map_training_input(app, &in);

                // Physical OK double-click -> manual readout (TR_SPEAK)
                if (!in.from_remote && in.key == FOLO_IN_OK) {
                    uint32_t now = h->millis();
                    if (ok_pause_ms != 0 && (now - ok_pause_ms) <= 380U) {
                        // 2nd click right after pausing CW -> speak current word!
                        ok_pause_ms = 0;
                        cmd = TR_SPEAK;
                    } else {
                        ok_pause_ms = 0;
                        // Wait briefly (300 ms) to see if user double-clicks OK while already paused/finished
                        uint32_t dl = now + 300U;
                        while ((int32_t)(dl - h->millis()) > 0) {
                            folo_app_input_t in2;
                            int32_t rem = (int32_t)(dl - h->millis());
                            if (rem <= 0) break;
                            if (h->poll_input(&in2, (uint32_t)(rem > 25 ? 25 : rem))) {
                                if (!in2.from_remote && in2.key == FOLO_IN_OK) {
                                    cmd = TR_SPEAK;
                                } else {
                                    cmd = map_training_input(app, &in2);
                                }
                                break;
                            }
                        }
                    }
                } else if (cmd != TR_NONE) {
                    ok_pause_ms = 0;
                }

                if (cmd != TR_NONE && speaking_lesson) {
                    speaking_lesson = false;
                    h->tts_stop();
                }
                if (cmd == TR_EXIT) {
                    h->tts_stop();
                    exit_training = true;
                    break;
                } else if (cmd == TR_SPEAK) {
                    h->tts_stop();
                    if (finished) {
                        speak_idx = 0;
                        speaking_lesson = (revealed > 0 && h->tts_is_enabled());
                        next_speak_ms = h->millis();
                    } else if (h->tts_is_enabled()) {
                        if (app->cfg_worddisp == 0 && idx + 1 > revealed) {
                            revealed = idx + 1;
                            if (h->ui_lock(100)) {
                                format_revealed_words(app, revealed, reveal_buf, sizeof(reveal_buf));
                                h->ui_label_set_color(text_lbl, HEX_TEXT);
                                h->ui_label_set_text(text_lbl, reveal_buf);
                                h->ui_unlock();
                            }
                        }
                        tts_speak_training_item(app, app->items[idx]);
                    }
                } else if (cmd == TR_TOGGLE_PAUSE) {
                    h->tts_stop();
                    if (finished) {
                        idx = 0;
                        finished = false;
                        lesson_spoken = false;
                    }
                    paused = false;
                    break;
                } else if (cmd == TR_PREV) {
                    h->tts_stop();
                    uint32_t now = h->millis();
                    if (finished) {
                        idx = app->item_total - 1;
                        finished = false;
                        lesson_spoken = false;
                        last_prev_ms = now;
                    } else if (last_prev_ms != 0 && (now - last_prev_ms) <= 1200U) {
                        if (idx > 0) idx--;
                        last_prev_ms = now;
                    } else {
                        last_prev_ms = now;
                    }
                    paused = false;
                    break;
                } else if (cmd == TR_NEXT) {
                    h->tts_stop();
                    last_prev_ms = 0;
                    if (finished || idx + 1 >= app->item_total) {
                        session_generate(app);
                        idx = 0;
                        revealed = 0;
                        finished = false;
                        lesson_spoken = false;
                        if (h->ui_lock(100)) {
                            h->ui_label_set_color(text_lbl, app->cfg_worddisp == 1 ? HEX_TEXT_DIM : HEX_TEXT);
                            h->ui_label_set_text(text_lbl, app->cfg_worddisp == 1 ? "Listen carefully..." : "");
                            h->ui_unlock();
                        }
                    } else {
                        idx++;
                    }
                    paused = false;
                    break;
                }
            }
            continue;
        }

        // Playing word at `idx`
        app->stop_req = false;
        app->tr_cmd = TR_NONE;
        app->playing = true;

        if (h->ui_lock(100)) {
            char st[16];
            snprintf(st, sizeof(st), "%d/%d", idx + 1, app->item_total);
            h->ui_obj_set_hidden(icon_pause, true);
            h->ui_obj_set_hidden(icon_play, false);
            h->ui_label_set_text(count_lbl, st);
            h->ui_unlock();
        }

        // Short leading silence before starting this word
        cw_play_silence(app, 60);
        if (!app->stop_req) {
            cw_play_string(app, app->items[idx]);
        }

        // If word finished naturally (not interrupted), reveal it; auto-speak only if Readout == Auto
        if (!app->stop_req) {
            if (idx + 1 > revealed) revealed = idx + 1;
            cw_play_silence(app, 45);
            if (!app->stop_req && app->cfg_worddisp == 0) {
                if (h->ui_lock(100)) {
                    format_revealed_words(app, revealed, reveal_buf, sizeof(reveal_buf));
                    h->ui_label_set_color(text_lbl, HEX_TEXT);
                    h->ui_label_set_text(text_lbl, reveal_buf);
                    h->ui_unlock();
                }
                if (app->cfg_readout == 1 && h->tts_is_enabled()) {
                    tts_speak_training_item(app, app->items[idx]);
                    tts_wait_interruptible(app);
                }
            }
            if (!app->stop_req && idx + 1 < app->item_total) {
                int rem_gap = word_gap_ms - 45;
                if (rem_gap > 0) cw_play_silence(app, rem_gap);
            }
        }

        // Handle interruption command or advance to next word
        if (app->stop_req) {
            h->audio_flush_silence();
            tr_cmd_t cmd = app->tr_cmd;
            app->tr_cmd = TR_NONE;
            app->stop_req = false;

            if (cmd == TR_EXIT) {
                exit_training = true;
            } else if (cmd == TR_TOGGLE_PAUSE) {
                ok_pause_ms = h->millis();
                paused = true;
            } else if (cmd == TR_SPEAK) {
                if (app->cfg_worddisp == 0 && idx + 1 > revealed) revealed = idx + 1;
                speak_on_pause = true;
                paused = true;
            } else if (cmd == TR_PREV) {
                uint32_t now = h->millis();
                if (last_prev_ms != 0 && (now - last_prev_ms) <= 1200U) {
                    if (idx > 0) idx--;
                }
                last_prev_ms = now;
            } else if (cmd == TR_NEXT) {
                last_prev_ms = 0;
                if (idx + 1 < app->item_total) {
                    idx++;
                } else {
                    session_generate(app);
                    idx = 0;
                    revealed = 0;
                    if (h->ui_lock(100)) {
                        h->ui_label_set_color(text_lbl, app->cfg_worddisp == 1 ? HEX_TEXT_DIM : HEX_TEXT);
                        h->ui_label_set_text(text_lbl, app->cfg_worddisp == 1 ? "Listen carefully..." : "");
                        h->ui_unlock();
                    }
                }
            }
        } else {
            last_prev_ms = 0;
            if (idx + 1 < app->item_total) {
                idx++;
            } else {
                h->audio_flush_silence();
                finished = true;
            }
        }
    }

    h->audio_flush_silence();
    app->playing = false;
    app->in_training = false;
    app->built_top = -1;
}

// ---- ELF App Entry Point ----
__attribute__((visibility("default")))
int folo_app_main(const folo_host_api_t *host)
{
    if (!host || host->api_version < FOLO_HOST_API_VERSION) {
        return -1;
    }

    static app_t s_app;
    memset(&s_app, 0, sizeof(s_app));
    s_app.h = host;
    s_app.built_top = -1;

    host->log_info(TAG, "M5Code ELF started!");
    cw_audio_init(&s_app);
    settings_load(&s_app);

    static menu_item_t items[14];
    int item_count = build_menu_items(&s_app, items);

    ui_init_shell(&s_app);
    ui_render_menu(&s_app, items, item_count, true);
    tts_speak_menu_item(&s_app, &items[s_app.cursor], false, "M5Code");

    while (!s_app.exit_req) {
        folo_app_input_t in;
        if (host->poll_input(&in, 50)) {
            menu_item_t *it = &items[s_app.cursor];

            if (!s_app.editing) {
                if (in.key == FOLO_IN_UP) {
                    s_app.cursor = (s_app.cursor + item_count - 1) % item_count;
                    sfx_arrow(&s_app);
                    ui_render_menu(&s_app, items, item_count, false);
                    tts_speak_menu_item(&s_app, &items[s_app.cursor], false, NULL);
                } else if (in.key == FOLO_IN_DOWN) {
                    s_app.cursor = (s_app.cursor + 1) % item_count;
                    sfx_arrow(&s_app);
                    ui_render_menu(&s_app, items, item_count, false);
                    tts_speak_menu_item(&s_app, &items[s_app.cursor], false, NULL);
                } else if ((in.key == FOLO_IN_LEFT || in.key == FOLO_IN_RIGHT) &&
                           it->kind != ITEM_ACTION && it->val) {
                    // Remote LEFT/RIGHT adjusts value directly without entering edit mode
                    int32_t old_v = *it->val;
                    if (in.key == FOLO_IN_RIGHT) {
                        if (it->kind == ITEM_ENUM) *it->val = (*it->val + 1) % it->opt_count;
                        else *it->val = clamp_i32(*it->val + it->step, it->min_v, it->max_v);
                    } else {
                        if (it->kind == ITEM_ENUM) *it->val = (*it->val + it->opt_count - 1) % it->opt_count;
                        else *it->val = clamp_i32(*it->val - it->step, it->min_v, it->max_v);
                    }
                    if (s_app.cfg_eff_wpm > s_app.cfg_wpm) s_app.cfg_eff_wpm = s_app.cfg_wpm;
                    if (*it->val != old_v) {
                        settings_save(&s_app);
                    }
                    sfx_arrow(&s_app);
                    ui_render_menu(&s_app, items, item_count, false);
                    tts_speak_menu_item(&s_app, it, true, NULL);
                } else if (in.key == FOLO_IN_BACK) {
                    sfx_select(&s_app);
                    s_app.exit_req = true;
                } else if (in.key == FOLO_IN_OK) {
                    sfx_select(&s_app);
                    if (it->kind == ITEM_ACTION) {
                        if (it->action_id == ACT_TRAINING) {
                            run_training_session(&s_app);
                            ui_render_menu(&s_app, items, item_count, true);
                            tts_speak_menu_item(&s_app, &items[s_app.cursor], false, "M5Code");
                        } else if (it->action_id == ACT_EXIT_OS) {
                            s_app.exit_req = true;
                        }
                    } else {
                        s_app.editing = true;
                        ui_render_menu(&s_app, items, item_count, false);
                        host->tts_speak("Selected");
                    }
                }
            } else {
                int32_t old_v = it->val ? *it->val : 0;
                if (in.key == FOLO_IN_UP || in.key == FOLO_IN_RIGHT) {
                    if (it->val) {
                        if (it->kind == ITEM_ENUM) *it->val = (*it->val + 1) % it->opt_count;
                        else *it->val = clamp_i32(*it->val + it->step, it->min_v, it->max_v);
                    }
                    sfx_arrow(&s_app);
                } else if (in.key == FOLO_IN_DOWN || in.key == FOLO_IN_LEFT) {
                    if (it->val) {
                        if (it->kind == ITEM_ENUM) *it->val = (*it->val + it->opt_count - 1) % it->opt_count;
                        else *it->val = clamp_i32(*it->val - it->step, it->min_v, it->max_v);
                    }
                    sfx_arrow(&s_app);
                } else if (in.key == FOLO_IN_OK || in.key == FOLO_IN_BACK) {
                    s_app.editing = false;
                    sfx_select(&s_app);
                    host->tts_speak("Done");
                }

                if (s_app.cfg_eff_wpm > s_app.cfg_wpm) s_app.cfg_eff_wpm = s_app.cfg_wpm;
                if (it->val && *it->val != old_v) {
                    settings_save(&s_app);
                }
                ui_render_menu(&s_app, items, item_count, false);
                if (s_app.editing) tts_speak_menu_item(&s_app, it, true, NULL);
            }
        }
    }

    settings_save(&s_app);
    host->log_info(TAG, "M5Code ELF exiting cleanly");
    return 0;
}
