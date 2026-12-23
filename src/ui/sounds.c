#define COBJMACROS
#include "ui/sounds.h"
#include "common/log.h"
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SND_PI           3.14159265358979323846
#define SND_PEAK         0.25f
#define SND_WAKE_LEAD_MS 300

static const GUID g_snd_clsid_enum = {
    0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E }
};
static const GUID g_snd_iid_enum = {
    0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 }
};
static const GUID g_snd_iid_audio_client = {
    0x1CB9AD4C, 0xDBFA, 0x4C32, { 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2 }
};
static const GUID g_snd_iid_render_client = {
    0xF294ACFC, 0x3146, 0x4483, { 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2 }
};
static const GUID g_snd_iid_meter = {
    0xC02216F6, 0x8C67, 0x4B5B, { 0x9D, 0x00, 0xD0, 0x08, 0xE7, 0x3E, 0x00, 0x64 }
};
static const GUID g_snd_float_subformat = {
    0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 }
};

typedef struct snd_partial {
    double ratio;
    double level;
} snd_partial_t;

typedef struct snd_voice {
    double start, freq, length, gain, decay;
    const snd_partial_t *partials;
    int partial_count;
    double pan, glide_from, glide_time;
} snd_voice_t;

static const snd_partial_t g_warm[3] = { { 1.0, 1.0 }, { 2.0, 0.18 }, { 3.0, 0.04 } };
static const snd_partial_t g_soft[2] = { { 1.0, 1.0 }, { 2.0, 0.10 } };
static const snd_partial_t g_pure[2] = { { 1.0, 1.0 }, { 2.0, 0.04 } };
static const snd_partial_t g_thud[3] = { { 1.0, 1.0 }, { 2.0, 0.25 }, { 3.0, 0.06 } };

static int get_score(wp_sound_cue_t cue, snd_voice_t out[4]) {
    switch (cue) {
    case WP_CUE_ON:
        out[0] = (snd_voice_t){ 0.00, 329.63, 0.34, 0.80, 0.20, g_warm, 3, 0.0, 0.0, 0.0 };
        out[1] = (snd_voice_t){ 0.09, 493.88, 0.46, 0.85, 0.26, g_warm, 3, 0.0, 0.0, 0.0 };
        return 2;
    case WP_CUE_OFF:
        out[0] = (snd_voice_t){ 0.00, 493.88, 0.30, 0.70, 0.18, g_soft, 2, 0.0, 0.0, 0.0 };
        out[1] = (snd_voice_t){ 0.09, 329.63, 0.44, 0.80, 0.24, g_soft, 2, 0.0, 0.0, 0.0 };
        return 2;
    case WP_CUE_STANDARD:
        out[0] = (snd_voice_t){ 0.00, 392.00, 0.45, 0.90, 0.24, g_warm, 3, 0.0, 0.0, 0.0 };
        return 1;
    case WP_CUE_VOICE_ISOLATION:
        out[0] = (snd_voice_t){ 0.00, 440.00, 0.48, 0.90, 0.26, g_pure, 2, 0.0, 587.33, 0.09 };
        return 1;
    case WP_CUE_WIDE_SPECTRUM:
        out[0] = (snd_voice_t){ 0.00, 261.63, 0.56, 0.55, 0.30, g_warm, 3,  0.0, 0.0, 0.0 };
        out[1] = (snd_voice_t){ 0.05, 392.00, 0.52, 0.45, 0.28, g_warm, 3, -0.6, 0.0, 0.0 };
        out[2] = (snd_voice_t){ 0.10, 659.25, 0.48, 0.35, 0.24, g_warm, 3,  0.6, 0.0, 0.0 };
        return 3;
    case WP_CUE_ERROR:
    default:
        out[0] = (snd_voice_t){ 0.00, 196.00, 0.16, 0.90, 0.07, g_thud, 3, 0.0, 207.65, 0.04 };
        out[1] = (snd_voice_t){ 0.14, 174.61, 0.22, 0.80, 0.09, g_thud, 3, 0.0, 185.00, 0.04 };
        return 2;
    }
}

