#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "host_api.h"

#define TAG "timer"
#define NVS_NS "timer_cfg"

FOLO_APP_META_DEFINE("TIMER", 0);

// Rounded-corner safe geometry matching Host OS / M5CODE / GALLERY (x=20..220)
#define SAFE_X          12
#define SAFE_W          216
#define HEADER_Y        18
#define BODY_Y          46
#define BODY_H          256
#define ROW_H           38
#define ROW_GAP         5

#define HEX_BG          0x000000
#define HEX_CARD        0x141822
#define HEX_CARD_SEL    0x1C2B3E
#define HEX_CARD_EDIT   0x4A1824
#define HEX_BORDER      0x2A3548
#define HEX_ACCENT      0x38BDF8
#define HEX_TEXT        0xF1F5F9
#define HEX_TEXT_DIM    0x94A3B8
#define HEX_TEXT_MUTED  0x5C6A7E
#define HEX_SEG_OFF     0x111722
#define HEX_GREEN       0x34D399
#define HEX_AMBER       0xFBBF24
#define HEX_RED         0xF87171

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef enum {
    RING_CHIME = 0,
    RING_BEEP  = 1,
    RING_BELL  = 2,
    RING_PULSE = 3,
    RING_SILENT = 4,
    RING_COUNT = 5,
} ringtone_id_t;

static const char *const k_ring_names[RING_COUNT] = {
    "Chime", "Beep", "Bell", "Pulse", "Silent"
};

// Fixed-size 12x12 monochrome play/pause/stop icons (matches M5CODE)
static const uint8_t k_icon_play[24] = {
    0x60, 0x00, 0x78, 0x00, 0x7E, 0x00, 0x7F, 0x80,
    0x7F, 0xE0, 0x7F, 0xF0, 0x7F, 0xF0, 0x7F, 0xE0,
    0x7F, 0x80, 0x7E, 0x00, 0x78, 0x00, 0x60, 0x00,
};

static const uint8_t k_icon_pause[24] = {
    0x70, 0xE0, 0x70, 0xE0, 0x70, 0xE0, 0x70, 0xE0,
    0x70, 0xE0, 0x70, 0xE0, 0x70, 0xE0, 0x70, 0xE0,
    0x70, 0xE0, 0x70, 0xE0, 0x70, 0xE0, 0x70, 0xE0,
};

static const uint8_t k_icon_stop[24] = {
    0x00, 0x00, 0x7F, 0xE0, 0x7F, 0xE0, 0x7F, 0xE0,
    0x7F, 0xE0, 0x7F, 0xE0, 0x7F, 0xE0, 0x7F, 0xE0,
    0x7F, 0xE0, 0x7F, 0xE0, 0x7F, 0xE0, 0x00, 0x00,
};

typedef struct {
    const folo_host_api_t *h;
    int32_t cd_sec;      // Countdown duration (10s .. 5940s = 99m)
    int32_t pomo_work;   // Pomodoro work minutes (5 .. 60)
    int32_t pomo_brk;    // Pomodoro break minutes (1 .. 30)
    int32_t pomo_rounds; // Pomodoro rounds (1 .. 8)
    int32_t int_work;    // Interval work seconds (5 .. 300)
    int32_t int_rest;    // Interval rest seconds (0 .. 180)
    int32_t int_rounds;  // Interval rounds (1 .. 30)
    int32_t ringtone;    // ringtone_id_t
    int cursor;
    bool editing;
} timer_app_t;

// ============================================================================
// Persistent NVS Config
// ============================================================================
static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void cfg_load(timer_app_t *a)
{
    const folo_host_api_t *h = a->h;
    a->cd_sec      = clamp_i32(h->kv_get_i32(NVS_NS, "cd_sec",  300), 10, 5940);
    a->pomo_work   = clamp_i32(h->kv_get_i32(NVS_NS, "pm_wrk",   25), 5, 60);
    a->pomo_brk    = clamp_i32(h->kv_get_i32(NVS_NS, "pm_brk",    5), 1, 30);
    a->pomo_rounds = clamp_i32(h->kv_get_i32(NVS_NS, "pm_rnd",    4), 1, 8);
    a->int_work    = clamp_i32(h->kv_get_i32(NVS_NS, "in_wrk",   20), 5, 300);
    a->int_rest    = clamp_i32(h->kv_get_i32(NVS_NS, "in_rst",   10), 0, 180);
    a->int_rounds  = clamp_i32(h->kv_get_i32(NVS_NS, "in_rnd",    8), 1, 30);
    a->ringtone    = clamp_i32(h->kv_get_i32(NVS_NS, "ring",      0), 0, RING_COUNT - 1);
}

static void cfg_save(timer_app_t *a)
{
    const folo_host_api_t *h = a->h;
    h->kv_set_i32(NVS_NS, "cd_sec", a->cd_sec);
    h->kv_set_i32(NVS_NS, "pm_wrk", a->pomo_work);
    h->kv_set_i32(NVS_NS, "pm_brk", a->pomo_brk);
    h->kv_set_i32(NVS_NS, "pm_rnd", a->pomo_rounds);
    h->kv_set_i32(NVS_NS, "in_wrk", a->int_work);
    h->kv_set_i32(NVS_NS, "in_rst", a->int_rest);
    h->kv_set_i32(NVS_NS, "in_rnd", a->int_rounds);
    h->kv_set_i32(NVS_NS, "ring",   a->ringtone);
}

// ============================================================================
// Synthesized Ringtones (pure PCM @ 16 kHz, smooth envelopes, zero glitches)
// ============================================================================
static void sfx_click(const folo_host_api_t *h)
{
    if (!h->tts_is_enabled()) h->play_tone(1250, 16);
}

static void sfx_ok(const folo_host_api_t *h)
{
    if (!h->tts_is_enabled()) h->play_tone(920, 26);
}

static void synth_tone(const folo_host_api_t *h, float f1, float f2, int dur_ms,
                       float amp, bool decay_exp)
{
    if (h->get_volume() == 0 || dur_ms <= 0) return;
    int sr = (int)h->audio_sample_rate();
    if (sr <= 0) sr = 16000;
    int total = (sr * dur_ms) / 1000;
    int16_t buf[240];
    float ph1 = 0.0f, ph2 = 0.0f;
    float dph1 = 2.0f * (float)M_PI * f1 / (float)sr;
    float dph2 = 2.0f * (float)M_PI * f2 / (float)sr;
    int attack = sr / 200;  // 5 ms
    int release = sr / 100; // 10 ms
    int done = 0;

    while (done < total) {
        int n = total - done;
        if (n > 240) n = 240;
        for (int i = 0; i < n; i++) {
            int pos = done + i;
            float env = 1.0f;
            if (pos < attack) {
                env = (float)pos / (float)attack;
            } else if (decay_exp) {
                float t = (float)(pos - attack) / (float)(total > attack ? (total - attack) : 1);
                env = (1.0f - t) * (1.0f - t);
            } else if (pos > total - release) {
                env = (float)(total - pos) / (float)release;
            }
            float s = sinf(ph1);
            if (f2 > 0.0f) s = s * 0.72f + sinf(ph2) * 0.28f;
            int32_t v = (int32_t)(s * env * amp * 24000.0f);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            buf[i] = (int16_t)v;
            ph1 += dph1;
            if (ph1 > 6.2831853f) ph1 -= 6.2831853f;
            ph2 += dph2;
            if (ph2 > 6.2831853f) ph2 -= 6.2831853f;
        }
        h->audio_write_pcm_mono(buf, (size_t)n);
        done += n;
    }
}

