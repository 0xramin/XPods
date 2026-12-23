#include "audio/voice_codec.h"
#include "audio/native_audio_dlls.h"
#include "common/log.h"
#include "core/native_win.h"
#include "xpods_native.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CONCEAL_UNITS   8
#define AAC_ELD_RATE        24000
#define PROBE_UNITS         4
#define LOGGED_PACKETS      8
#define LOGGED_BYTES        64
#define MAX_UNIT_BYTES      512
#define BUFFER_BYTES        (65536u + MAX_UNIT_BYTES)
#define CVSD_CHUNK_BYTES    320
#define MSBC_FRAME_SAMPLES  120
#define MSBC_OUT_SAMPLES    ((MSBC_FRAME_SAMPLES * WP_VOICE_OUTPUT_RATE) / WP_VOICE_MSBC_RATE) /* 360 */

static const uint8_t g_msbc_silence[57] = {
    0xAD, 0x00, 0x00, 0xC5, 0x00, 0x00, 0x00, 0x00, 0x77, 0x6D, 0xB6, 0xDD, 0xDB, 0x6D, 0xB7, 0x76,
    0xDB, 0x6D, 0xDD, 0xB6, 0xDB, 0x77, 0x6D, 0xB6, 0xDD, 0xDB, 0x6D, 0xB7, 0x76, 0xDB, 0x6D, 0xDD,
    0xB6, 0xDB, 0x77, 0x6D, 0xB6, 0xDD, 0xDB, 0x6D, 0xB7, 0x76, 0xDB, 0x6D, 0xDD, 0xB6, 0xDB, 0x77,
    0x6D, 0xB6, 0xDD, 0xDB, 0x6D, 0xB7, 0x76, 0xDB, 0x6C
};

static const uint8_t g_h2_seq[4] = { 0x08, 0x38, 0xC8, 0xF8 };

bool wp_voice_link_eq(const wp_voice_link_t *a, const wp_voice_link_t *b) {
    if (!a || !b) return false;
    return a->state == b->state &&
           a->codec == b->codec &&
           a->interval == b->interval &&
           a->packet_in == b->packet_in &&
           a->packet_out == b->packet_out;
}

/* ---- ELD AudioSpecificConfig builder ---- */

typedef struct bit_writer {
    uint64_t bits;
    int count;
} bit_writer_t;

static void bw_put(bit_writer_t *w, int value, int width) {
    w->bits = (w->bits << width) | (uint64_t)(uint32_t)value;
    w->count += width;
}

size_t wp_voice_build_eld_config(bool frame480, bool ld_sbr, uint8_t *out_buf, size_t out_cap) {
    bit_writer_t w = {0, 0};
    bw_put(&w, 31, 5);
    bw_put(&w, 39 - 32, 6);
    bw_put(&w, 6, 4); /* 24 kHz */
    bw_put(&w, 1, 4); /* mono */
    bw_put(&w, frame480 ? 1 : 0, 1);
    bw_put(&w, 0, 3); /* resilience off */
    bw_put(&w, ld_sbr ? 1 : 0, 1);
    if (ld_sbr) {
        bw_put(&w, 1, 1); /* dual rate */
        bw_put(&w, 0, 1); /* no CRC */
        bw_put(&w, 1, 1); /* amp res */
        bw_put(&w, 0, 4); /* start freq */
        bw_put(&w, 0, 4); /* stop freq */
        bw_put(&w, 0, 3); /* xover */
        bw_put(&w, 0, 2); /* extra 1 */
        bw_put(&w, 0, 2); /* extra 2 */
    }
    bw_put(&w, 0, 4); /* ELDEXT_TERM */
    bw_put(&w, 0, 2); /* epConfig */

    size_t len = (size_t)((w.count + 7) / 8);
    if (!out_buf || out_cap < len) return 0;
    w.bits <<= ((int)len * 8 - w.count);
    for (size_t i = 0; i < len; i++) {
        out_buf[i] = (uint8_t)(w.bits >> (8u * (len - 1u - i)));
    }
    return len;
}

/* ---- VoiceDecoder ---- */

typedef enum vdec_kind {
    VDEC_LC3 = 0,
    VDEC_AAC_ELD = 1,
    VDEC_MSBC = 2,
    VDEC_CVSD = 3
} vdec_kind_t;

