#include "svc_tts.h"
#include "bsp_audio.h"
#include "svc_storage.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"

static const char *TAG = "svc_tts";

#define VOICE_PAK_PATH      FOLO_STORAGE_MOUNT_POINT "/voice.pak"
#define TTS_MAX_TEXT        160
#define TTS_MAX_PLAN        20
#define TTS_MAX_PRELOAD     32768   // Cap single preload batch at 32 KB (plenty for 10+ clips)
#define TTS_PCM_CHUNK       240     // 15 ms @ 16 kHz (matches I2S DMA descriptor)

typedef struct __attribute__((packed)) {
    char magic[4];
    uint16_t sample_rate;
    uint16_t entry_count;
    uint32_t data_offset;
    uint32_t reserved;
} vpk_header_t;

typedef struct __attribute__((packed)) {
    char key[20];
    uint32_t offset;
    uint32_t length;
} vpk_entry_t;

typedef struct {
    const vpk_entry_t *entry;
    uint16_t gap_before_ms;
} tts_step_t;

typedef struct {
    tts_step_t steps[TTS_MAX_PLAN];
    int count;
} tts_plan_t;

typedef enum {
    TTS_MODE_SPEAK = 0,
    TTS_MODE_SPELL = 1,
} tts_mode_t;

// Standard IMA-ADPCM tables (must match tools/gen_voice_pak.py)
static const int8_t k_ima_index_table[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8,
};

static const int16_t k_ima_step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};

static SemaphoreHandle_t s_lock = NULL;
static SemaphoreHandle_t s_wake = NULL;
static volatile bool s_enabled = true;
static volatile bool s_pending = false;
static volatile bool s_active = false;
static volatile int s_abort = 0;

static char s_req_text[TTS_MAX_TEXT];
static tts_mode_t s_req_mode = TTS_MODE_SPEAK;

// Voice pack index & buffers owned by tts_task
static FILE *s_fp = NULL;
static vpk_entry_t *s_index = NULL;
static uint16_t s_entry_count = 0;

static char s_work_text[TTS_MAX_TEXT];
static int16_t s_pcm_buf[TTS_PCM_CHUNK];
static tts_plan_t s_plan;

static bool load_voice_pack(void)
{
    if (s_fp) return true;

    FILE *fp = fopen(VOICE_PAK_PATH, "rb");
    if (!fp) {
        ESP_LOGW(TAG, "Voice pack not found at %s", VOICE_PAK_PATH);
        return false;
    }

    vpk_header_t hdr;
    if (fread(&hdr, 1, sizeof(hdr), fp) != sizeof(hdr) ||
        memcmp(hdr.magic, "VPK1", 4) != 0 ||
        hdr.sample_rate != 16000 ||
        hdr.entry_count == 0 ||
        hdr.entry_count > 4096) {
        ESP_LOGE(TAG, "Invalid voice pack header in %s", VOICE_PAK_PATH);
        fclose(fp);
        return false;
    }

    size_t idx_bytes = (size_t)hdr.entry_count * sizeof(vpk_entry_t);
    vpk_entry_t *idx = (vpk_entry_t *)malloc(idx_bytes);
    if (!idx) {
        fclose(fp);
        return false;
    }

    if (fread(idx, 1, idx_bytes, fp) != idx_bytes) {
        ESP_LOGE(TAG, "Truncated voice pack index");
        free(idx);
        fclose(fp);
        return false;
    }

    s_fp = fp;
    s_index = idx;
    s_entry_count = hdr.entry_count;
    ESP_LOGI(TAG, "Loaded %s: %u clips (%u B index RAM, 16kHz IMA-ADPCM)",
             VOICE_PAK_PATH, (unsigned)s_entry_count, (unsigned)idx_bytes);
    return true;
}