static void mix_voice(float *left, float *right, size_t frames, const snd_voice_t *v, int rate) {
    const double attack = 0.008;
    const double fade = 0.015;
    size_t first = (size_t)(v->start * (double)rate);
    if (first >= frames) return;
    size_t count = (size_t)(v->length * (double)rate);
    if (count > frames - first) count = frames - first;
    double angle = (v->pan + 1.0) * SND_PI / 4.0;
    double gain_l = cos(angle) * v->gain;
    double gain_r = sin(angle) * v->gain;
    double phases[4] = { 0.0, 0.0, 0.0, 0.0 };

    for (size_t n = 0; n < count; n++) {
        double t = (double)n / (double)rate;
        double freq = (v->glide_time > 0.0 && t < v->glide_time)
            ? v->glide_from + (v->freq - v->glide_from) * sin(t / v->glide_time * SND_PI * 0.5)
            : v->freq;
        double env = (t < attack) ? (0.5 - 0.5 * cos(SND_PI * t / attack)) : 1.0;
        double rem = v->length - t;
        if (rem < fade) env *= rem / fade;
        double s = 0.0;
        for (int p = 0; p < v->partial_count && p < 4; p++) {
            double ratio = v->partials[p].ratio;
            double level = v->partials[p].level;
            phases[p] += 2.0 * SND_PI * freq * ratio / (double)rate;
            s += sin(phases[p]) * level * exp(-t * (1.0 + 0.6 * (ratio - 1.0)) / v->decay);
        }
        s *= env;
        left[first + n] += (float)(s * gain_l);
        right[first + n] += (float)(s * gain_r);
    }
}

bool wp_sounds_render_cue(wp_sound_cue_t cue, int sample_rate,
                          float **out_stereo, size_t *out_frames) {
    if (!out_stereo || !out_frames || sample_rate <= 0) return false;
    *out_stereo = NULL;
    *out_frames = 0;
    snd_voice_t voices[4];
    int vcount = get_score(cue, voices);
    double end = 0.0;
    for (int i = 0; i < vcount; i++) {
        double ve = voices[i].start + voices[i].length;
        if (ve > end) end = ve;
    }
    size_t frames = (size_t)((end + 0.02) * (double)sample_rate);
    if (frames == 0) return false;

    float *left = (float *)calloc(frames, sizeof(float));
    float *right = (float *)calloc(frames, sizeof(float));
    float *stereo = (float *)calloc(frames * 2u, sizeof(float));
    if (!left || !right || !stereo) {
        free(left);
        free(right);
        free(stereo);
        return false;
    }
    for (int i = 0; i < vcount; i++) {
        mix_voice(left, right, frames, &voices[i], sample_rate);
    }
    float peak = 0.0f;
    for (size_t i = 0; i < frames; i++) {
        float al = fabsf(left[i]);
        float ar = fabsf(right[i]);
        if (al > peak) peak = al;
        if (ar > peak) peak = ar;
    }
    float scale = peak > 0.0f ? (SND_PEAK / peak) : 0.0f;
    for (size_t i = 0; i < frames; i++) {
        stereo[i * 2u] = left[i] * scale;
        stereo[i * 2u + 1u] = right[i] * scale;
    }
    free(left);
    free(right);
    *out_stereo = stereo;
    *out_frames = frames;
    return true;
}

static SRWLOCK g_snd_lock = SRWLOCK_INIT;
static IAudioClient *g_playing = NULL;
static LONG g_snd_gen = 0;

static void close_client(IAudioClient *c) {
    if (!c) return;
    IAudioClient_Stop(c);
    IAudioClient_Release(c);
}

static bool is_device_silent(IMMDevice *dev) {
    IAudioMeterInformation *meter = NULL;
    if (FAILED(IMMDevice_Activate(dev, &g_snd_iid_meter, CLSCTX_ALL, NULL, (void **)&meter)) || !meter) {
        return true;
    }
    float peak = 0.0f;
    bool silent = FAILED(IAudioMeterInformation_GetPeakValue(meter, &peak)) || peak <= 0.0f;
    IAudioMeterInformation_Release(meter);
    return silent;
}

typedef struct snd_play_req {
    wp_sound_cue_t cue;
    LONG gen;
} snd_play_req_t;