struct wp_voice_decoder {
    wp_voice_link_t link;
    vdec_kind_t kind;
    uint8_t *buffer;
    size_t start;
    size_t end;
    uint8_t *unit;
    size_t unit_cap;
    size_t unit_len;
    size_t header_len;
    bool held;
    int conceal;
    int next_seq;
    void *lc3;
    wp_ffmpeg_dec_t *ff;
    int frame_samples;
    bool framed_known;
    bool framed;
    uint8_t *probe[PROBE_UNITS];
    size_t probe_len[PROBE_UNITS];
    int probe_count;
    bool probe_done;
    int logged_packets;
    uint8_t *silence;
    size_t silence_len;
    bool silence_changed;
    double silence_rms;
    int64_t samples;
    int64_t units;
    int64_t lost;
    int64_t concealed;
    int64_t errors;
    int64_t skipped_bytes;
};

static uint8_t *make_lc3_silence(int frame_samples, size_t *out_len) {
    void *enc = wpn_lc3_encoder_create(WP_VOICE_LC3_FRAME_US, WP_VOICE_LC3_RATE, WP_VOICE_OUTPUT_RATE);
    if (!enc) {
        WP_LOG_WARN("voice", "LC3 encoder not created: no downlink silence");
        return NULL;
    }
    float zeros[WP_VOICE_LC3_FRAME_SAMPLES];
    memset(zeros, 0, sizeof(zeros));
    (void)frame_samples;
    uint8_t *unit = (uint8_t *)calloc(WP_VOICE_UNIT_HEADER + WP_VOICE_LC3_FRAME_BYTES, 1);
    if (!unit) {
        wpn_lc3_encoder_free(enc);
        return NULL;
    }
    unit[1] = WP_VOICE_LC3_FRAME_BYTES;
    if (wpn_lc3_encode(enc, zeros, WP_VOICE_LC3_FRAME_BYTES, unit + WP_VOICE_UNIT_HEADER) != 0) {
        WP_LOG_WARN("voice", "LC3 silence not encoded: no downlink silence");
        free(unit);
        wpn_lc3_encoder_free(enc);
        return NULL;
    }
    wpn_lc3_encoder_free(enc);
    *out_len = WP_VOICE_UNIT_HEADER + WP_VOICE_LC3_FRAME_BYTES;
    return unit;
}

static bool units_cover(const uint8_t *pkt, size_t len) {
    size_t off = 0;
    while (len - off >= WP_VOICE_UNIT_HEADER && pkt[off + 1] != 0) {
        off += (size_t)WP_VOICE_UNIT_HEADER + pkt[off + 1];
        if (off > len) return false;
    }
    return off == len && off > 0;
}

static void format_hex(const uint8_t *data, size_t len, char *out, size_t out_cap) {
    size_t pos = 0;
    for (size_t i = 0; i < len && pos + 3 < out_cap; i++) {
        int n = snprintf(out + pos, out_cap - pos, "%02X", data[i]);
        if (n > 0) pos += (size_t)n;
    }
    out[pos] = '\0';
}