static void synth_silence(const folo_host_api_t *h, int dur_ms)
{
    if (dur_ms <= 0) return;
    int sr = (int)h->audio_sample_rate();
    if (sr <= 0) sr = 16000;
    int total = (sr * dur_ms) / 1000;
    int16_t z[240];
    memset(z, 0, sizeof(z));
    while (total > 0) {
        int n = total > 240 ? 240 : total;
        h->audio_write_pcm_mono(z, (size_t)n);
        total -= n;
    }
}

static void play_ringtone(const folo_host_api_t *h, int32_t ring_id, bool short_preview)
{
    if (ring_id == RING_SILENT || h->get_volume() == 0) return;
    h->tts_stop();
    switch (ring_id) {
    case RING_CHIME:
        synth_tone(h, 523.25f, 1046.5f, 95, 0.85f, true);
        synth_silence(h, 20);
        synth_tone(h, 659.25f, 1318.5f, 95, 0.85f, true);
        synth_silence(h, 20);
        synth_tone(h, 783.99f, 1567.98f, short_preview ? 160 : 120, 0.90f, true);
        if (!short_preview) {
            synth_silence(h, 20);
            synth_tone(h, 1046.5f, 2093.0f, 240, 0.95f, true);
        }
        break;
    case RING_BEEP: {
        int reps = short_preview ? 2 : 3;
        for (int i = 0; i < reps; i++) {
            synth_tone(h, 2350.0f, 0.0f, 65, 0.80f, false);
            if (i + 1 < reps) synth_silence(h, 55);
        }
        break;
    }
    case RING_BELL:
        synth_tone(h, 880.0f, 1760.0f, short_preview ? 240 : 340, 0.92f, true);
        if (!short_preview) {
            synth_silence(h, 40);
            synth_tone(h, 1174.66f, 2349.32f, 320, 0.88f, true);
        }
        break;
    case RING_PULSE:
        synth_tone(h, 740.0f, 0.0f, 75, 0.85f, false);
        synth_silence(h, 30);
        synth_tone(h, 1108.73f, 0.0f, short_preview ? 120 : 140, 0.90f, false);
        if (!short_preview) {
            synth_silence(h, 45);
            synth_tone(h, 740.0f, 0.0f, 75, 0.85f, false);
            synth_silence(h, 30);
            synth_tone(h, 1480.0f, 0.0f, 160, 0.92f, true);
        }
        break;
    default:
        break;
    }
    h->audio_flush_silence();
}

static void play_phase_chime(const folo_host_api_t *h, bool to_work)
{
    if (h->get_volume() == 0) return;
    if (to_work) {
        synth_tone(h, 784.0f, 0.0f, 70, 0.82f, false);
        synth_silence(h, 20);
        synth_tone(h, 1175.0f, 0.0f, 120, 0.88f, true);
    } else {
        synth_tone(h, 988.0f, 0.0f, 75, 0.82f, false);
        synth_silence(h, 20);
        synth_tone(h, 659.0f, 0.0f, 140, 0.85f, true);
    }
    h->audio_flush_silence();
}

// ============================================================================
// Spoken Duration Formatting (fits voice.pak cleanly)
// ============================================================================
static void format_dur_short(int32_t sec, char *out, size_t sz)
{
    if (sec < 60) {
        snprintf(out, sz, "%lds", (long)sec);
    } else if (sec % 60 == 0) {
        snprintf(out, sz, "%ldm", (long)(sec / 60));
    } else {
        snprintf(out, sz, "%ld:%02ld", (long)(sec / 60), (long)(sec % 60));
    }
}

static void format_dur_spoken(int32_t sec, char *out, size_t sz)
{
    int32_t m = sec / 60;
    int32_t s = sec % 60;
    if (m > 0 && s > 0) {
        snprintf(out, sz, "%ld %s %ld %s",
                 (long)m, m == 1 ? "minute" : "minutes",
                 (long)s, s == 1 ? "second" : "seconds");
    } else if (m > 0) {
        snprintf(out, sz, "%ld %s", (long)m, m == 1 ? "minute" : "minutes");
    } else {
        snprintf(out, sz, "%ld %s", (long)s, s == 1 ? "second" : "seconds");
    }
}

static void speak_with_view(const folo_host_api_t *h, const char *view, const char *body)
{
    if (!h->tts_is_enabled() || !body || !body[0]) return;
    if (view && view[0]) {
        char buf[96];
        snprintf(buf, sizeof(buf), "%s, %s", view, body);
        h->tts_speak(buf);
    } else {
        h->tts_speak(body);
    }
}

// ============================================================================
// Circular Progress Ring + JetBrains Mono 36px Clock Widget
// ============================================================================
typedef struct {
    folo_ui_obj_t arc;
    folo_ui_obj_t time_lbl;
    int last_mm;
    int last_ss;
    int last_val;
    uint32_t last_arc_col;
    uint32_t last_txt_col;
} ring_clock_t;

static void ring_clock_create(const folo_host_api_t *h, ring_clock_t *ck,
                              int size, int y, int32_t max_v, int32_t init_v, uint32_t ind_col)
{
    memset(ck, 0, sizeof(*ck));
    ck->last_mm = -1;
    ck->last_ss = -1;
    ck->last_val = -1;
    ck->last_arc_col = ind_col;
    ck->last_txt_col = HEX_TEXT;

    int x = (FOLO_DISP_W - size) / 2;
    ck->arc = h->ui_arc(NULL, x, y, size, 7, 0, max_v, init_v, 0x1A2232, ind_col);
    int ty = y + (size - 37) / 2;
    ck->time_lbl = h->ui_label(NULL, x, ty, size, "00:00", 36, HEX_TEXT, FOLO_ALIGN_CENTER);
}

static void ring_clock_update(const folo_host_api_t *h, ring_clock_t *ck,
                              int mm, int ss, int32_t arc_val,
                              uint32_t txt_col, uint32_t arc_col)
{
    if (mm < 0) mm = 0;
    if (mm > 99) mm = 99;
    if (ss < 0) ss = 0;
    if (ss > 59) ss = 59;

    if (mm != ck->last_mm || ss != ck->last_ss) {
        char buf[8];
        snprintf(buf, sizeof(buf), "%02d:%02d", mm, ss);
        h->ui_label_set_text(ck->time_lbl, buf);
        ck->last_mm = mm;
        ck->last_ss = ss;
    }
    if (txt_col != ck->last_txt_col) {
        h->ui_label_set_color(ck->time_lbl, txt_col);
        ck->last_txt_col = txt_col;
    }
    if (arc_val != ck->last_val) {
        h->ui_arc_set_value(ck->arc, arc_val);
        ck->last_val = arc_val;
    }
    if (arc_col != ck->last_arc_col) {
        h->ui_arc_set_color(ck->arc, arc_col);
        ck->last_arc_col = arc_col;
    }
}

// Build deduplicated Countdown-only voice announcement milestones (descending seconds):
//   >= 20m : Halfway -> 5m -> 3m -> 1m
//   10-19m : Halfway -> 3m -> 1m
//    3-9m  : Halfway -> 1m
//    1-2m  : Halfway
//    < 1m  : none
static int build_cd_milestones(int32_t total_sec, int32_t marks[4], bool is_half[4])
{
    if (total_sec < 60) return 0;
    int cnt = 0;
    int32_t half = total_sec / 2;
    marks[cnt] = half;
    is_half[cnt] = true;
    cnt++;

    static const struct { int32_t min_total; int32_t mark_sec; } k_fixed[3] = {
        { 1200, 300 }, // 5m when total >= 20m
        {  600, 180 }, // 3m when total >= 10m
        {  180,  60 }, // 1m when total >= 3m
    };
    for (int i = 0; i < 3 && cnt < 4; i++) {
        int32_t m = k_fixed[i].mark_sec;
        if (total_sec >= k_fixed[i].min_total && m < half && (half - m) >= 30) {
            marks[cnt] = m;
            is_half[cnt] = false;
            cnt++;
        }
    }
    return cnt;
}

