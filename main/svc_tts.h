#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t svc_tts_init(bool initial_enabled);
void svc_tts_set_enabled(bool enabled);
bool svc_tts_is_enabled(void);

// Asynchronous speech (cancels any active speech immediately; no-op if disabled or muted)
void svc_tts_speak(const char *text);
// Asynchronous character-by-character spelling (A-Z, 0-9, Morse punctuation)
void svc_tts_spell(const char *text);
// Force-speak/spell (for CLI testing regardless of toggle)
void svc_tts_speak_force(const char *text);
void svc_tts_spell_force(const char *text);

// Immediately abort active speech and wait until audio output is idle
void svc_tts_stop(void);
// True while a request is pending or actively synthesizing/playing
bool svc_tts_is_speaking(void);

// Close/reopen /storage/voice.pak cleanly during live file updates
void svc_tts_unload_pack(void);
void svc_tts_reload_pack(void);

#ifdef __cplusplus
}
#endif