wp_voice_decoder_t *wp_voice_decoder_create(const wp_voice_link_t *link, bool *out_failed) {
    if (out_failed) *out_failed = false;
    if (!link) return NULL;
    vdec_kind_t kind;
    switch (link->codec) {
    case WP_VOICE_CODEC_LC3:
    case WP_VOICE_CODEC_LC3_SPREAD:
        kind = VDEC_LC3;
        break;
    case WP_VOICE_CODEC_AAC_ELD:
    case WP_VOICE_CODEC_AAC_ELD_ALT:
        kind = VDEC_AAC_ELD;
        break;
    case WP_VOICE_CODEC_MSBC:
        kind = VDEC_MSBC;
        break;
    case WP_VOICE_CODEC_CVSD:
        kind = VDEC_CVSD;
        break;
    default:
        WP_LOG_WARN("voice", "codec %u not handled, its uplink is ignored", (unsigned)link->codec);
        return NULL;
    }

    wp_voice_decoder_t *d = (wp_voice_decoder_t *)calloc(1, sizeof(*d));
    if (!d) {
        if (out_failed) *out_failed = true;
        return NULL;
    }
    d->link = *link;
    d->kind = kind;
    d->next_seq = -1;
    d->silence_rms = 1e308;
    d->buffer = (uint8_t *)calloc(BUFFER_BYTES, 1);
    d->unit_cap = link->packet_in > MAX_UNIT_BYTES ? (size_t)link->packet_in : MAX_UNIT_BYTES;
    d->unit = (uint8_t *)calloc(d->unit_cap, 1);
    if (!d->buffer || !d->unit) {
        wp_voice_decoder_destroy(d);
        if (out_failed) *out_failed = true;
        return NULL;
    }

    switch (kind) {
    case VDEC_LC3:
        d->lc3 = wpn_lc3_decoder_create(WP_VOICE_LC3_FRAME_US, WP_VOICE_LC3_RATE, WP_VOICE_OUTPUT_RATE);
        d->frame_samples = WP_VOICE_LC3_FRAME_SAMPLES;
        if (!d->lc3) {
            wp_voice_decoder_destroy(d);
            if (out_failed) *out_failed = true;
            return NULL;
        }
        d->silence = make_lc3_silence(d->frame_samples, &d->silence_len);
        break;
    case VDEC_MSBC:
        d->ff = wp_ffmpeg_dec_create("sbc", NULL, 0, WP_VOICE_MSBC_RATE, WP_VOICE_MSBC_RATE);
        d->frame_samples = MSBC_OUT_SAMPLES;
        if (!d->ff) {
            wp_voice_decoder_destroy(d);
            if (out_failed) *out_failed = true;
            return NULL;
        }
        d->silence = (uint8_t *)calloc(WP_VOICE_MSBC_PACKET_BYTES, 1);
        if (d->silence) {
            d->silence[0] = 0x01;
            d->silence[1] = 0x08;
            memcpy(d->silence + 2, g_msbc_silence, sizeof(g_msbc_silence));
            d->silence_len = WP_VOICE_MSBC_PACKET_BYTES;
        }
        break;
    case VDEC_CVSD:
        d->ff = wp_ffmpeg_dec_create_pcm(WP_VOICE_CVSD_RATE);
        if (!d->ff) {
            wp_voice_decoder_destroy(d);
            if (out_failed) *out_failed = true;
            return NULL;
        }
        if (link->packet_out > 0) {
            d->silence = (uint8_t *)calloc(link->packet_out, 1);
            if (d->silence) d->silence_len = link->packet_out;
        }
        break;
    case VDEC_AAC_ELD:
        break;
    }

    d->silence_changed = (d->silence != NULL && d->silence_len > 0);
    WP_LOG_INFO("voice", "codec %u (kind %d%s): interval %u slots, packets %u in / %u out",
                (unsigned)link->codec, (int)kind,
                kind == VDEC_AAC_ELD ? ", experimental" : "",
                (unsigned)link->interval, (unsigned)link->packet_in, (unsigned)link->packet_out);
    return d;
}

void wp_voice_decoder_destroy(wp_voice_decoder_t *d) {
    if (!d) return;
    if (d->lc3) {
        wpn_lc3_decoder_free(d->lc3);
        d->lc3 = NULL;
    }
    wp_ffmpeg_dec_destroy(d->ff);
    for (int i = 0; i < PROBE_UNITS; i++) free(d->probe[i]);
    free(d->silence);
    free(d->unit);
    free(d->buffer);
    WP_LOG_INFO("voice", "codec %u ended: %lld units, %lld lost (%lld concealed), %lld errors, %lld skipped, %lld ms decoded",
                (unsigned)d->link.codec, (long long)d->units, (long long)d->lost,
                (long long)d->concealed, (long long)d->errors, (long long)d->skipped_bytes,
                (long long)(d->samples * 1000 / WP_VOICE_OUTPUT_RATE));
    free(d);
}

wp_voice_link_t wp_voice_decoder_link(const wp_voice_decoder_t *d) {
    wp_voice_link_t empty = {0};
    return d ? d->link : empty;
}

uint8_t *wp_voice_decoder_take_silence(wp_voice_decoder_t *d, size_t *out_len) {
    if (!d || !d->silence_changed || !d->silence || d->silence_len == 0) {
        if (out_len) *out_len = 0;
        return NULL;
    }
    d->silence_changed = false;
    uint8_t *copy = (uint8_t *)malloc(d->silence_len);
    if (!copy) {
        if (out_len) *out_len = 0;
        return NULL;
    }
    memcpy(copy, d->silence, d->silence_len);
    if (out_len) *out_len = d->silence_len;
    return copy;
}

void wp_voice_decoder_push(wp_voice_decoder_t *d, const uint8_t *data, size_t len) {
    if (!d || !data || len == 0) return;
    if (d->kind == VDEC_AAC_ELD) {
        size_t size = d->link.packet_in > 0 ? (size_t)d->link.packet_in : len;
        for (size_t off = 0; off < len && d->logged_packets < LOGGED_PACKETS; off += size) {
            size_t chunk = (len - off) < size ? (len - off) : size;
            size_t show = chunk < LOGGED_BYTES ? chunk : LOGGED_BYTES;
            char hex[LOGGED_BYTES * 2 + 1];
            format_hex(data + off, show, hex, sizeof(hex));
            d->logged_packets++;
            WP_LOG_INFO("voice", "AAC-ELD packet %d: %zu bytes (msg %zu): %s",
                        d->logged_packets, chunk, len, hex);
        }
        if (!d->framed_known) {
            size_t check = (d->link.packet_in > 0 && d->link.packet_in < len)
                           ? (size_t)d->link.packet_in : len;
            d->framed = units_cover(data, check);
            d->framed_known = true;
            WP_LOG_INFO("voice", d->framed
                        ? "AAC-ELD: packets carry [sequence][length] units"
                        : "AAC-ELD: no unit headers, each packet is one access unit");
        }
    }
    size_t rem = d->end - d->start;
    if (d->start > 0) {
        memmove(d->buffer, d->buffer + d->start, rem);
        d->start = 0;
        d->end = rem;
    }
    if (len > BUFFER_BYTES - d->end) {
        len = BUFFER_BYTES - d->end;
    }
    memcpy(d->buffer + d->end, data, len);
    d->end += len;
}