// ============================================================================
// Common Timer View Header Helpers
// ============================================================================
static void adjust_volume_step(const folo_host_api_t *h, int delta, folo_ui_obj_t vol_lbl)
{
    int v = (int)h->get_volume() + delta;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    h->set_volume((uint8_t)v);
    if (vol_lbl && h->ui_lock(100)) {
        char buf[16];
        snprintf(buf, sizeof(buf), "V%d%%", v);
        h->ui_label_set_text(vol_lbl, buf);
        h->ui_unlock();
    }
    if (v > 0 && !h->tts_is_enabled()) {
        h->play_tone(delta > 0 ? 880 : 660, 22);
    }
}

static int32_t step_countdown_sec(int32_t cur, int dir)
{
    if (dir > 0) {
        if (cur < 60) return cur + 10;
        if (cur < 600) return cur + 60;
        if (cur < 5940) return cur + 300;
        return 5940;
    } else {
        if (cur <= 10) return 10;
        if (cur <= 60) return cur - 10;
        if (cur <= 600) return cur - 60;
        return cur - 300;
    }
}

// ============================================================================
// MODE 1: COUNTDOWN
// ============================================================================
static void run_countdown(timer_app_t *app)
{
    const folo_host_api_t *h = app->h;
    ring_clock_t ck;
    folo_ui_obj_t icon_obj = NULL, vol_lbl = NULL, sub_lbl = NULL, ring_lbl = NULL;

    enum { ST_READY = 0, ST_RUN, ST_PAUSE, ST_RING } state = ST_READY;
    int64_t rem_ms = (int64_t)app->cd_sec * 1000LL;
    uint32_t last_ms = h->millis();
    uint32_t next_ring_ms = 0;
    uint32_t ring_end_ms = 0;

    int32_t marks[4] = {0};
    bool mark_half[4] = {false};
    int mark_cnt = build_cd_milestones(app->cd_sec, marks, mark_half);
    int next_mark = 0;

    if (h->ui_lock(200)) {
        h->ui_clear(HEX_BG);
        h->ui_label(NULL, 20, HEADER_Y - 1, 130, "COUNTDOWN", 16, HEX_ACCENT, FOLO_ALIGN_LEFT);
        char vbuf[16];
        snprintf(vbuf, sizeof(vbuf), "V%u%%", (unsigned)h->get_volume());
        vol_lbl = h->ui_label(NULL, 152, HEADER_Y + 2, 50, vbuf, 12, HEX_TEXT_DIM, FOLO_ALIGN_RIGHT);
        icon_obj = h->ui_mono_bitmap(NULL, 208, HEADER_Y + 1, 12, 12, k_icon_stop, HEX_TEXT_DIM, HEX_BG);
        h->ui_box(NULL, 20, 38, 200, 1, HEX_BORDER, HEX_BORDER, 0, 0);

        // 196x196 circular ring enclosing JetBrains Mono 36px digits
        ring_clock_create(h, &ck, 196, 68, 1000, 1000, HEX_ACCENT);
        sub_lbl  = h->ui_label(NULL, 40, 114, 160, "READY", 14, HEX_TEXT_DIM, FOLO_ALIGN_CENTER);
        ring_lbl = h->ui_label(NULL, 40, 200, 160, k_ring_names[app->ringtone], 12, HEX_TEXT_MUTED, FOLO_ALIGN_CENTER);

        ring_clock_update(h, &ck, (int)(app->cd_sec / 60), (int)(app->cd_sec % 60), 1000, HEX_TEXT, HEX_ACCENT);
        h->ui_unlock();
    }

    char dur_sp[48];
    format_dur_spoken(app->cd_sec, dur_sp, sizeof(dur_sp));
    speak_with_view(h, "Countdown", dur_sp);
    h->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);

    while (1) {
        folo_app_input_t in;
        bool got = h->poll_input(&in, 40);
        uint32_t now = h->millis();

        if (state == ST_RUN) {
            uint32_t dt = now - last_ms;
            last_ms = now;
            rem_ms -= (int64_t)dt;
            if (rem_ms <= 0) {
                rem_ms = 0;
                state = ST_RING;
                h->wake_screen();
                next_ring_ms = now;
                ring_end_ms = now + 30000U;
                if (h->ui_lock(150)) {
                    h->ui_label_set_text(sub_lbl, "DONE");
                    h->ui_label_set_color(sub_lbl, HEX_RED);
                    h->ui_unlock();
                }
            } else if (next_mark < mark_cnt && rem_ms <= (int64_t)marks[next_mark] * 1000LL) {
                // Periodic Countdown voice milestone (stays quiet/screen-off friendly, no 3-2-1 ticks)
                int32_t m_sec = marks[next_mark];
                bool is_h = mark_half[next_mark];
                next_mark++;
                if (h->tts_is_enabled()) {
                    char msp[48], phrase[72];
                    format_dur_spoken(m_sec, msp, sizeof(msp));
                    if (is_h) snprintf(phrase, sizeof(phrase), "Halfway, %s left", msp);
                    else snprintf(phrase, sizeof(phrase), "%s left", msp);
                    h->tts_speak(phrase);
                }
            }
        } else {
            last_ms = now;
        }

        if (state == ST_RING) {
            if ((int32_t)(now - next_ring_ms) >= 0) {
                play_ringtone(h, app->ringtone, false);
                next_ring_ms = h->millis() + 1000U;
            }
            if ((int32_t)(now - ring_end_ms) >= 0) {
                state = ST_READY;
                rem_ms = (int64_t)app->cd_sec * 1000LL;
                mark_cnt = build_cd_milestones(app->cd_sec, marks, mark_half);
                next_mark = 0;
                h->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);
                if (h->ui_lock(150)) {
                    h->ui_label_set_text(sub_lbl, "READY");
                    h->ui_label_set_color(sub_lbl, HEX_TEXT_DIM);
                    h->ui_unlock();
                }
            }
        }

        if (got) {
            if (state == ST_RING) {
                h->tts_stop();
                state = ST_READY;
                rem_ms = (int64_t)app->cd_sec * 1000LL;
                mark_cnt = build_cd_milestones(app->cd_sec, marks, mark_half);
                next_mark = 0;
                h->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);
                if (h->ui_lock(150)) {
                    h->ui_label_set_text(sub_lbl, "READY");
                    h->ui_label_set_color(sub_lbl, HEX_TEXT_DIM);
                    h->ui_unlock();
                }
                if (in.key == FOLO_IN_BACK) break;
                h->tts_speak("Done");
                continue;
            }

            if (in.key == FOLO_IN_BACK) {
                sfx_ok(h);
                break;
            }

            if (state == ST_READY) {
                if (in.key == FOLO_IN_UP || in.key == FOLO_IN_RIGHT) {
                    app->cd_sec = step_countdown_sec(app->cd_sec, +1);
                    rem_ms = (int64_t)app->cd_sec * 1000LL;
                    cfg_save(app);
                    sfx_click(h);
                    format_dur_spoken(app->cd_sec, dur_sp, sizeof(dur_sp));
                    h->tts_speak(dur_sp);
                } else if (in.key == FOLO_IN_DOWN || in.key == FOLO_IN_LEFT) {
                    app->cd_sec = step_countdown_sec(app->cd_sec, -1);
                    rem_ms = (int64_t)app->cd_sec * 1000LL;
                    cfg_save(app);
                    sfx_click(h);
                    format_dur_spoken(app->cd_sec, dur_sp, sizeof(dur_sp));
                    h->tts_speak(dur_sp);
                } else if (in.key == FOLO_IN_OK) {
                    state = ST_RUN;
                    last_ms = h->millis();
                    mark_cnt = build_cd_milestones(app->cd_sec, marks, mark_half);
                    next_mark = 0;
                    h->set_idle_mode(FOLO_IDLE_SCREEN_OFF);
                    sfx_ok(h);
                    h->tts_speak("Start");
                    if (h->ui_lock(150)) {
                        h->ui_obj_delete(icon_obj);
                        icon_obj = h->ui_mono_bitmap(NULL, 208, HEADER_Y + 1, 12, 12, k_icon_play, HEX_TEXT, HEX_BG);
                        h->ui_label_set_text(sub_lbl, "RUNNING");
                        h->ui_label_set_color(sub_lbl, HEX_ACCENT);
                        h->ui_unlock();
                    }
                }
            } else if (state == ST_RUN || state == ST_PAUSE) {
                if (in.key == FOLO_IN_OK) {
                    if (state == ST_RUN) {
                        state = ST_PAUSE;
                        h->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);
                        h->tts_speak("Pause");
                    } else {
                        state = ST_RUN;
                        last_ms = h->millis();
                        h->set_idle_mode(FOLO_IDLE_SCREEN_OFF);
                        h->tts_speak("Resume");
                    }
                    if (h->ui_lock(150)) {
                        h->ui_obj_delete(icon_obj);
                        icon_obj = h->ui_mono_bitmap(NULL, 208, HEADER_Y + 1, 12, 12,
                                                     state == ST_RUN ? k_icon_play : k_icon_pause,
                                                     state == ST_RUN ? HEX_TEXT : HEX_AMBER, HEX_BG);
                        h->ui_label_set_text(sub_lbl, state == ST_RUN ? "RUNNING" : "PAUSED");
                        h->ui_label_set_color(sub_lbl, state == ST_RUN ? HEX_ACCENT : HEX_AMBER);
                        h->ui_unlock();
                    }
                } else if (in.key == FOLO_IN_LEFT) {
                    state = ST_READY;
                    rem_ms = (int64_t)app->cd_sec * 1000LL;
                    mark_cnt = build_cd_milestones(app->cd_sec, marks, mark_half);
                    next_mark = 0;
                    h->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);
                    h->tts_speak("Reset");
                    if (h->ui_lock(150)) {
                        h->ui_obj_delete(icon_obj);
                        icon_obj = h->ui_mono_bitmap(NULL, 208, HEADER_Y + 1, 12, 12, k_icon_stop, HEX_TEXT_DIM, HEX_BG);
                        h->ui_label_set_text(sub_lbl, "READY");
                        h->ui_label_set_color(sub_lbl, HEX_TEXT_DIM);
                        h->ui_unlock();
                    }
                } else if (in.key == FOLO_IN_RIGHT) {
                    int32_t sec_left = (int32_t)((rem_ms + 999LL) / 1000LL);
                    format_dur_spoken(sec_left, dur_sp, sizeof(dur_sp));
                    h->tts_speak(dur_sp);
                } else if (in.key == FOLO_IN_UP) {
                    adjust_volume_step(h, +5, vol_lbl);
                } else if (in.key == FOLO_IN_DOWN) {
                    adjust_volume_step(h, -5, vol_lbl);
                }
            }
        }

        int32_t disp_sec = (state == ST_READY) ? app->cd_sec : (int32_t)((rem_ms + 999LL) / 1000LL);
        uint32_t txt_col = HEX_TEXT;
        uint32_t arc_col = HEX_ACCENT;
        if (state == ST_PAUSE) { txt_col = HEX_AMBER; arc_col = HEX_AMBER; }
        else if (state == ST_RING) {
            bool flash = (((now / 250U) & 1U) == 0);
            txt_col = flash ? HEX_RED : HEX_AMBER;
            arc_col = flash ? HEX_RED : HEX_AMBER;
        }

        int32_t total_ms = app->cd_sec * 1000;
        int32_t prog = (total_ms > 0) ? (int32_t)((rem_ms * 1000LL) / (int64_t)total_ms) : 0;
        if (prog < 0) prog = 0;
        if (prog > 1000) prog = 1000;

        if (h->ui_lock(60)) {
            ring_clock_update(h, &ck, (int)(disp_sec / 60), (int)(disp_sec % 60), prog, txt_col, arc_col);
            h->ui_unlock();
        }
        (void)ring_lbl;
    }

    h->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);
}

