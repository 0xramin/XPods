#ifndef XPODS_CORE_AAP_SESSION_H
#define XPODS_CORE_AAP_SESSION_H

#include "common/win32_sync.h"
#include "common/pipe_proto.h"
#include "core/settings.h"

typedef enum wp_session_end {
    WP_SESSION_END_CLOSED            = 0,
    WP_SESSION_END_LINK_LOST         = 1,
    WP_SESSION_END_FAILED            = 2,
    WP_SESSION_END_NO_INITIAL_REPORT = 3
} wp_session_end_t;

typedef struct wp_voice_link {
    wp_voice_state_t state;
    uint16_t codec;
    uint8_t interval;
    uint16_t packet_in;
    uint16_t packet_out;
} wp_voice_link_t;

typedef struct wp_aap_session_callbacks {
    void (*on_packet)(void *ctx, const uint8_t *packet, size_t len);
    void (*on_changed)(void *ctx, uint32_t change_flags);
    void (*on_call_audio)(void *ctx, bool on);
    void (*on_voice_link)(void *ctx, const wp_voice_link_t *link);
    void (*on_voice_data)(void *ctx, const uint8_t *data, size_t len);
    void (*on_ended)(void *ctx, wp_session_end_t end, wp_session_status_t last_status);
    void *ctx;
} wp_aap_session_callbacks_t;

typedef struct wp_aap_session wp_aap_session_t;

/* Takes ownership of pipe handle (closed on destroy). */
wp_aap_session_t *wp_aap_session_create(uint64_t address, HANDLE pipe, wp_settings_t *settings,
                                        uint16_t product_id, const wp_aap_session_callbacks_t *cbs);
void wp_aap_session_carry_over(wp_aap_session_t *s, const wp_device_state_t *previous_state,
                               bool resume_heart_rate);
void wp_aap_session_start(wp_aap_session_t *s);
void wp_aap_session_add_ref(wp_aap_session_t *s);
void wp_aap_session_close(wp_aap_session_t *s);
void wp_aap_session_release(wp_aap_session_t *s);
void wp_aap_session_destroy(wp_aap_session_t *s);

bool wp_aap_session_add_listener(wp_aap_session_t *s, const wp_aap_session_callbacks_t *cbs);
void wp_aap_session_remove_listener(wp_aap_session_t *s, void *ctx);
bool wp_aap_session_is_ended(wp_aap_session_t *s);

uint64_t wp_aap_session_address(const wp_aap_session_t *s);
void wp_aap_session_get_state(wp_aap_session_t *s, wp_device_state_t *out_state);
bool wp_aap_session_get_call_audio(wp_aap_session_t *s);
wp_session_end_t wp_aap_session_get_end(wp_aap_session_t *s);

bool wp_aap_session_write(wp_aap_session_t *s, const uint8_t *packet, size_t len);
bool wp_aap_session_write_voice(wp_aap_session_t *s, uint8_t kind, const uint8_t *payload, size_t len);

bool wp_aap_session_set_listening_mode(wp_aap_session_t *s, wp_listening_mode_t mode);
bool wp_aap_session_set_ear_detection(wp_aap_session_t *s, bool on);
bool wp_aap_session_set_conversation_awareness(wp_aap_session_t *s, bool on);
bool wp_aap_session_set_personalized_volume(wp_aap_session_t *s, bool on);
bool wp_aap_session_set_one_bud_anc(wp_aap_session_t *s, bool on);
bool wp_aap_session_set_allow_off(wp_aap_session_t *s, bool on);
bool wp_aap_session_set_mic_side(wp_aap_session_t *s, wp_mic_side_t side);
bool wp_aap_session_set_press_speed(wp_aap_session_t *s, wp_press_speed_t speed);
bool wp_aap_session_set_hold_duration(wp_aap_session_t *s, wp_hold_duration_t duration);
bool wp_aap_session_set_stem_modes(wp_aap_session_t *s, wp_stem_modes_t modes);
bool wp_aap_session_set_tone_volume(wp_aap_session_t *s, uint8_t volume);
bool wp_aap_session_set_hearing_aid(wp_aap_session_t *s, bool on);
bool wp_aap_session_set_media_assist_calls(wp_aap_session_t *s, bool on);
bool wp_aap_session_set_media_assist_media(wp_aap_session_t *s, bool on);
bool wp_aap_session_set_heart_rate(wp_aap_session_t *s, bool on);

#endif /* XPODS_CORE_AAP_SESSION_H */