static void count_lost(wp_voice_decoder_t *d, int seq, int modulo, int max_lost) {
    if (d->next_seq >= 0) {
        int lost = (seq - d->next_seq + modulo) % modulo;
        if (lost > 0 && lost <= max_lost) {
            d->lost += lost;
            d->conceal = lost < MAX_CONCEAL_UNITS ? lost : MAX_CONCEAL_UNITS;
        }
    }
    d->next_seq = (seq + 1) % modulo;
}

static void hold_unit(wp_voice_decoder_t *d, size_t off, size_t len, size_t consumed, size_t header) {
    if (len > d->unit_cap) len = d->unit_cap;
    memcpy(d->unit, d->buffer + off, len);
    d->unit_len = len;
    d->header_len = header;
    d->held = true;
    d->start += consumed;
    d->units++;
}

static bool take_framed(wp_voice_decoder_t *d, size_t fixed_len) {
    while (d->end - d->start >= WP_VOICE_UNIT_HEADER) {
        size_t ulen = d->buffer[d->start + 1];
        if (ulen == 0 || (fixed_len != 0 && ulen != fixed_len)) {
            d->start++;
            d->skipped_bytes++;
            continue;
        }
        if (d->end - d->start < WP_VOICE_UNIT_HEADER + ulen) {
            return false;
        }
        count_lost(d, d->buffer[d->start], 256, 127);
        hold_unit(d, d->start, WP_VOICE_UNIT_HEADER + ulen,
                  WP_VOICE_UNIT_HEADER + ulen, WP_VOICE_UNIT_HEADER);
        return true;
    }
    return false;
}

static bool take_bytes(wp_voice_decoder_t *d, size_t length) {
    if (length == 0 || d->end - d->start < length) return false;
    hold_unit(d, d->start, length, length, 0);
    return true;
}

static bool take_msbc(wp_voice_decoder_t *d) {
    while (d->end - d->start >= WP_VOICE_UNIT_HEADER + WP_VOICE_MSBC_FRAME_BYTES) {
        int seq = -1;
        switch (d->buffer[d->start + 1]) {
        case 0x08: seq = 0; break;
        case 0x38: seq = 1; break;
        case 0xC8: seq = 2; break;
        case 0xF8: seq = 3; break;
        default: break;
        }
        if (d->buffer[d->start] != 0x01 || seq < 0 ||
            d->buffer[d->start + WP_VOICE_UNIT_HEADER] != 0xAD) {
            d->start++;
            d->skipped_bytes++;
            continue;
        }
        count_lost(d, seq, 4, 3);
        size_t rem = d->end - d->start;
        size_t consumed = rem < WP_VOICE_MSBC_PACKET_BYTES ? rem : WP_VOICE_MSBC_PACKET_BYTES;
        hold_unit(d, d->start + WP_VOICE_UNIT_HEADER, WP_VOICE_MSBC_FRAME_BYTES, consumed, 0);
        return true;
    }
    return false;
}

static bool take_unit(wp_voice_decoder_t *d) {
    switch (d->kind) {
    case VDEC_LC3:
        return take_framed(d, WP_VOICE_LC3_FRAME_BYTES);
    case VDEC_AAC_ELD:
        if (d->framed) return take_framed(d, 0);
        return take_bytes(d, d->link.packet_in > 0 ? (size_t)d->link.packet_in : (d->end - d->start));
    case VDEC_MSBC:
        return take_msbc(d);
    case VDEC_CVSD:
    default: {
        size_t avail = d->end - d->start;
        if (avail > CVSD_CHUNK_BYTES) avail = CVSD_CHUNK_BYTES;
        avail &= ~(size_t)1;
        return take_bytes(d, avail);
    }
    }
}

static int conceal_frame(wp_voice_decoder_t *d, float *output) {
    if (d->kind == VDEC_LC3 && d->lc3) {
        int n = wpn_lc3_decode(d->lc3, NULL, 0, output);
        if (n >= 0) return n;
    }
    if (d->frame_samples > 0) {
        memset(output, 0, (size_t)d->frame_samples * sizeof(float));
    }
    return d->frame_samples;
}