// ============================================================================
// MODE 2: STOPWATCH (60s Circular Sweep Ring + Laps + Voice Readout)
// ============================================================================
static void run_stopwatch(timer_app_t *app)
{
    const folo_host_api_t *h = app->h;
    ring_clock_t ck;
    folo_ui_obj_t icon_obj = NULL, vol_lbl = NULL, tenth_lbl = NULL, lap_lbl[2] = {NULL};

    bool running = false;
    uint32_t elapsed_ms = 0;
    uint32_t last_ms = h->millis();
    uint32_t laps[2] = {0};
    int lap_num = 0;

    if (h->ui_lock(200)) {
        h->ui_clear(HEX_BG);
        h->ui_label(NULL, 20, HEADER_Y - 1, 130, "STOPWATCH", 16, HEX_ACCENT, FOLO_ALIGN_LEFT);
        char vbuf[16];
        snprintf(vbuf, sizeof(vbuf), "V%u%%", (unsigned)h->get_volume());
        vol_lbl = h->ui_label(NULL, 152, HEADER_Y + 2, 50, vbuf, 12, HEX_TEXT_DIM, FOLO_ALIGN_RIGHT);
        icon_obj = h->ui_mono_bitmap(NULL, 208, HEADER_Y + 1, 12, 12, k_icon_stop, HEX_TEXT_DIM, HEX_BG);
        h->ui_box(NULL, 20, 38, 200, 1, HEX_BORDER, HEX_BORDER, 0, 0);

        // 184x184 chronograph sweep ring (0..600 = 0..60.0s) enclosing JetBrains Mono 36px digits
        ring_clock_create(h, &ck, 184, 52, 600, 0, HEX_ACCENT);
        tenth_lbl = h->ui_label(NULL, 40, 174, 160, ".0", 16, HEX_ACCENT, FOLO_ALIGN_CENTER);
        for (int i = 0; i < 2; i++) {
            lap_lbl[i] = h->ui_label(NULL, 20, 248 + i * 22, 200, "", 14,
                                     i == 0 ? HEX_TEXT : HEX_TEXT_DIM, FOLO_ALIGN_CENTER);
        }
        ring_clock_update(h, &ck, 0, 0, 0, HEX_TEXT, HEX_ACCENT);
        h->ui_unlock();
    }

    speak_with_view(h, "Stopwatch", "0 seconds");
    h->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);

    int last_tenth = -1;
    while (1) {
        folo_app_input_t in;
        bool got = h->poll_input(&in, 35);
        uint32_t now = h->millis();

        if (running) {
            elapsed_ms += (now - last_ms);
        }
        last_ms = now;

        if (got) {
            if (in.key == FOLO_IN_BACK) {
                sfx_ok(h);
                break;
            } else if (in.key == FOLO_IN_OK) {
                bool was_zero = (elapsed_ms == 0);
                running = !running;
                last_ms = h->millis();
                h->set_idle_mode(running ? FOLO_IDLE_SCREEN_OFF : FOLO_IDLE_DEEP_SLEEP);
                sfx_ok(h);
                h->tts_speak(running ? (was_zero ? "Start" : "Resume") : "Pause");
                if (h->ui_lock(150)) {
                    h->ui_obj_delete(icon_obj);
                    icon_obj = h->ui_mono_bitmap(NULL, 208, HEADER_Y + 1, 12, 12,
                                                 running ? k_icon_play : k_icon_pause,
                                                 running ? HEX_TEXT : HEX_AMBER, HEX_BG);
                    h->ui_unlock();
                }
            } else if (in.key == FOLO_IN_RIGHT) {
                int32_t esec = (int32_t)(elapsed_ms / 1000U);
                char dsp[48];
                format_dur_spoken(esec, dsp, sizeof(dsp));
                if (running) {
                    lap_num++;
                    laps[1] = laps[0];
                    laps[0] = elapsed_ms;
                    sfx_click(h);
                    char lmsg[64];
                    snprintf(lmsg, sizeof(lmsg), "Lap %d, %s", lap_num, dsp);
                    h->tts_speak(lmsg);
                    if (h->ui_lock(150)) {
                        int show = lap_num < 2 ? lap_num : 2;
                        for (int i = 0; i < show; i++) {
                            uint32_t lm = laps[i];
                            char lb[32];
                            snprintf(lb, sizeof(lb), "L%d  %02u:%02u.%u",
                                     lap_num - i,
                                     (unsigned)((lm / 60000U) % 100U),
                                     (unsigned)((lm / 1000U) % 60U),
                                     (unsigned)((lm / 100U) % 10U));
                            h->ui_label_set_text(lap_lbl[i], lb);
                        }
                        h->ui_unlock();
                    }
                } else {
                    h->tts_speak(dsp);
                }
            } else if (in.key == FOLO_IN_LEFT && !running) {
                elapsed_ms = 0;
                lap_num = 0;
                memset(laps, 0, sizeof(laps));
                last_tenth = -1;
                sfx_click(h);
                h->tts_speak("Reset");
                if (h->ui_lock(150)) {
                    h->ui_obj_delete(icon_obj);
                    icon_obj = h->ui_mono_bitmap(NULL, 208, HEADER_Y + 1, 12, 12, k_icon_stop, HEX_TEXT_DIM, HEX_BG);
                    for (int i = 0; i < 2; i++) h->ui_label_set_text(lap_lbl[i], "");
                    h->ui_unlock();
                }
            } else if (in.key == FOLO_IN_UP) {
                adjust_volume_step(h, +5, vol_lbl);
            } else if (in.key == FOLO_IN_DOWN) {
                adjust_volume_step(h, -5, vol_lbl);
            }
        }

        int tenth = (int)((elapsed_ms / 100U) % 10U);
        int ss = (int)((elapsed_ms / 1000U) % 60U);
        int mm = (int)((elapsed_ms / 60000U) % 100U);
        int32_t sweep = (int32_t)((elapsed_ms % 60000U) / 100U);
        if (tenth != last_tenth || got) {
            last_tenth = tenth;
            uint32_t txt_col = running ? HEX_TEXT : (elapsed_ms > 0 ? HEX_AMBER : HEX_TEXT);
            uint32_t arc_col = running ? HEX_ACCENT : (elapsed_ms > 0 ? HEX_AMBER : HEX_ACCENT);
            if (h->ui_lock(50)) {
                ring_clock_update(h, &ck, mm, ss, sweep, txt_col, arc_col);
                char tb[8];
                snprintf(tb, sizeof(tb), ".%d", tenth);
                h->ui_label_set_text(tenth_lbl, tb);
                h->ui_unlock();
            }
        }
    }

    h->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);
}