static const vpk_entry_t *vpk_find(const char *key)
{
    if (!s_index || s_entry_count == 0 || !key || !key[0]) return NULL;
    int lo = 0;
    int hi = (int)s_entry_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        int cmp = strcmp(s_index[mid].key, key);
        if (cmp == 0) return &s_index[mid];
        if (cmp < 0) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

static inline int16_t ima_decode_nibble(uint8_t code, int32_t *predictor, int *step_idx)
{
    int step = k_ima_step_table[*step_idx];
    int diff = step >> 3;
    if (code & 4) diff += step;
    if (code & 2) diff += step >> 1;
    if (code & 1) diff += step >> 2;
    if (code & 8) *predictor -= diff;
    else *predictor += diff;

    if (*predictor > 32767) *predictor = 32767;
    else if (*predictor < -32768) *predictor = -32768;

    *step_idx += k_ima_index_table[code & 0x0F];
    if (*step_idx < 0) *step_idx = 0;
    else if (*step_idx > 88) *step_idx = 88;
    return (int16_t)*predictor;
}

static void write_silence_ms(int ms)
{
    if (ms <= 0 || s_abort) return;
    int total = (16000 * ms) / 1000;
    memset(s_pcm_buf, 0, sizeof(s_pcm_buf));
    int done = 0;
    while (done < total && !s_abort) {
        int chunk = total - done;
        if (chunk > TTS_PCM_CHUNK) chunk = TTS_PCM_CHUNK;
        bsp_audio_write_pcm_mono(s_pcm_buf, (size_t)chunk);
        done += chunk;
    }
}

// Decode & stream an entire clip from RAM (zero Flash/SPIFFS I/O during playback!)
static void stream_adpcm_from_ram(const uint8_t *data, size_t len)
{
    if (!data || len < 4 || s_abort) return;

    int32_t predictor = (int16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
    int step_idx = (int)data[2];
    if (step_idx > 88) step_idx = 88;

    int pcm_n = 0;
    s_pcm_buf[pcm_n++] = (int16_t)predictor;

    for (size_t i = 4; i < len && !s_abort; i++) {
        uint8_t b = data[i];
        s_pcm_buf[pcm_n++] = ima_decode_nibble(b & 0x0F, &predictor, &step_idx);
        if (pcm_n >= TTS_PCM_CHUNK) {
            bsp_audio_write_pcm_mono(s_pcm_buf, (size_t)pcm_n);
            pcm_n = 0;
        }
        s_pcm_buf[pcm_n++] = ima_decode_nibble((b >> 4) & 0x0F, &predictor, &step_idx);
        if (pcm_n >= TTS_PCM_CHUNK) {
            bsp_audio_write_pcm_mono(s_pcm_buf, (size_t)pcm_n);
            pcm_n = 0;
        }
    }

    if (pcm_n > 0 && !s_abort) {
        bsp_audio_write_pcm_mono(s_pcm_buf, (size_t)pcm_n);
    }
}

// Preload all planned clips from SPIFFS into contiguous RAM, then stream glitch-free to I2S
static bool execute_plan(const tts_plan_t *plan)
{
    if (!plan || plan->count <= 0 || !s_fp || s_abort) return false;

    int pos = 0;
    bool any_played = false;

    while (pos < plan->count && !s_abort) {
        // Group consecutive clips up to TTS_MAX_PRELOAD bytes into one RAM batch
        int batch_end = pos;
        size_t total_bytes = 0;
        while (batch_end < plan->count) {
            size_t clen = plan->steps[batch_end].entry->length;
            if (batch_end > pos && total_bytes + clen > TTS_MAX_PRELOAD) break;
            total_bytes += clen;
            batch_end++;
        }

        uint8_t *ram_buf = (uint8_t *)malloc(total_bytes);
        if (!ram_buf) {
            ESP_LOGW(TAG, "OOM preloading %u B for TTS", (unsigned)total_bytes);
            break;
        }

        // Phase 1: Read all ADPCM bytes from SPIFFS into RAM before touching I2S
        size_t offsets[TTS_MAX_PLAN];
        size_t lengths[TTS_MAX_PLAN];
        size_t cur = 0;
        for (int i = pos; i < batch_end && !s_abort; i++) {
            const vpk_entry_t *e = plan->steps[i].entry;
            offsets[i] = cur;
            lengths[i] = 0;
            if (fseek(s_fp, (long)e->offset, SEEK_SET) == 0) {
                size_t got = fread(ram_buf + cur, 1, e->length, s_fp);
                lengths[i] = got;
                cur += got;
            }
        }

        // Phase 2: Pure RAM-to-DMA streaming (zero Flash stalls!)
        for (int i = pos; i < batch_end && !s_abort; i++) {
            if (lengths[i] < 4) continue;
            if (any_played && plan->steps[i].gap_before_ms > 0) {
                write_silence_ms(plan->steps[i].gap_before_ms);
            }
            if (s_abort) break;
            stream_adpcm_from_ram(ram_buf + offsets[i], lengths[i]);
            any_played = true;
        }

        free(ram_buf);
        pos = batch_end;
    }

    return any_played;
}

static bool plan_add_key(tts_plan_t *plan, const char *key, uint16_t gap_ms)
{
    if (plan->count >= TTS_MAX_PLAN) return false;
    const vpk_entry_t *e = vpk_find(key);
    if (!e) return false;
    plan->steps[plan->count].entry = e;
    plan->steps[plan->count].gap_before_ms = gap_ms;
    plan->count++;
    return true;
}

static void plan_add_number(tts_plan_t *plan, int n, uint16_t first_gap_ms)
{
    char buf[16];
    if (n < 0) {
        plan_add_key(plan, "minus", first_gap_ms);
        n = -n;
        first_gap_ms = 20;
    }
    if (n <= 20 || n == 100) {
        snprintf(buf, sizeof(buf), "%d", n);
        plan_add_key(plan, buf, first_gap_ms);
        return;
    }
    if (n >= 100 && n <= 999) {
        int h = n / 100;
        int r = n % 100;
        snprintf(buf, sizeof(buf), "%d", h);
        plan_add_key(plan, buf, first_gap_ms);
        plan_add_key(plan, "hundred", 10);
        if (r > 0) plan_add_number(plan, r, 20);
        return;
    }
    if (n > 20 && n < 100) {
        int tens = (n / 10) * 10;
        int ones = n % 10;
        snprintf(buf, sizeof(buf), "%d", tens);
        plan_add_key(plan, buf, first_gap_ms);
        if (ones > 0) {
            snprintf(buf, sizeof(buf), "%d", ones);
            plan_add_key(plan, buf, 8);
        }
        return;
    }
    snprintf(buf, sizeof(buf), "%d", n);
    for (size_t i = 0; buf[i]; i++) {
        char d[2] = { buf[i], '\0' };
        plan_add_key(plan, d, i == 0 ? first_gap_ms : 25);
    }
}

static const char *symbol_key(char c)
{
    switch (c) {
    case '%': return "percent";
    case '+': return "plus";
    case '-': return "minus";
    case '/': return "slash";
    case '.': return "dot";
    case ',': return "comma";
    case '?': return "question";
    case '=': return "equals";
    case '@': return "at";
    case '<': return "back";
    default:  return NULL;
    }
}

static void build_speak_plan(const char *text, tts_plan_t *plan)
{
    plan->count = 0;

    char lower[TTS_MAX_TEXT];
    size_t n = 0;
    const char *p = text;
    while (*p == ' ') p++;
    while (*p && n + 1 < sizeof(lower)) {
        lower[n++] = (char)tolower((unsigned char)*p++);
    }
    while (n > 0 && lower[n - 1] == ' ') n--;
    lower[n] = '\0';
    if (n == 0) return;

    // Fast path: whole phrase is directly in voice.pak
    if (plan_add_key(plan, lower, 0)) {
        return;
    }

    char toks[16][24];
    int ntoks = 0;
    p = lower;
    while (*p && ntoks < 16) {
        while (*p == ' ' || *p == '\t' || *p == '>') p++;
        if (!*p) break;

        if (strncmp(p, "wi-fi", 5) == 0 && !isalnum((unsigned char)p[5])) {
            snprintf(toks[ntoks++], 24, "wi-fi");
            p += 5;
            continue;
        }

        if (isdigit((unsigned char)*p)) {
            int j = 0;
            while (isdigit((unsigned char)*p) && j < 20) toks[ntoks][j++] = *p++;
            toks[ntoks][j] = '\0';
            ntoks++;
            continue;
        }

        if (isalpha((unsigned char)*p)) {
            int j = 0;
            while (isalnum((unsigned char)*p) && j < 20) toks[ntoks][j++] = *p++;
            toks[ntoks][j] = '\0';
            ntoks++;
            continue;
        }

        toks[ntoks][0] = *p++;
        toks[ntoks][1] = '\0';
        ntoks++;
    }

    uint16_t gap = 20;
    for (int i = 0; i < ntoks; i++) {
        // Comma in spoken navigation phrases (e.g. "Main menu, Gallery") inserts a natural pause
        if (toks[i][0] == ',' && toks[i][1] == '\0') {
            gap = 120;
            continue;
        }

        if (i + 1 < ntoks && !(toks[i + 1][0] == ',' && toks[i + 1][1] == '\0')) {
            char pair[56];
            snprintf(pair, sizeof(pair), "%s %s", toks[i], toks[i + 1]);
            if (plan_add_key(plan, pair, gap)) {
                gap = 20;
                i++;
                continue;
            }
        }

        if (isdigit((unsigned char)toks[i][0])) {
            plan_add_number(plan, atoi(toks[i]), gap);
            gap = 20;
            continue;
        }

        if (toks[i][1] == '\0') {
            const char *sk = symbol_key(toks[i][0]);
            if (sk) {
                plan_add_key(plan, sk, gap > 15 ? gap : 15);
                gap = 20;
                continue;
            }
        }

        if (plan_add_key(plan, toks[i], gap)) {
            gap = 20;
        }
    }
}

static void build_spell_plan(const char *text, tts_plan_t *plan)
{
    plan->count = 0;
    uint16_t pending_gap = 0;
    for (size_t i = 0; text[i]; i++) {
        char c = text[i];
        if (c == ' ') {
            pending_gap = 120;
            continue;
        }
        char key[16];
        if (isalnum((unsigned char)c)) {
            key[0] = (char)tolower((unsigned char)c);
            key[1] = '\0';
        } else {
            const char *sk = symbol_key(c);
            if (!sk) continue;
            snprintf(key, sizeof(key), "%s", sk);
        }
        if (plan_add_key(plan, key, pending_gap > 0 ? pending_gap : 55)) {
            pending_gap = 0;
        }
    }
}

static void tts_task(void *arg)
{
    (void)arg;
    while (1) {
        xSemaphoreTake(s_wake, portMAX_DELAY);

        while (1) {
            tts_mode_t mode = TTS_MODE_SPEAK;
            bool has_job = false;

            xSemaphoreTake(s_lock, portMAX_DELAY);
            if (s_pending) {
                snprintf(s_work_text, sizeof(s_work_text), "%s", s_req_text);
                mode = s_req_mode;
                s_pending = false;
                s_active = true;
                s_abort = 0;
                has_job = true;
            }
            xSemaphoreGive(s_lock);

            if (!has_job) break;

            if (s_fp && bsp_audio_get_volume() > 0 && s_work_text[0]) {
                if (mode == TTS_MODE_SPELL) {
                    build_spell_plan(s_work_text, &s_plan);
                } else {
                    build_speak_plan(s_work_text, &s_plan);
                }
                bool played = execute_plan(&s_plan);
                if (played && !s_abort) {
                    bsp_audio_flush_silence();
                }
            }

            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_active = false;
            bool more = s_pending;
            xSemaphoreGive(s_lock);

            if (!more) break;
        }
    }
}

static void enqueue_request(const char *text, tts_mode_t mode, bool force)
{
    if (!s_lock || !s_wake || !s_fp || !text || !text[0]) return;
    if (!force && !s_enabled) return;
    if (bsp_audio_get_volume() == 0) return;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_abort = 1; // Interrupt any active clip within <= 15 ms
    snprintf(s_req_text, sizeof(s_req_text), "%s", text);
    s_req_mode = mode;
    s_pending = true;
    xSemaphoreGive(s_lock);

    xSemaphoreGive(s_wake);
}

esp_err_t svc_tts_init(bool initial_enabled)
{
    if (s_lock) return ESP_OK;
    s_enabled = initial_enabled;
    s_lock = xSemaphoreCreateMutex();
    s_wake = xSemaphoreCreateBinary();
    if (!s_lock || !s_wake) return ESP_ERR_NO_MEM;

    load_voice_pack();

    // Priority 8: same as audio_tone_task, strictly above LVGL(2)/CLI(3)/Buttons(5)/ELF(6)
    BaseType_t ok = xTaskCreate(tts_task, "svc_tts", 3072, NULL, 8, NULL);
    if (ok != pdPASS) return ESP_ERR_NO_MEM;

    ESP_LOGI(TAG, "Neural ADPCM TTS ready (enabled=%d, clips=%u, RAM-preloaded)",
             (int)s_enabled, (unsigned)s_entry_count);
    return ESP_OK;
}

void svc_tts_set_enabled(bool enabled)
{
    s_enabled = enabled;
    if (!enabled) {
        svc_tts_stop();
    }
}

bool svc_tts_is_enabled(void)
{
    return s_enabled;
}

void svc_tts_speak(const char *text)
{
    enqueue_request(text, TTS_MODE_SPEAK, false);
}

void svc_tts_spell(const char *text)
{
    enqueue_request(text, TTS_MODE_SPELL, false);
}

void svc_tts_speak_force(const char *text)
{
    enqueue_request(text, TTS_MODE_SPEAK, true);
}

void svc_tts_spell_force(const char *text)
{
    enqueue_request(text, TTS_MODE_SPELL, true);
}

void svc_tts_stop(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_pending = false;
    s_abort = 1;
    xSemaphoreGive(s_lock);

    for (int i = 0; i < 30 && s_active; i++) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

bool svc_tts_is_speaking(void)
{
    return s_pending || s_active;
}

void svc_tts_unload_pack(void)
{
    svc_tts_stop();
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_fp) {
        fclose(s_fp);
        s_fp = NULL;
    }
    free(s_index);
    s_index = NULL;
    s_entry_count = 0;
    xSemaphoreGive(s_lock);
}

void svc_tts_reload_pack(void)
{
    svc_tts_unload_pack();
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    load_voice_pack();
    xSemaphoreGive(s_lock);
}
