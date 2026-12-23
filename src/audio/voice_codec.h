#ifndef XPODS_AUDIO_VOICE_CODEC_H
#define XPODS_AUDIO_VOICE_CODEC_H

#include "common/win32_sync.h"
#include "core/aap_session.h"

#define WP_VOICE_OUTPUT_RATE      48000
#define WP_VOICE_CODEC_CVSD       1u
#define WP_VOICE_CODEC_MSBC       2u
#define WP_VOICE_CODEC_LC3        127u
#define WP_VOICE_CODEC_AAC_ELD    128u
#define WP_VOICE_CODEC_AAC_ELD_ALT 129u
#define WP_VOICE_CODEC_LC3_SPREAD 256u

#define WP_VOICE_UNIT_HEADER      2
#define WP_VOICE_LC3_FRAME_US     7500
#define WP_VOICE_LC3_RATE         24000
#define WP_VOICE_LC3_FRAME_BYTES  58
#define WP_VOICE_LC3_FRAME_SAMPLES ((WP_VOICE_LC3_FRAME_US * WP_VOICE_OUTPUT_RATE) / 1000000) /* 360 */
#define WP_VOICE_MSBC_RATE        16000
#define WP_VOICE_MSBC_FRAME_BYTES 57
#define WP_VOICE_MSBC_PACKET_BYTES (WP_VOICE_UNIT_HEADER + WP_VOICE_MSBC_FRAME_BYTES + 1) /* 60 */
#define WP_VOICE_CVSD_RATE        8000
#define WP_VOICE_MAX_OUT_SAMPLES  1536

/* Builds ISO 14496-3 AudioSpecificConfig for mono 24 kHz AAC-ELD. Returns byte length. */
size_t wp_voice_build_eld_config(bool frame480, bool ld_sbr, uint8_t *out_buf, size_t out_cap);

/* ---- VoiceDecoder (mic thread only) ---- */
typedef struct wp_voice_decoder wp_voice_decoder_t;

/* Returns NULL if codec is unsupported (with *out_failed == false) or native init failed (*out_failed == true). */
wp_voice_decoder_t *wp_voice_decoder_create(const wp_voice_link_t *link, bool *out_failed);
void wp_voice_decoder_destroy(wp_voice_decoder_t *d);
wp_voice_link_t wp_voice_decoder_link(const wp_voice_decoder_t *d);
bool wp_voice_link_eq(const wp_voice_link_t *a, const wp_voice_link_t *b);

/* Returns malloc'd silence unit if it changed since last call (caller frees), else NULL. */
uint8_t *wp_voice_decoder_take_silence(wp_voice_decoder_t *d, size_t *out_len);
void wp_voice_decoder_push(wp_voice_decoder_t *d, const uint8_t *data, size_t len);
/* output must hold at least WP_VOICE_MAX_OUT_SAMPLES floats. Returns decoded sample count or 0. */
int wp_voice_decoder_next(wp_voice_decoder_t *d, float *output);

/* ---- VoiceEncoder (HD voice downlink thread) ---- */
typedef struct wp_voice_encoder wp_voice_encoder_t;

/* Returns NULL if codec has no encoder (*out_failed == false) or init failed (*out_failed == true). */
wp_voice_encoder_t *wp_voice_encoder_start(const wp_voice_link_t *link, wp_aap_session_t *session,
                                           bool *out_failed);
void wp_voice_encoder_advance_link(wp_voice_encoder_t *e, int samples);
void wp_voice_encoder_destroy(wp_voice_encoder_t *e);

#endif /* XPODS_AUDIO_VOICE_CODEC_H */