// ============================================================================
// Shared Work / Break-Rest Session Runner (for Pomodoro & Interval)
// ============================================================================
static void run_cycle_session(timer_app_t *app, const char *mode_title,
                              int32_t work_sec, int32_t rest_sec, int32_t rounds,
                              const char *rest_label, const char *rest_tts, bool countdown_ticks)
{
    const folo_host_api_t *h = app->h;
    ring_clock_t ck;
    folo_ui_obj_t hdr_lbl = NULL, icon_obj = NULL, vol_lbl = NULL, phase_lbl = NULL, st_lbl = NULL;

    bool in_work = true;
    int32_t cur_round = 1;
    int32_t phase_total_sec = work_sec;
    int64_t rem_ms = (int64_t)work_sec * 1000LL;
    bool paused = false;
    bool ringing = false;
    uint32_t last_ms = h->millis();
    uint32_t next_ring_ms = 0;
    uint32_t ring_end_ms = 0;
    int last_beep_sec = -1;

    if (h->ui_lock(200)) {
        h->ui_clear(HEX_BG);
        hdr_lbl = h->ui_label(NULL, 20, HEADER_Y - 1, 130, mode_title, 16, HEX_ACCENT, FOLO_ALIGN_LEFT);
        char vbuf[16];
        snprintf(vbuf, sizeof(vbuf), "V%u%%", (unsigned)h->get_volume());
        vol_lbl = h->ui_label(NULL, 152, HEADER_Y + 2, 50, vbuf, 12, HEX_TEXT_DIM, FOLO_ALIGN_RIGHT);
        icon_obj = h->ui_mono_bitmap(NULL, 208, HEADER_Y + 1, 12, 12, k_icon_play, HEX_TEXT, HEX_BG);
        h->ui_box(NULL, 20, 38, 200, 1, HEX_BORDER, HEX_BORDER, 0, 0);

        ring_clock_create(h, &ck, 196, 68, 1000, 1000, HEX_ACCENT);
        char pbuf[32];
        snprintf(pbuf, sizeof(pbuf), "WORK %ld/%ld", (long)cur_round, (long)rounds);
        phase_lbl = h->ui_label(NULL, 40, 114, 160, pbuf, 14, HEX_ACCENT, FOLO_ALIGN_CENTER);
        st_lbl    = h->ui_label(NULL, 40, 200, 160, "RUNNING", 12, HEX_TEXT_MUTED, FOLO_ALIGN_CENTER);
        ring_clock_update(h, &ck, (int)(work_sec / 60), (int)(work_sec % 60), 1000, HEX_TEXT, HEX_ACCENT);
        h->ui_unlock();
    }

    h->set_idle_mode(FOLO_IDLE_SCREEN_OFF);
    h->tts_speak("Work");

    while (1) {
        folo_app_input_t in;
        bool got = h->poll_input(&in, 40);
        uint32_t now = h->millis();

        if (!paused && !ringing) {
            uint32_t dt = now - last_ms;
            last_ms = now;
            rem_ms -= (int64_t)dt;

            if (rem_ms <= 0) {
                last_beep_sec = -1;
                if (in_work && rest_sec > 0 && (cur_round < rounds || strcmp(rest_label, "BREAK") == 0)) {
                    in_work = false;
                    phase_total_sec = rest_sec;
                    rem_ms = (int64_t)rest_sec * 1000LL;
                    h->wake_screen();
                    if (app->ringtone != RING_SILENT) play_phase_chime(h, false);
                    h->tts_speak(rest_tts);
                } else if (!in_work && cur_round < rounds) {
                    in_work = true;
                    cur_round++;
                    phase_total_sec = work_sec;
                    rem_ms = (int64_t)work_sec * 1000LL;
                    h->wake_screen();
                    if (app->ringtone != RING_SILENT) play_phase_chime(h, true);
                    h->tts_speak("Work");
                } else if (in_work && rest_sec == 0 && cur_round < rounds) {
                    cur_round++;
                    phase_total_sec = work_sec;
                    rem_ms = (int64_t)work_sec * 1000LL;
                    h->wake_screen();
                    if (app->ringtone != RING_SILENT) play_phase_chime(h, true);
                    h->tts_speak("Work");
                } else {
                    rem_ms = 0;
                    ringing = true;
                    h->wake_screen();
                    next_ring_ms = now;
                    ring_end_ms = now + 30000U;
                }

                if (h->ui_lock(150)) {
                    char pbuf[32];
                    if (ringing) {
                        snprintf(pbuf, sizeof(pbuf), "DONE");
                        h->ui_label_set_color(phase_lbl, HEX_RED);
                        h->ui_label_set_text(st_lbl, "");
                    } else {
                        snprintf(pbuf, sizeof(pbuf), "%s %ld/%ld",
                                 in_work ? "WORK" : rest_label, (long)cur_round, (long)rounds);
                        h->ui_label_set_color(phase_lbl, in_work ? HEX_ACCENT : HEX_GREEN);
                    }
                    h->ui_label_set_text(phase_lbl, pbuf);
                    h->ui_unlock();
                }
            } else if (countdown_ticks) {
                int sec_ceil = (int)((rem_ms + 999LL) / 1000LL);
                if (sec_ceil <= 3 && sec_ceil >= 1 && sec_ceil != last_beep_sec) {
                    last_beep_sec = sec_ceil;
                    if (app->ringtone != RING_SILENT) h->play_tone(880, 35);
                }
            }
        } else {
            last_ms = now;
        }

        if (ringing) {
            if ((int32_t)(now - next_ring_ms) >= 0) {
                play_ringtone(h, app->ringtone, false);
                next_ring_ms = h->millis() + 1000U;
            }
            if ((int32_t)(now - ring_end_ms) >= 0) {
                h->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);
                break;
            }
        }

        if (got) {
            if (ringing) {
                h->tts_stop();
                break;
            }
            if (in.key == FOLO_IN_BACK) {
                sfx_ok(h);
                break;
            } else if (in.key == FOLO_IN_OK) {
                paused = !paused;
                last_ms = h->millis();
                h->set_idle_mode(paused ? FOLO_IDLE_DEEP_SLEEP : FOLO_IDLE_SCREEN_OFF);
                h->tts_speak(paused ? "Pause" : "Resume");
                if (h->ui_lock(150)) {
                    h->ui_obj_delete(icon_obj);
                    icon_obj = h->ui_mono_bitmap(NULL, 208, HEADER_Y + 1, 12, 12,
                                                 paused ? k_icon_pause : k_icon_play,
                                                 paused ? HEX_AMBER : HEX_TEXT, HEX_BG);
                    h->ui_label_set_text(st_lbl, paused ? "PAUSED" : "RUNNING");
                    h->ui_label_set_color(st_lbl, paused ? HEX_AMBER : HEX_TEXT_MUTED);
                    h->ui_unlock();
                }
            } else if (in.key == FOLO_IN_LEFT) {
                rem_ms = (int64_t)phase_total_sec * 1000LL;
                last_beep_sec = -1;
                h->tts_speak("Reset");
            } else if (in.key == FOLO_IN_RIGHT) {
                char dsp[48];
                format_dur_spoken((int32_t)((rem_ms + 999LL) / 1000LL), dsp, sizeof(dsp));
                h->tts_speak(dsp);
            } else if (in.key == FOLO_IN_UP) {
                adjust_volume_step(h, +5, vol_lbl);
            } else if (in.key == FOLO_IN_DOWN) {
                adjust_volume_step(h, -5, vol_lbl);
            }
        }

        int32_t disp_sec = (int32_t)((rem_ms + 999LL) / 1000LL);
        uint32_t txt_col = in_work ? HEX_TEXT : HEX_GREEN;
        uint32_t arc_col = in_work ? HEX_ACCENT : HEX_GREEN;
        if (paused) { txt_col = HEX_AMBER; arc_col = HEX_AMBER; }
        else if (ringing) {
            bool flash = (((now / 250U) & 1U) == 0);
            txt_col = flash ? HEX_RED : HEX_AMBER;
            arc_col = flash ? HEX_RED : HEX_AMBER;
        }

        int32_t tot_ms = phase_total_sec * 1000;
        int32_t prog = (tot_ms > 0) ? (int32_t)((rem_ms * 1000LL) / (int64_t)tot_ms) : 0;
        if (prog < 0) prog = 0;
        if (prog > 1000) prog = 1000;

        if (h->ui_lock(60)) {
            ring_clock_update(h, &ck, (int)(disp_sec / 60), (int)(disp_sec % 60), prog, txt_col, arc_col);
            h->ui_unlock();
        }
        (void)hdr_lbl;
    }

    h->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);
}