static DWORD WINAPI play_thread_proc(LPVOID param) {
    snd_play_req_t *req = (snd_play_req_t *)param;
    wp_sound_cue_t cue = req->cue;
    LONG gen = req->gen;
    free(req);

    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IMMDeviceEnumerator *en = NULL;
    IMMDevice *dev = NULL;
    IAudioClient *client = NULL;
    IAudioRenderClient *render = NULL;
    WAVEFORMATEX *mix = NULL;
    float *stereo = NULL;
    size_t sframes = 0;

    if (FAILED(CoCreateInstance(&g_snd_clsid_enum, NULL, CLSCTX_INPROC_SERVER,
                                &g_snd_iid_enum, (void **)&en)) || !en) {
        goto done;
    }
    if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eMultimedia, &dev)) || !dev) {
        goto done;
    }
    bool silent = is_device_silent(dev);
    if (FAILED(IMMDevice_Activate(dev, &g_snd_iid_audio_client, CLSCTX_ALL, NULL, (void **)&client)) || !client) {
        goto done;
    }
    if (FAILED(IAudioClient_GetMixFormat(client, &mix)) || !mix) {
        goto done;
    }
    bool is_float = (mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
    if (!is_float && mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE *ext = (const WAVEFORMATEXTENSIBLE *)mix;
        is_float = (memcmp(&ext->SubFormat, &g_snd_float_subformat, sizeof(GUID)) == 0);
    }
    if (!is_float || mix->wBitsPerSample != 32 || mix->nChannels < 1) {
        goto done;
    }
    int rate = (int)mix->nSamplesPerSec;
    int ch = (int)mix->nChannels;
    if (!wp_sounds_render_cue(cue, rate, &stereo, &sframes)) {
        goto done;
    }
    UINT32 lead = silent ? (UINT32)(SND_WAKE_LEAD_MS * rate / 1000) : 0;
    UINT32 total = lead + (UINT32)sframes;
    REFERENCE_TIME dur = (REFERENCE_TIME)(((int64_t)(total + (UINT32)(rate / 10)) * 10000000LL) / rate);
    if (FAILED(IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, 0, dur, 0, mix, NULL))) {
        goto done;
    }
    if (FAILED(IAudioClient_GetService(client, &g_snd_iid_render_client, (void **)&render)) || !render) {
        goto done;
    }
    BYTE *buf = NULL;
    if (FAILED(IAudioRenderClient_GetBuffer(render, total, &buf)) || !buf) {
        goto done;
    }
    float *dst = (float *)buf;
    memset(dst, 0, (size_t)total * (size_t)ch * sizeof(float));
    for (size_t i = 0; i < sframes; i++) {
        size_t at = ((size_t)lead + i) * (size_t)ch;
        if (ch == 1) {
            dst[at] = (stereo[i * 2u] + stereo[i * 2u + 1u]) * 0.5f;
        } else {
            dst[at] = stereo[i * 2u];
            dst[at + 1] = stereo[i * 2u + 1u];
        }
    }
    IAudioRenderClient_ReleaseBuffer(render, total, 0);

    AcquireSRWLockExclusive(&g_snd_lock);
    if (gen != g_snd_gen) {
        ReleaseSRWLockExclusive(&g_snd_lock);
        goto done;
    }
    if (g_playing) {
        close_client(g_playing);
        g_playing = NULL;
    }
    if (SUCCEEDED(IAudioClient_Start(client))) {
        g_playing = client;
        client = NULL; /* owned by g_playing */
    }
    ReleaseSRWLockExclusive(&g_snd_lock);

    Sleep((DWORD)((total * 1000u) / (UINT32)rate + 100u));

    AcquireSRWLockExclusive(&g_snd_lock);
    if (g_playing && InterlockedCompareExchange(&g_snd_gen, 0, 0) == gen) {
        close_client(g_playing);
        g_playing = NULL;
    }
    ReleaseSRWLockExclusive(&g_snd_lock);

done:
    free(stereo);
    if (mix) CoTaskMemFree(mix);
    if (render) IAudioRenderClient_Release(render);
    if (client) IAudioClient_Release(client);
    if (dev) IMMDevice_Release(dev);
    if (en) IMMDeviceEnumerator_Release(en);
    if (SUCCEEDED(co_hr)) CoUninitialize();
    return 0;
}

void wp_sounds_play(wp_sound_cue_t cue) {
    snd_play_req_t *req = (snd_play_req_t *)malloc(sizeof(*req));
    if (!req) return;
    req->cue = cue;
    AcquireSRWLockExclusive(&g_snd_lock);
    req->gen = InterlockedIncrement(&g_snd_gen);
    ReleaseSRWLockExclusive(&g_snd_lock);
    if (!QueueUserWorkItem(play_thread_proc, req, WT_EXECUTEDEFAULT)) {
        free(req);
    }
}