static void pick_aac_config(wp_voice_decoder_t *d, float *scratch) {
    const bool sbr_opts[2] = { false, true };
    const bool f480_opts[2] = { true, false };
    for (int si = 0; si < 2; si++) {
        for (int fi = 0; fi < 2; fi++) {
            bool ld_sbr = sbr_opts[si];
            bool frame480 = f480_opts[fi];
            uint8_t cfg[16];
            size_t cfg_len = wp_voice_build_eld_config(frame480, ld_sbr, cfg, sizeof(cfg));
            int rate = ld_sbr ? (2 * AAC_ELD_RATE) : AAC_ELD_RATE;
            char hex[40];
            format_hex(cfg, cfg_len, hex, sizeof(hex));
            wp_ffmpeg_dec_t *dec = wp_ffmpeg_dec_create("aac", cfg, cfg_len, AAC_ELD_RATE, rate);
            if (!dec) {
                WP_LOG_INFO("voice", "AAC-ELD %d%s (%s) not opened",
                            frame480 ? 480 : 512, ld_sbr ? "+SBR" : "", hex);
                continue;
            }
            int total = 0;
            int failed = -1;
            for (int i = 0; i < d->probe_count && failed < 0; i++) {
                int n = wp_ffmpeg_dec_decode(dec, d->probe[i], d->probe_len[i],
                                             scratch, WP_VOICE_MAX_OUT_SAMPLES);
                if (n < 0) failed = i;
                else total += n;
            }
            if (failed < 0 && total > 0) {
                WP_LOG_INFO("voice", "AAC-ELD %d%s (%s) selected (%d samples)",
                            frame480 ? 480 : 512, ld_sbr ? "+SBR" : "", hex, total);
                d->ff = dec;
                return;
            }
            WP_LOG_INFO("voice", "AAC-ELD %d%s (%s) rejected",
                        frame480 ? 480 : 512, ld_sbr ? "+SBR" : "", hex);
            wp_ffmpeg_dec_destroy(dec);
        }
    }
    WP_LOG_WARN("voice", "AAC-ELD: no config decoded the first %d units", d->probe_count);
}

static void track_quietest(wp_voice_decoder_t *d, const float *samples, int count) {
    if (count <= 0) return;
    double sum = 0.0;
    for (int i = 0; i < count; i++) sum += (double)samples[i] * (double)samples[i];
    double rms = sqrt(sum / (double)count);
    if (rms < d->silence_rms) {
        uint8_t *copy = (uint8_t *)malloc(d->unit_len);
        if (copy) {
            memcpy(copy, d->unit, d->unit_len);
            free(d->silence);
            d->silence = copy;
            d->silence_len = d->unit_len;
            d->silence_rms = rms;
            d->silence_changed = true;
        }
    }
}

static int decode_unit(wp_voice_decoder_t *d, float *output) {
    const uint8_t *payload = d->unit + d->header_len;
    size_t plen = d->unit_len - d->header_len;
    int samples = -1;
    switch (d->kind) {
    case VDEC_LC3:
        samples = wpn_lc3_decode(d->lc3, payload, (int)plen, output);
        break;
    case VDEC_AAC_ELD:
        if (!d->ff) {
            if (d->probe_done) return 0;
            uint8_t *copy = (uint8_t *)malloc(plen);
            if (copy) {
                memcpy(copy, payload, plen);
                d->probe[d->probe_count] = copy;
                d->probe_len[d->probe_count] = plen;
                d->probe_count++;
            }
            if (d->probe_count >= PROBE_UNITS) {
                pick_aac_config(d, output);
                for (int i = 0; i < PROBE_UNITS; i++) {
                    free(d->probe[i]);
                    d->probe[i] = NULL;
                }
                d->probe_done = true;
            }
            return 0;
        }
        samples = wp_ffmpeg_dec_decode(d->ff, payload, plen, output, WP_VOICE_MAX_OUT_SAMPLES);
        if (samples > 0) {
            d->frame_samples = samples;
            if (d->samples < WP_VOICE_OUTPUT_RATE) {
                track_quietest(d, output, samples);
            }
        }
        break;
    case VDEC_MSBC:
    case VDEC_CVSD:
    default:
        samples = wp_ffmpeg_dec_decode(d->ff, payload, plen, output, WP_VOICE_MAX_OUT_SAMPLES);
        break;
    }
    if (samples >= 0) return samples;
    d->errors++;
    return conceal_frame(d, output);
}