// ============================================================================
// Reusable 5-Row Parameter Submenu (for Pomodoro & Interval)
// ============================================================================
typedef struct {
    const char *label;
    const char *tts_label;
    int32_t *val;
    int32_t min_v;
    int32_t max_v;
    int32_t step;
    bool is_minutes; // true=minutes, false=seconds (or plain number when is_count=true)
    bool is_count;
} sub_item_t;

static void sub_format_val(const sub_item_t *it, char *out, size_t sz)
{
    if (!it->val) { out[0] = '\0'; return; }
    if (it->is_count) snprintf(out, sz, "%ld", (long)*it->val);
    else if (it->is_minutes) snprintf(out, sz, "%ldm", (long)*it->val);
    else format_dur_short(*it->val, out, sz);
}

static void sub_speak_item(const folo_host_api_t *h, const sub_item_t *it,
                           bool val_only, const char *view_prefix)
{
    if (!h->tts_is_enabled()) return;
    char vsp[48] = {0};
    if (it->val) {
        if (it->is_count) snprintf(vsp, sizeof(vsp), "%ld", (long)*it->val);
        else if (it->is_minutes) snprintf(vsp, sizeof(vsp), "%ld %s", (long)*it->val, *it->val == 1 ? "minute" : "minutes");
        else format_dur_spoken(*it->val, vsp, sizeof(vsp));
    }
    if (val_only) {
        if (vsp[0]) h->tts_speak(vsp);
        return;
    }
    char body[64];
    if (vsp[0]) snprintf(body, sizeof(body), "%s %s", it->tts_label, vsp);
    else snprintf(body, sizeof(body), "%s", it->tts_label);
    speak_with_view(h, view_prefix, body);
}

static void run_cycle_submenu(timer_app_t *app, const char *title, const char *tts_title,
                              bool is_pomo)
{
    const folo_host_api_t *h = app->h;
    sub_item_t items[5];
    if (is_pomo) {
        items[0] = (sub_item_t){ "Start",  "Start",  NULL,              0,  0, 0, false, false };
        items[1] = (sub_item_t){ "Work",   "Work",   &app->pomo_work,   5, 60, 5, true,  false };
        items[2] = (sub_item_t){ "Break",  "Break",  &app->pomo_brk,    1, 30, 1, true,  false };
        items[3] = (sub_item_t){ "Rounds", "Rounds", &app->pomo_rounds, 1,  8, 1, false, true  };
        items[4] = (sub_item_t){ "Back",   "Back",   NULL,              0,  0, 0, false, false };
    } else {
        items[0] = (sub_item_t){ "Start",  "Start",  NULL,             0,   0, 0, false, false };
        items[1] = (sub_item_t){ "Work",   "Work",   &app->int_work,   5, 300, 5, false, false };
        items[2] = (sub_item_t){ "Rest",   "Rest",   &app->int_rest,   0, 180, 5, false, false };
        items[3] = (sub_item_t){ "Rounds", "Rounds", &app->int_rounds, 1,  30, 1, false, true  };
        items[4] = (sub_item_t){ "Back",   "Back",   NULL,             0,   0, 0, false, false };
    }

    int cur = 0;
    bool editing = false;
    folo_ui_obj_t card[5], tl[5], vl[5];

    bool need_build = true;
    bool first_speak = true;

    while (1) {
        if (need_build) {
            need_build = false;
            if (h->ui_lock(200)) {
                h->ui_clear(HEX_BG);
                h->ui_label(NULL, 20, HEADER_Y - 1, 180, title, 16, HEX_ACCENT, FOLO_ALIGN_LEFT);
                h->ui_box(NULL, 20, 38, 200, 1, HEX_BORDER, HEX_BORDER, 0, 0);
                folo_ui_obj_t body = h->ui_box(NULL, SAFE_X, BODY_Y, SAFE_W, BODY_H, HEX_BG, HEX_BG, 0, 0);
                for (int i = 0; i < 5; i++) {
                    int y = i * (ROW_H + ROW_GAP);
                    char vbuf[16];
                    sub_format_val(&items[i], vbuf, sizeof(vbuf));
                    card[i] = h->ui_box(body, 0, y, SAFE_W, ROW_H, HEX_CARD, HEX_ACCENT, 0, 10);
                    tl[i]   = h->ui_label(card[i], 8, 10, 130, items[i].label, 16, HEX_TEXT_DIM, FOLO_ALIGN_LEFT);
                    vl[i]   = h->ui_label(card[i], 138, 10, 70, vbuf, 16, HEX_ACCENT, FOLO_ALIGN_RIGHT);
                }
                for (int i = 0; i < 5; i++) {
                    bool sel = (i == cur);
                    uint32_t bg = (sel && editing) ? HEX_CARD_EDIT : (sel ? HEX_CARD_SEL : HEX_CARD);
                    uint32_t bc = (sel && editing) ? HEX_RED : HEX_ACCENT;
                    h->ui_obj_set_style(card[i], bg, bc, sel ? 1 : 0);
                    h->ui_label_set_color(tl[i], sel ? HEX_TEXT : HEX_TEXT_DIM);
                }
                h->ui_unlock();
            }
            if (first_speak) {
                first_speak = false;
                sub_speak_item(h, &items[cur], false, tts_title);
            }
        }

        folo_app_input_t in;
        if (!h->poll_input(&in, 50)) continue;

        sub_item_t *it = &items[cur];
        if (!editing) {
            if (in.key == FOLO_IN_UP) {
                cur = (cur + 4) % 5;
                sfx_click(h);
                sub_speak_item(h, &items[cur], false, NULL);
            } else if (in.key == FOLO_IN_DOWN) {
                cur = (cur + 1) % 5;
                sfx_click(h);
                sub_speak_item(h, &items[cur], false, NULL);
            } else if ((in.key == FOLO_IN_LEFT || in.key == FOLO_IN_RIGHT) && it->val) {
                int32_t step = it->step;
                if (!is_pomo && !it->is_count && *it->val >= 60) step = 15;
                *it->val = clamp_i32(*it->val + (in.key == FOLO_IN_RIGHT ? step : -step), it->min_v, it->max_v);
                cfg_save(app);
                sfx_click(h);
                sub_speak_item(h, it, true, NULL);
            } else if (in.key == FOLO_IN_BACK) {
                sfx_ok(h);
                break;
            } else if (in.key == FOLO_IN_OK) {
                sfx_ok(h);
                if (cur == 0) {
                    if (is_pomo) {
                        run_cycle_session(app, "POMODORO",
                                          app->pomo_work * 60, app->pomo_brk * 60,
                                          app->pomo_rounds, "BREAK", "Break", false);
                    } else {
                        run_cycle_session(app, "INTERVAL",
                                          app->int_work, app->int_rest,
                                          app->int_rounds, "REST", "Rest", true);
                    }
                    need_build = true;
                    first_speak = true;
                    continue;
                } else if (cur == 4) {
                    break;
                } else if (it->val) {
                    editing = true;
                    h->tts_speak("Selected");
                }
            }
        } else {
            if (in.key == FOLO_IN_UP || in.key == FOLO_IN_RIGHT) {
                int32_t step = it->step;
                if (!is_pomo && !it->is_count && *it->val >= 60) step = 15;
                *it->val = clamp_i32(*it->val + step, it->min_v, it->max_v);
                cfg_save(app);
                sfx_click(h);
                sub_speak_item(h, it, true, NULL);
            } else if (in.key == FOLO_IN_DOWN || in.key == FOLO_IN_LEFT) {
                int32_t step = it->step;
                if (!is_pomo && !it->is_count && *it->val > 60) step = 15;
                *it->val = clamp_i32(*it->val - step, it->min_v, it->max_v);
                cfg_save(app);
                sfx_click(h);
                sub_speak_item(h, it, true, NULL);
            } else if (in.key == FOLO_IN_OK || in.key == FOLO_IN_BACK) {
                editing = false;
                sfx_ok(h);
                h->tts_speak("Done");
            }
        }

        if (h->ui_lock(150)) {
            for (int i = 0; i < 5; i++) {
                bool sel = (i == cur);
                uint32_t bg = (sel && editing) ? HEX_CARD_EDIT : (sel ? HEX_CARD_SEL : HEX_CARD);
                uint32_t bc = (sel && editing) ? HEX_RED : HEX_ACCENT;
                h->ui_obj_set_style(card[i], bg, bc, sel ? 1 : 0);
                h->ui_label_set_color(tl[i], sel ? HEX_TEXT : HEX_TEXT_DIM);
                char vbuf[16];
                sub_format_val(&items[i], vbuf, sizeof(vbuf));
                h->ui_label_set_text(vl[i], vbuf);
            }
            h->ui_unlock();
        }
    }
}

// ============================================================================
// Main Menu (6 rows, 1 clean page: Countdown, Stopwatch, Pomodoro, Interval, Ringtone, Exit)
// ============================================================================
static void speak_main_item(const timer_app_t *app, const char *view_prefix)
{
    const folo_host_api_t *h = app->h;
    if (!h->tts_is_enabled()) return;
    char body[64];
    switch (app->cursor) {
    case 0: {
        char dsp[40];
        format_dur_spoken(app->cd_sec, dsp, sizeof(dsp));
        snprintf(body, sizeof(body), "Countdown %s", dsp);
        break;
    }
    case 1: snprintf(body, sizeof(body), "Stopwatch"); break;
    case 2: snprintf(body, sizeof(body), "Pomodoro"); break;
    case 3: snprintf(body, sizeof(body), "Interval"); break;
    case 4: snprintf(body, sizeof(body), "Ringtone %s", k_ring_names[app->ringtone]); break;
    default: snprintf(body, sizeof(body), "Exit"); break;
    }
    speak_with_view(h, view_prefix, body);
}