int wp_voice_decoder_next(wp_voice_decoder_t *d, float *output) {
    if (!d || !output) return 0;
    for (;;) {
        int samples;
        if (d->conceal > 0) {
            d->conceal--;
            d->concealed++;
            samples = conceal_frame(d, output);
        } else if (d->held) {
            d->held = false;
            samples = decode_unit(d, output);
        } else if (take_unit(d)) {
            continue;
        } else {
            return 0;
        }
        if (samples > 0) {
            d->samples += samples;
            return samples;
        }
    }
}

/* ---- VoiceEncoder (HD voice downlink) ---- */

#define ENC_FRAME_SAMPLES    WP_VOICE_LC3_FRAME_SAMPLES
#define ENC_SAMPLES_PER_SLOT ((WP_VOICE_OUTPUT_RATE * 625) / 1000000) /* 30 */
#define ENC_PCM_CAPACITY     4096
#define ENC_UNIT_CAPACITY    512
#define ENC_READ_TIMEOUT_MS  50u
#define ENC_OPEN_RETRY_MS    1000u
#define ENC_REOPEN_MS        100u
#define ENC_MAX_BATCH_FRAMES 3
#define ENC_DRIFT_WIN_FRAMES ((2 * WP_VOICE_OUTPUT_RATE) / ENC_FRAME_SAMPLES)
#define ENC_RESYNC_SAMPLES   ((WP_VOICE_OUTPUT_RATE * 80) / 1000)

typedef enum venc_kind {
    VENC_LC3 = 0,
    VENC_MSBC = 1,
    VENC_CVSD = 2
} venc_kind_t;

struct wp_voice_encoder {
    wp_voice_link_t link;
    wp_aap_session_t *session;
    venc_kind_t kind;
    HANDLE thread;
    HANDLE wake;
    volatile LONG stopping;
    volatile LONG64 link_samples;

    void *lc3;
    wp_ffmpeg_enc_t *ff;
    void *capture;
    int period;
    int32_t open_error;
    float pcm[ENC_PCM_CAPACITY];
    int fill;
    float silence[ENC_FRAME_SAMPLES];
    uint8_t unit[ENC_UNIT_CAPACITY];
    uint8_t batch[ENC_MAX_BATCH_FRAMES * ENC_UNIT_CAPACITY];
    int batch_bytes;
    int batch_frames;
    uint8_t seq;

    bool anchored;
    int64_t anchor_link;
    int64_t sent;
    double window_sum;
    int window_frames;
    bool has_ref;
    double reference;
    bool drop_next;
    bool repeat_next;
    int64_t frames;
    int64_t lead_in;
    int64_t dropped;
    int64_t repeated;
    int64_t resyncs;
    int64_t gaps;
    int64_t stuck_dropped;
    int64_t encode_errors;
};

static void enc_flush(wp_voice_encoder_t *e) {
    if (e->batch_frames == 0) return;
    int frames = e->batch_frames;
    int bytes = e->batch_bytes;
    e->batch_bytes = 0;
    e->batch_frames = 0;
    if (bytes <= 0) return;
    if (wp_aap_session_is_ended(e->session) ||
        !wp_aap_session_write_voice(e->session, WP_MSG_VOICE_DOWNLINK, e->batch, (size_t)bytes)) {
        e->stuck_dropped += frames;
        e->sent -= (int64_t)frames * ENC_FRAME_SAMPLES;
    }
}

static int enc_lc3(wp_voice_encoder_t *e, const float *frame) {
    e->unit[0] = e->seq++;
    e->unit[1] = WP_VOICE_LC3_FRAME_BYTES;
    if (wpn_lc3_encode(e->lc3, frame, WP_VOICE_LC3_FRAME_BYTES,
                       e->unit + WP_VOICE_UNIT_HEADER) == 0) {
        return WP_VOICE_UNIT_HEADER + WP_VOICE_LC3_FRAME_BYTES;
    }
    return -1;
}

static int enc_msbc(wp_voice_encoder_t *e, const float *frame) {
    if (!wp_ffmpeg_enc_push(e->ff, frame, ENC_FRAME_SAMPLES)) return -1;
    int len = 0;
    while (len + WP_VOICE_MSBC_PACKET_BYTES <= ENC_UNIT_CAPACITY) {
        int n = wp_ffmpeg_enc_next(e->ff, e->unit + len + WP_VOICE_UNIT_HEADER,
                                   WP_VOICE_MSBC_FRAME_BYTES);
        if (n == 0) break;
        if (n != WP_VOICE_MSBC_FRAME_BYTES) return -1;
        e->unit[len] = 0x01;
        e->unit[len + 1] = g_h2_seq[e->seq++ & 3];
        e->unit[len + WP_VOICE_MSBC_PACKET_BYTES - 1] = 0;
        len += WP_VOICE_MSBC_PACKET_BYTES;
    }
    return len;
}

static void enc_encode(wp_voice_encoder_t *e, const float *frame) {
    int len = -1;
    switch (e->kind) {
    case VENC_LC3:
        len = enc_lc3(e, frame);
        break;
    case VENC_MSBC:
        len = enc_msbc(e, frame);
        break;
    case VENC_CVSD:
    default:
        len = wp_ffmpeg_enc_push(e->ff, frame, ENC_FRAME_SAMPLES)
              ? wp_ffmpeg_enc_next(e->ff, e->unit, ENC_UNIT_CAPACITY) : -1;
        break;
    }
    if (len < 0) {
        e->encode_errors++;
        return;
    }
    if (e->batch_bytes + len > (int)sizeof(e->batch)) {
        enc_flush(e);
    }
    memcpy(e->batch + e->batch_bytes, e->unit, (size_t)len);
    e->batch_bytes += len;
    e->batch_frames++;
    e->sent += ENC_FRAME_SAMPLES;
    e->frames++;
    if (e->batch_frames >= ENC_MAX_BATCH_FRAMES) {
        enc_flush(e);
    }
}

static void enc_anchor(wp_voice_encoder_t *e) {
    e->anchored = true;
    e->anchor_link = InterlockedCompareExchange64(&e->link_samples, 0, 0);
    e->sent = 0;
    e->window_sum = 0.0;
    e->window_frames = 0;
    e->has_ref = false;
    e->drop_next = false;
    e->repeat_next = false;
    int lead = ((int)e->link.interval * ENC_SAMPLES_PER_SLOT + e->period + ENC_FRAME_SAMPLES - 1)
               / ENC_FRAME_SAMPLES;
    for (int i = 0; i < lead; i++) {
        enc_encode(e, e->silence);
        e->lead_in++;
    }
}

static void enc_track_drift(wp_voice_encoder_t *e) {
    int64_t ls = InterlockedCompareExchange64(&e->link_samples, 0, 0);
    e->window_sum += (double)(e->sent - (ls - e->anchor_link));
    if (++e->window_frames < ENC_DRIFT_WIN_FRAMES) return;
    double avg = e->window_sum / (double)e->window_frames;
    e->window_sum = 0.0;
    e->window_frames = 0;
    if (!e->has_ref) {
        e->reference = avg;
        e->has_ref = true;
        return;
    }
    double drift = avg - e->reference;
    if (fabs(drift) > (double)ENC_RESYNC_SAMPLES) {
        e->reference = avg;
        e->resyncs++;
    } else if (drift > (double)ENC_FRAME_SAMPLES) {
        e->drop_next = true;
    } else if (drift < -(double)ENC_FRAME_SAMPLES) {
        e->repeat_next = true;
    }
}

static void enc_frame(wp_voice_encoder_t *e, float *frame) {
    if (!e->anchored) enc_anchor(e);
    if (e->drop_next) {
        e->drop_next = false;
        e->dropped++;
    } else {
        for (int i = 0; i < ENC_FRAME_SAMPLES; i++) {
            if (frame[i] > 1.0f) frame[i] = 1.0f;
            else if (frame[i] < -1.0f) frame[i] = -1.0f;
        }
        enc_encode(e, frame);
        if (e->repeat_next) {
            e->repeat_next = false;
            e->repeated++;
            enc_encode(e, frame);
        }
    }
    enc_track_drift(e);
}

static void enc_close_capture(wp_voice_encoder_t *e) {
    if (e->capture) {
        wpn_loopback_close(e->capture);
        e->capture = NULL;
    }
}