static void get_main_row(const timer_app_t *app, int idx, const char **title,
                         char *val, size_t vsz, uint32_t *vcol)
{
    *vcol = HEX_TEXT_DIM;
    val[0] = '\0';
    switch (idx) {
    case 0:
        *title = "Countdown";
        format_dur_short(app->cd_sec, val, vsz);
        *vcol = HEX_ACCENT;
        break;
    case 1:
        *title = "Stopwatch";
        break;
    case 2:
        *title = "Pomodoro";
        snprintf(val, vsz, "%ld/%ld", (long)app->pomo_work, (long)app->pomo_brk);
        *vcol = HEX_GREEN;
        break;
    case 3:
        *title = "Interval";
        snprintf(val, vsz, "%ld/%ld", (long)app->int_work, (long)app->int_rest);
        *vcol = HEX_AMBER;
        break;
    case 4:
        *title = "Ringtone";
        snprintf(val, vsz, "%s", k_ring_names[app->ringtone]);
        *vcol = (app->ringtone == RING_SILENT) ? HEX_TEXT_MUTED : HEX_TEXT;
        break;
    default:
        *title = "Exit";
        break;
    }
}

__attribute__((visibility("default")))
int folo_app_main(const folo_host_api_t *host)
{
    if (!host || host->api_version < FOLO_HOST_API_VERSION) {
        return -1;
    }

    static timer_app_t s_app;
    memset(&s_app, 0, sizeof(s_app));
    s_app.h = host;
    cfg_load(&s_app);

    host->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);

    folo_ui_obj_t card[6], tl[6], vl[6];
    bool need_build = true;
    bool announce_view = true;

    while (1) {
        if (need_build) {
            need_build = false;
            if (host->ui_lock(200)) {
                host->ui_clear(HEX_BG);
                host->ui_label(NULL, 20, HEADER_Y - 1, 160, "TIMER", 16, HEX_ACCENT, FOLO_ALIGN_LEFT);
                host->ui_box(NULL, 20, 38, 200, 1, HEX_BORDER, HEX_BORDER, 0, 0);
                folo_ui_obj_t body = host->ui_box(NULL, SAFE_X, BODY_Y, SAFE_W, BODY_H, HEX_BG, HEX_BG, 0, 0);

                for (int i = 0; i < 6; i++) {
                    int y = i * (ROW_H + ROW_GAP);
                    const char *title = "";
                    char vbuf[16];
                    uint32_t vcol = HEX_TEXT_DIM;
                    get_main_row(&s_app, i, &title, vbuf, sizeof(vbuf), &vcol);
                    card[i] = host->ui_box(body, 0, y, SAFE_W, ROW_H, HEX_CARD, HEX_ACCENT, 0, 10);
                    tl[i]   = host->ui_label(card[i], 8, 10, 130, title, 16, HEX_TEXT_DIM, FOLO_ALIGN_LEFT);
                    vl[i]   = host->ui_label(card[i], 138, 10, 70, vbuf, 16, vcol, FOLO_ALIGN_RIGHT);
                }
                for (int i = 0; i < 6; i++) {
                    bool sel = (i == s_app.cursor);
                    uint32_t bg = (sel && s_app.editing) ? HEX_CARD_EDIT : (sel ? HEX_CARD_SEL : HEX_CARD);
                    uint32_t bc = (sel && s_app.editing) ? HEX_RED : HEX_ACCENT;
                    host->ui_obj_set_style(card[i], bg, bc, sel ? 1 : 0);
                    host->ui_label_set_color(tl[i], sel ? HEX_TEXT : HEX_TEXT_DIM);
                }
                host->ui_unlock();
            }
            if (announce_view) {
                announce_view = false;
                speak_main_item(&s_app, "Timer");
            }
        }

        folo_app_input_t in;
        if (!host->poll_input(&in, 50)) continue;

        if (!s_app.editing) {
            if (in.key == FOLO_IN_UP) {
                s_app.cursor = (s_app.cursor + 5) % 6;
                sfx_click(host);
                speak_main_item(&s_app, NULL);
            } else if (in.key == FOLO_IN_DOWN) {
                s_app.cursor = (s_app.cursor + 1) % 6;
                sfx_click(host);
                speak_main_item(&s_app, NULL);
            } else if ((in.key == FOLO_IN_LEFT || in.key == FOLO_IN_RIGHT) && s_app.cursor == 4) {
                s_app.ringtone = (s_app.ringtone + (in.key == FOLO_IN_RIGHT ? 1 : (RING_COUNT - 1))) % RING_COUNT;
                cfg_save(&s_app);
                play_ringtone(host, s_app.ringtone, true);
                host->tts_speak(k_ring_names[s_app.ringtone]);
            } else if (in.key == FOLO_IN_BACK) {
                sfx_ok(host);
                break;
            } else if (in.key == FOLO_IN_OK) {
                sfx_ok(host);
                if (s_app.cursor == 0) {
                    run_countdown(&s_app);
                    need_build = true;
                    announce_view = true;
                    continue;
                } else if (s_app.cursor == 1) {
                    run_stopwatch(&s_app);
                    need_build = true;
                    announce_view = true;
                    continue;
                } else if (s_app.cursor == 2) {
                    run_cycle_submenu(&s_app, "POMODORO", "Pomodoro", true);
                    need_build = true;
                    announce_view = true;
                    continue;
                } else if (s_app.cursor == 3) {
                    run_cycle_submenu(&s_app, "INTERVAL", "Interval", false);
                    need_build = true;
                    announce_view = true;
                    continue;
                } else if (s_app.cursor == 4) {
                    s_app.editing = true;
                    host->tts_speak("Selected");
                } else {
                    break;
                }
            }
        } else {
            // Inline Ringtone edit for 3-button control
            if (in.key == FOLO_IN_UP || in.key == FOLO_IN_RIGHT) {
                s_app.ringtone = (s_app.ringtone + 1) % RING_COUNT;
                cfg_save(&s_app);
                play_ringtone(host, s_app.ringtone, true);
                host->tts_speak(k_ring_names[s_app.ringtone]);
            } else if (in.key == FOLO_IN_DOWN || in.key == FOLO_IN_LEFT) {
                s_app.ringtone = (s_app.ringtone + RING_COUNT - 1) % RING_COUNT;
                cfg_save(&s_app);
                play_ringtone(host, s_app.ringtone, true);
                host->tts_speak(k_ring_names[s_app.ringtone]);
            } else if (in.key == FOLO_IN_OK || in.key == FOLO_IN_BACK) {
                s_app.editing = false;
                sfx_ok(host);
                host->tts_speak("Done");
            }
        }

        if (host->ui_lock(150)) {
            for (int i = 0; i < 6; i++) {
                bool sel = (i == s_app.cursor);
                uint32_t bg = (sel && s_app.editing) ? HEX_CARD_EDIT : (sel ? HEX_CARD_SEL : HEX_CARD);
                uint32_t bc = (sel && s_app.editing) ? HEX_RED : HEX_ACCENT;
                host->ui_obj_set_style(card[i], bg, bc, sel ? 1 : 0);
                host->ui_label_set_color(tl[i], sel ? HEX_TEXT : HEX_TEXT_DIM);
                const char *title = "";
                char vbuf[16];
                uint32_t vcol = HEX_TEXT_DIM;
                get_main_row(&s_app, i, &title, vbuf, sizeof(vbuf), &vcol);
                host->ui_label_set_text(vl[i], vbuf);
                host->ui_label_set_color(vl[i], vcol);
            }
            host->ui_unlock();
        }
    }

    host->set_idle_mode(FOLO_IDLE_DEEP_SLEEP);
    return 0;
}