static DWORD WINAPI enc_thread_proc(LPVOID param) {
    wp_voice_encoder_t *e = (wp_voice_encoder_t *)param;
    wp_native_make_audio_thread();
    wpn_fp_set_ftz_daz();

    while (!InterlockedCompareExchange(&e->stopping, 0, 0)) {
        if (!e->capture) {
            uint32_t period = 0;
            int32_t hr = wpn_loopback_open(wp_aap_session_address(e->session), &e->capture, &period);
            if (hr < 0) {
                e->capture = NULL;
                if (hr != e->open_error) {
                    e->open_error = hr;
                    WP_LOG_WARN("voice", "downlink capture not opened: 0x%08X", (unsigned)hr);
                }
                WaitForSingleObject(e->wake, ENC_OPEN_RETRY_MS);
                continue;
            }
            e->open_error = 0;
            e->period = (int)period;
            WP_LOG_INFO("voice", "downlink capture opened: %u samples", (unsigned)period);
        }

        int32_t got = wpn_loopback_read(e->capture, e->pcm + e->fill,
                                        (uint32_t)(ENC_PCM_CAPACITY - e->fill),
                                        ENC_READ_TIMEOUT_MS);
        if (got < 0) {
            WP_LOG_WARN("voice", "downlink capture failed: 0x%08X, reopening", (unsigned)got);
            enc_close_capture(e);
            e->anchored = false;
            e->fill = 0;
            WaitForSingleObject(e->wake, ENC_REOPEN_MS);
            continue;
        }
        if (got == 0) {
            if (e->anchored) {
                e->gaps++;
                e->anchored = false;
                e->fill = 0;
            }
            continue;
        }
        e->fill += got;
        int off = 0;
        for (; e->fill - off >= ENC_FRAME_SAMPLES; off += ENC_FRAME_SAMPLES) {
            enc_frame(e, e->pcm + off);
        }
        if (off > 0) {
            memmove(e->pcm, e->pcm + off, (size_t)(e->fill - off) * sizeof(float));
            e->fill -= off;
        }
        enc_flush(e);
    }

    enc_close_capture(e);
    return 0;
}

wp_voice_encoder_t *wp_voice_encoder_start(const wp_voice_link_t *link, wp_aap_session_t *session,
                                           bool *out_failed) {
    if (out_failed) *out_failed = false;
    if (!link || !session) return NULL;
    venc_kind_t kind;
    switch (link->codec) {
    case WP_VOICE_CODEC_LC3:
    case WP_VOICE_CODEC_LC3_SPREAD:
        kind = VENC_LC3;
        break;
    case WP_VOICE_CODEC_MSBC:
        kind = VENC_MSBC;
        break;
    case WP_VOICE_CODEC_CVSD:
        kind = VENC_CVSD;
        break;
    default:
        WP_LOG_INFO("voice", "codec %u: no encoder, downlink stays silent", (unsigned)link->codec);
        return NULL;
    }

    wp_voice_encoder_t *e = (wp_voice_encoder_t *)calloc(1, sizeof(*e));
    if (!e) {
        if (out_failed) *out_failed = true;
        return NULL;
    }
    e->link = *link;
    e->session = session;
    e->kind = kind;

    switch (kind) {
    case VENC_LC3:
        e->lc3 = wpn_lc3_encoder_create(WP_VOICE_LC3_FRAME_US, WP_VOICE_LC3_RATE, WP_VOICE_OUTPUT_RATE);
        if (!e->lc3) goto fail;
        break;
    case VENC_MSBC: {
        static const char *keys[] = { "msbc" };
        static const char *vals[] = { "1" };
        e->ff = wp_ffmpeg_enc_create("sbc", keys, vals, 1, WP_VOICE_MSBC_RATE, MSBC_FRAME_SAMPLES);
        if (!e->ff) goto fail;
        break;
    }
    case VENC_CVSD:
        e->ff = wp_ffmpeg_enc_create_pcm(WP_VOICE_CVSD_RATE);
        if (!e->ff) goto fail;
        break;
    }

    e->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!e->wake) goto fail;
    e->thread = CreateThread(NULL, 0, enc_thread_proc, e, 0, NULL);
    if (!e->thread) goto fail;
    return e;

fail:
    if (e->wake) CloseHandle(e->wake);
    if (e->lc3) wpn_lc3_encoder_free(e->lc3);
    wp_ffmpeg_enc_destroy(e->ff);
    free(e);
    if (out_failed) *out_failed = true;
    return NULL;
}

void wp_voice_encoder_advance_link(wp_voice_encoder_t *e, int samples) {
    if (!e || samples == 0) return;
    InterlockedExchangeAdd64(&e->link_samples, (LONG64)samples);
}

void wp_voice_encoder_destroy(wp_voice_encoder_t *e) {
    if (!e) return;
    InterlockedExchange(&e->stopping, 1);
    if (e->wake) SetEvent(e->wake);
    if (e->thread) {
        WaitForSingleObject(e->thread, INFINITE);
        CloseHandle(e->thread);
    }
    if (e->wake) CloseHandle(e->wake);
    if (e->lc3) wpn_lc3_encoder_free(e->lc3);
    wp_ffmpeg_enc_destroy(e->ff);
    WP_LOG_INFO("voice", "codec %u downlink ended: %lld frames, %lld dropped, %lld repeated, %lld resyncs, %lld gaps, %lld stuck",
                (unsigned)e->link.codec, (long long)(e->frames - e->stuck_dropped),
                (long long)e->dropped, (long long)e->repeated, (long long)e->resyncs,
                (long long)e->gaps, (long long)e->stuck_dropped);
    free(e);
}
