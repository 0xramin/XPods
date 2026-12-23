#include "audio/native_audio_dlls.h"
#include "common/log.h"

/* ---- Shared lazy DLL loader lock & path helpers ---- */

static INIT_ONCE g_dll_lock_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_dll_lock;

static BOOL CALLBACK init_dll_lock(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&g_dll_lock);
    return TRUE;
}

static void lock_dlls(void) {
    InitOnceExecuteOnce(&g_dll_lock_once, init_dll_lock, NULL, NULL);
    EnterCriticalSection(&g_dll_lock);
}

static void unlock_dlls(void) {
    LeaveCriticalSection(&g_dll_lock);
}

bool wp_audio_exe_dir_w(wchar_t out[MAX_PATH]) {
    DWORD n = GetModuleFileNameW(NULL, out, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        out[0] = L'\0';
        return false;
    }
    wchar_t *slash = wcsrchr(out, L'\\');
    if (slash) *slash = L'\0';
    return true;
}

bool wp_audio_path_rel_w(const wchar_t *rel, wchar_t out[MAX_PATH]) {
    wchar_t dir[MAX_PATH];
    if (!wp_audio_exe_dir_w(dir)) return false;
    int w = swprintf(out, MAX_PATH, L"%s\\%s", dir, rel);
    return w > 0 && w < MAX_PATH;
}

bool wp_audio_file_exists_w(const wchar_t *path, uint64_t *out_size) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &data)) return false;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
    if (out_size) {
        *out_size = ((uint64_t)data.nFileSizeHigh << 32) | (uint64_t)data.nFileSizeLow;
    }
    return true;
}

static HMODULE load_dll_from_exe_or_path(const wchar_t *name) {
    wchar_t full[MAX_PATH];
    if (wp_audio_path_rel_w(name, full) && wp_audio_file_exists_w(full, NULL)) {
        HMODULE h = LoadLibraryExW(full, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (h) return h;
    }
    return LoadLibraryW(name);
}

bool wp_audio_dll_available_w(const wchar_t *dll_name) {
    wchar_t full[MAX_PATH];
    if (wp_audio_path_rel_w(dll_name, full) && wp_audio_file_exists_w(full, NULL)) {
        return true;
    }
    wchar_t found[MAX_PATH];
    return SearchPathW(NULL, dll_name, NULL, MAX_PATH, found, NULL) > 0;
}

/* ---- RNNoise (rnnoise.dll) ---- */

typedef void *(*fn_rnnoise_create)(void *model);
typedef float (*fn_rnnoise_process_frame)(void *state, float *out, const float *in);
typedef void  (*fn_rnnoise_destroy)(void *state);

static HMODULE g_rnn_mod = NULL;
static LONG g_rnn_ref = 0;
static fn_rnnoise_create g_rnn_create = NULL;
static fn_rnnoise_process_frame g_rnn_process = NULL;
static fn_rnnoise_destroy g_rnn_destroy = NULL;

struct wp_rnnoise {
    void *state;
};

static bool rnn_acquire(void) {
    lock_dlls();
    if (!g_rnn_mod) {
        HMODULE m = load_dll_from_exe_or_path(L"rnnoise.dll");
        if (!m) { unlock_dlls(); return false; }
        fn_rnnoise_create c = (fn_rnnoise_create)GetProcAddress(m, "rnnoise_create");
        fn_rnnoise_process_frame p = (fn_rnnoise_process_frame)GetProcAddress(m, "rnnoise_process_frame");
        fn_rnnoise_destroy d = (fn_rnnoise_destroy)GetProcAddress(m, "rnnoise_destroy");
        if (!c || !p || !d) {
            FreeLibrary(m);
            unlock_dlls();
            return false;
        }
        g_rnn_mod = m;
        g_rnn_create = c;
        g_rnn_process = p;
        g_rnn_destroy = d;
    }
    g_rnn_ref++;
    unlock_dlls();
    return true;
}

static void rnn_release(void) {
    lock_dlls();
    if (g_rnn_ref > 0) g_rnn_ref--;
    unlock_dlls();
}

wp_rnnoise_t *wp_rnnoise_create(wp_stage_err_t *out_err) {
    if (out_err) *out_err = WP_STAGE_OK;
    if (!rnn_acquire()) {
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    void *st = g_rnn_create(NULL);
    if (!st) {
        rnn_release();
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    wp_rnnoise_t *r = (wp_rnnoise_t *)calloc(1, sizeof(*r));
    if (!r) {
        g_rnn_destroy(st);
        rnn_release();
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    r->state = st;
    return r;
}

float wp_rnnoise_process(wp_rnnoise_t *r, float *output, const float *input) {
    return (r && r->state) ? g_rnn_process(r->state, output, input) : 0.0f;
}

void wp_rnnoise_destroy(wp_rnnoise_t *r) {
    if (!r) return;
    if (r->state && g_rnn_destroy) g_rnn_destroy(r->state);
    free(r);
    rnn_release();
}

/* ---- DeepFilterNet 3 (deepfilter.dll) ---- */

typedef void *(*fn_df_create)(const char *path, float atten_limit_db);
typedef size_t (*fn_df_get_frame_length)(void *state);
typedef void (*fn_df_set_post_filter_beta)(void *state, float beta);
typedef float (*fn_df_process_frame)(void *state, float *input, float *output);
typedef void (*fn_df_free)(void *state);

static HMODULE g_df_mod = NULL;
static LONG g_df_ref = 0;
static fn_df_create g_df_create = NULL;
static fn_df_get_frame_length g_df_frame_len = NULL;
static fn_df_set_post_filter_beta g_df_set_beta = NULL;
static fn_df_process_frame g_df_process = NULL;
static fn_df_free g_df_free = NULL;

struct wp_deepfilter {
    void *state;
};

static bool df_acquire(void) {
    lock_dlls();
    if (!g_df_mod) {
        HMODULE m = load_dll_from_exe_or_path(L"deepfilter.dll");
        if (!m) { unlock_dlls(); return false; }
        fn_df_create c = (fn_df_create)GetProcAddress(m, "df_create");
        fn_df_get_frame_length fl = (fn_df_get_frame_length)GetProcAddress(m, "df_get_frame_length");
        fn_df_set_post_filter_beta sb = (fn_df_set_post_filter_beta)GetProcAddress(m, "df_set_post_filter_beta");
        fn_df_process_frame pf = (fn_df_process_frame)GetProcAddress(m, "df_process_frame");
        fn_df_free fr = (fn_df_free)GetProcAddress(m, "df_free");
        if (!c || !fl || !sb || !pf || !fr) {
            FreeLibrary(m);
            unlock_dlls();
            return false;
        }
        g_df_mod = m;
        g_df_create = c;
        g_df_frame_len = fl;
        g_df_set_beta = sb;
        g_df_process = pf;
        g_df_free = fr;
    }
    g_df_ref++;
    unlock_dlls();
    return true;
}

static void df_release(void) {
    lock_dlls();
    if (g_df_ref > 0) g_df_ref--;
    unlock_dlls();
}

wp_deepfilter_t *wp_deepfilter_create(wp_stage_err_t *out_err) {
    if (out_err) *out_err = WP_STAGE_OK;
    wchar_t path_w[MAX_PATH];
    uint64_t fsize = 0;
    if (!wp_audio_path_rel_w(WP_DFN_MODEL_FILE_W, path_w)
        || !wp_audio_file_exists_w(path_w, &fsize)
        || fsize != WP_DFN_MODEL_SIZE) {
        if (out_err) *out_err = WP_STAGE_ERR_FILE;
        return NULL;
    }
    if (!df_acquire()) {
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    char path_u8[MAX_PATH * 3];
    wp_wide_to_utf8(path_w, path_u8, (int)sizeof(path_u8));
    void *st = g_df_create(path_u8, 100.0f);
    if (!st) {
        df_release();
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    size_t hop = g_df_frame_len(st);
    if (hop != WP_AUDIO_FRAME_SIZE) {
        g_df_free(st);
        df_release();
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    wp_deepfilter_t *df = (wp_deepfilter_t *)calloc(1, sizeof(*df));
    if (!df) {
        g_df_free(st);
        df_release();
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    df->state = st;
    return df;
}

void wp_deepfilter_set_post_filter_beta(wp_deepfilter_t *df, float beta) {
    if (df && df->state && g_df_set_beta) g_df_set_beta(df->state, beta);
}

float wp_deepfilter_process(wp_deepfilter_t *df, float *output, const float *input) {
    return (df && df->state) ? g_df_process(df->state, (float *)(uintptr_t)input, output) : 0.0f;
}

void wp_deepfilter_destroy(wp_deepfilter_t *df) {
    if (!df) return;
    if (df->state && g_df_free) g_df_free(df->state);
    free(df);
    df_release();
}

/* ---- WebRTC APM (webrtc_apm.dll) ---- */

typedef void *(*fn_wapm_create)(int noise_level, int high_pass);
typedef void *(*fn_wapm_create_agc2)(int high_pass, int adaptive, float headroom_db, float max_gain_db,
                                     float initial_gain_db, float max_gain_change_db_per_s,
                                     float max_output_noise_dbfs, float fixed_gain_db);
typedef int (*fn_wapm_process)(void *state, float *frame);
typedef void (*fn_wapm_destroy)(void *state);

static HMODULE g_wapm_mod = NULL;
static LONG g_wapm_ref = 0;
static fn_wapm_create g_wapm_create = NULL;
static fn_wapm_create_agc2 g_wapm_create_agc2 = NULL;
static fn_wapm_process g_wapm_process = NULL;
static fn_wapm_destroy g_wapm_destroy = NULL;

typedef struct wapm_stage {
    wp_mic_stage_t base;
    void *state;
} wapm_stage_t;

static bool wapm_acquire(void) {
    lock_dlls();
    if (!g_wapm_mod) {
        HMODULE m = load_dll_from_exe_or_path(L"webrtc_apm.dll");
        if (!m) { unlock_dlls(); return false; }
        fn_wapm_create c = (fn_wapm_create)GetProcAddress(m, "wapm_create");
        fn_wapm_create_agc2 ca = (fn_wapm_create_agc2)GetProcAddress(m, "wapm_create_agc2");
        fn_wapm_process p = (fn_wapm_process)GetProcAddress(m, "wapm_process");
        fn_wapm_destroy d = (fn_wapm_destroy)GetProcAddress(m, "wapm_destroy");
        if (!c || !ca || !p || !d) {
            FreeLibrary(m);
            unlock_dlls();
            return false;
        }
        g_wapm_mod = m;
        g_wapm_create = c;
        g_wapm_create_agc2 = ca;
        g_wapm_process = p;
        g_wapm_destroy = d;
    }
    g_wapm_ref++;
    unlock_dlls();
    return true;
}

static void wapm_release(void) {
    lock_dlls();
    if (g_wapm_ref > 0) g_wapm_ref--;
    unlock_dlls();
}

static bool wapm_stage_process(wp_mic_stage_t *self, float *frame, size_t len) {
    wapm_stage_t *s = (wapm_stage_t *)self;
    if (len != WP_AUDIO_FRAME_SIZE) return false;
    g_wapm_process(s->state, frame);
    return true;
}

static void wapm_stage_destroy(wp_mic_stage_t *self) {
    wapm_stage_t *s = (wapm_stage_t *)self;
    if (s->state && g_wapm_destroy) g_wapm_destroy(s->state);
    free(s);
    wapm_release();
}

static wp_mic_stage_t *wrap_wapm(void *state, wp_stage_err_t *out_err) {
    if (!state) {
        wapm_release();
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    wapm_stage_t *s = (wapm_stage_t *)calloc(1, sizeof(*s));
    if (!s) {
        g_wapm_destroy(state);
        wapm_release();
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    s->base.process = wapm_stage_process;
    s->base.destroy = wapm_stage_destroy;
    s->state = state;
    return &s->base;
}

wp_mic_stage_t *wp_stage_webrtc_ns_create(wp_stage_err_t *out_err) {
    if (out_err) *out_err = WP_STAGE_OK;
    if (!wapm_acquire()) {
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    return wrap_wapm(g_wapm_create(3, 1), out_err);
}

wp_mic_stage_t *wp_stage_webrtc_agc2_create(float headroom_db, float initial_gain_db,
                                            wp_stage_err_t *out_err) {
    if (out_err) *out_err = WP_STAGE_OK;
    if (!wapm_acquire()) {
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    return wrap_wapm(g_wapm_create_agc2(0, 1, headroom_db, 50.0f, initial_gain_db, 6.0f, -50.0f, 0.0f), out_err);
}

/* ---- ONNX Runtime (onnxruntime.dll, OrtApi v20) ---- */

#define ORT_API_VERSION 20u
#define ORT_LOG_WARN    2
#define ORT_OPT_ALL     99
#define ORT_ARENA       1
#define ORT_MEM_DEFAULT 0
#define ORT_ELEM_FLOAT  1

enum {
    ORT_SLOT_GET_ERROR_MSG = 2,
    ORT_SLOT_CREATE_ENV = 3,
    ORT_SLOT_CREATE_SESSION = 7,
    ORT_SLOT_RUN = 9,
    ORT_SLOT_CREATE_SESSION_OPTS = 10,
    ORT_SLOT_SET_OPT_LEVEL = 23,
    ORT_SLOT_SET_INTRA_THREADS = 24,
    ORT_SLOT_SET_INTER_THREADS = 25,
    ORT_SLOT_GET_INPUT_COUNT = 30,
    ORT_SLOT_GET_OUTPUT_COUNT = 31,
    ORT_SLOT_GET_INPUT_TYPE_INFO = 33,
    ORT_SLOT_GET_OUTPUT_TYPE_INFO = 34,
    ORT_SLOT_GET_INPUT_NAME = 36,
    ORT_SLOT_GET_OUTPUT_NAME = 37,
    ORT_SLOT_CREATE_TENSOR = 49,
    ORT_SLOT_CAST_TENSOR_INFO = 55,
    ORT_SLOT_GET_ELEM_TYPE = 60,
    ORT_SLOT_GET_DIMS_COUNT = 61,
    ORT_SLOT_GET_DIMS = 62,
    ORT_SLOT_CREATE_CPU_MEM_INFO = 69,
    ORT_SLOT_ALLOC_FREE = 76,
    ORT_SLOT_GET_DEFAULT_ALLOC = 78,
    ORT_SLOT_RELEASE_STATUS = 93,
    ORT_SLOT_RELEASE_MEM_INFO = 94,
    ORT_SLOT_RELEASE_SESSION = 95,
    ORT_SLOT_RELEASE_VALUE = 96,
    ORT_SLOT_RELEASE_TYPE_INFO = 98,
    ORT_SLOT_RELEASE_SESSION_OPTS = 100,
    ORT_SLOT_RELEASE_ENV = 92,
    ORT_SLOT_GET_METADATA = 111,
    ORT_SLOT_LOOKUP_METADATA = 116,
    ORT_SLOT_RELEASE_METADATA = 118,
    ORT_SLOT_ADD_CONFIG_ENTRY = 130
};

typedef struct ort_api_base {
    const void *(*get_api)(uint32_t version);
    const char *(*get_version_string)(void);
} ort_api_base_t;

typedef const ort_api_base_t *(*fn_ort_get_api_base)(void);
typedef const char *(*fn_ort_get_err_msg)(void *status);
typedef void (*fn_ort_release)(void *ptr);
typedef void *(*fn_ort_create_env)(int level, const char *logid, void **out);
typedef void *(*fn_ort_create_session_opts)(void **out);
typedef void *(*fn_ort_set_int_opt)(void *opts, int val);
typedef void *(*fn_ort_add_cfg)(void *opts, const char *k, const char *v);
typedef void *(*fn_ort_create_session)(void *env, const wchar_t *path, void *opts, void **out);
typedef void *(*fn_ort_get_count)(void *session, size_t *out);
typedef void *(*fn_ort_get_type_info)(void *session, size_t idx, void **out);
typedef void *(*fn_ort_get_name)(void *session, size_t idx, void *alloc, char **out);
typedef void *(*fn_ort_cast_tensor)(void *type_info, void **out);
typedef void *(*fn_ort_get_elem_type)(void *tensor_info, int *out);
typedef void *(*fn_ort_get_dims_count)(void *tensor_info, size_t *out);
typedef void *(*fn_ort_get_dims)(void *tensor_info, int64_t *vals, size_t count);
typedef void *(*fn_ort_create_mem_info)(int alloc_type, int mem_type, void **out);
typedef void *(*fn_ort_create_tensor)(void *mem_info, void *data, size_t bytes,
                                      const int64_t *shape, size_t shape_len, int type, void **out);
typedef void *(*fn_ort_get_default_alloc)(void **out);
typedef void *(*fn_ort_alloc_free)(void *alloc, void *ptr);
typedef void *(*fn_ort_run)(void *session, void *run_opts, const char *const *in_names,
                            void *const *in_vals, size_t in_count,
                            const char *const *out_names, size_t out_count, void **out_vals);
typedef void *(*fn_ort_get_meta)(void *session, void **out);
typedef void *(*fn_ort_lookup_meta)(void *meta, void *alloc, const char *key, char **out);

static HMODULE g_ort_mod = NULL;
static LONG g_ort_ref = 0;
static void **g_ort_api = NULL;
static void *g_ort_env = NULL;
static void *g_ort_alloc = NULL;

static bool ort_check(void *status, void **api) {
    if (!status) return true;
    fn_ort_get_err_msg msg_fn = (fn_ort_get_err_msg)api[ORT_SLOT_GET_ERROR_MSG];
    fn_ort_release rel_fn = (fn_ort_release)api[ORT_SLOT_RELEASE_STATUS];
    WP_LOG_ERROR("onnx", "ONNX Runtime: %s", msg_fn ? msg_fn(status) : "unknown error");
    if (rel_fn) rel_fn(status);
    return false;
}

static bool ort_acquire(void) {
    lock_dlls();
    if (!g_ort_mod) {
        HMODULE m = load_dll_from_exe_or_path(L"onnxruntime.dll");
        if (!m) { unlock_dlls(); return false; }
        fn_ort_get_api_base get_base = (fn_ort_get_api_base)GetProcAddress(m, "OrtGetApiBase");
        if (!get_base) { FreeLibrary(m); unlock_dlls(); return false; }
        const ort_api_base_t *base = get_base();
        void **api = base ? (void **)(uintptr_t)base->get_api(ORT_API_VERSION) : NULL;
        if (!api) { FreeLibrary(m); unlock_dlls(); return false; }
        void *env = NULL;
        void *alloc = NULL;
        if (!ort_check(((fn_ort_create_env)api[ORT_SLOT_CREATE_ENV])(ORT_LOG_WARN, "xpods", &env), api)
            || !ort_check(((fn_ort_get_default_alloc)api[ORT_SLOT_GET_DEFAULT_ALLOC])(&alloc), api)) {
            if (env) ((fn_ort_release)api[ORT_SLOT_RELEASE_ENV])(env);
            FreeLibrary(m);
            unlock_dlls();
            return false;
        }
        g_ort_mod = m;
        g_ort_api = api;
        g_ort_env = env;
        g_ort_alloc = alloc;
    }
    g_ort_ref++;
    unlock_dlls();
    return true;
}

static void ort_release(void) {
    lock_dlls();
    if (g_ort_ref > 0) g_ort_ref--;
    unlock_dlls();
}

struct wp_onnx_model {
    void *session;
    int input_count;
    int output_count;
    char **names;
    float **buffers;
    size_t *lengths;
    void **values;
};

static bool bind_tensor(wp_onnx_model_t *m, int i, size_t idx, bool is_input, void *mem_info) {
    void *type_info = NULL;
    fn_ort_get_type_info gti = (fn_ort_get_type_info)g_ort_api[is_input ? ORT_SLOT_GET_INPUT_TYPE_INFO : ORT_SLOT_GET_OUTPUT_TYPE_INFO];
    if (!ort_check(gti(m->session, idx, &type_info), g_ort_api)) return false;

    bool ok = false;
    void *tensor_info = NULL;
    int elem_type = 0;
    size_t rank = 0;
    if (!ort_check(((fn_ort_cast_tensor)g_ort_api[ORT_SLOT_CAST_TENSOR_INFO])(type_info, &tensor_info), g_ort_api)
        || !tensor_info
        || !ort_check(((fn_ort_get_elem_type)g_ort_api[ORT_SLOT_GET_ELEM_TYPE])(tensor_info, &elem_type), g_ort_api)
        || elem_type != ORT_ELEM_FLOAT
        || !ort_check(((fn_ort_get_dims_count)g_ort_api[ORT_SLOT_GET_DIMS_COUNT])(tensor_info, &rank), g_ort_api)
        || rank > 16) {
        goto done;
    }
    int64_t shape[16];
    if (!ort_check(((fn_ort_get_dims)g_ort_api[ORT_SLOT_GET_DIMS])(tensor_info, shape, rank), g_ort_api)) {
        goto done;
    }
    size_t len = 1;
    for (size_t d = 0; d < rank; d++) {
        if (shape[d] < 1) shape[d] = 1;
        len *= (size_t)shape[d];
    }
    float *buf = (float *)calloc(len > 0 ? len : 1, sizeof(float));
    if (!buf) goto done;
    void *val = NULL;
    if (!ort_check(((fn_ort_create_tensor)g_ort_api[ORT_SLOT_CREATE_TENSOR])(
            mem_info, buf, len * sizeof(float), shape, rank, ORT_ELEM_FLOAT, &val), g_ort_api)) {
        free(buf);
        goto done;
    }
    m->buffers[i] = buf;
    m->lengths[i] = len;
    m->values[i] = val;
    ok = true;
done:
    ((fn_ort_release)g_ort_api[ORT_SLOT_RELEASE_TYPE_INFO])(type_info);
    return ok;
}

wp_onnx_model_t *wp_onnx_create(const char *file_name, int intra_op_threads, wp_stage_err_t *out_err) {
    if (out_err) *out_err = WP_STAGE_OK;
    if (!file_name) {
        if (out_err) *out_err = WP_STAGE_ERR_FILE;
        return NULL;
    }
    wchar_t fname_w[MAX_PATH];
    wp_utf8_to_wide(file_name, fname_w, MAX_PATH);
    wchar_t rel[MAX_PATH];
    swprintf(rel, MAX_PATH, L"models\\%s", fname_w);
    wchar_t path_w[MAX_PATH];
    if (!wp_audio_path_rel_w(rel, path_w) || !wp_audio_file_exists_w(path_w, NULL)) {
        if (out_err) *out_err = WP_STAGE_ERR_FILE;
        return NULL;
    }
    if (!ort_acquire()) {
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }

    wp_onnx_model_t *m = (wp_onnx_model_t *)calloc(1, sizeof(*m));
    void *opts = NULL;
    void *mem_info = NULL;
    if (!m) { ort_release(); if (out_err) *out_err = WP_STAGE_ERR_OTHER; return NULL; }

    if (!ort_check(((fn_ort_create_session_opts)g_ort_api[ORT_SLOT_CREATE_SESSION_OPTS])(&opts), g_ort_api)
        || !ort_check(((fn_ort_set_int_opt)g_ort_api[ORT_SLOT_SET_OPT_LEVEL])(opts, ORT_OPT_ALL), g_ort_api)
        || !ort_check(((fn_ort_set_int_opt)g_ort_api[ORT_SLOT_SET_INTRA_THREADS])(opts, intra_op_threads), g_ort_api)
        || !ort_check(((fn_ort_set_int_opt)g_ort_api[ORT_SLOT_SET_INTER_THREADS])(opts, 1), g_ort_api)
        || !ort_check(((fn_ort_add_cfg)g_ort_api[ORT_SLOT_ADD_CONFIG_ENTRY])(opts, "session.intra_op.allow_spinning", "0"), g_ort_api)
        || !ort_check(((fn_ort_add_cfg)g_ort_api[ORT_SLOT_ADD_CONFIG_ENTRY])(opts, "session.set_denormal_as_zero", "1"), g_ort_api)
        || !ort_check(((fn_ort_create_session)g_ort_api[ORT_SLOT_CREATE_SESSION])(g_ort_env, path_w, opts, &m->session), g_ort_api)) {
        if (opts) ((fn_ort_release)g_ort_api[ORT_SLOT_RELEASE_SESSION_OPTS])(opts);
        wp_onnx_destroy(m);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    ((fn_ort_release)g_ort_api[ORT_SLOT_RELEASE_SESSION_OPTS])(opts);

    size_t in_c = 0, out_c = 0;
    if (!ort_check(((fn_ort_get_count)g_ort_api[ORT_SLOT_GET_INPUT_COUNT])(m->session, &in_c), g_ort_api)
        || !ort_check(((fn_ort_get_count)g_ort_api[ORT_SLOT_GET_OUTPUT_COUNT])(m->session, &out_c), g_ort_api)
        || in_c != out_c || in_c == 0) {
        wp_onnx_destroy(m);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }

    m->input_count = (int)in_c;
    m->output_count = (int)out_c;
    int total = m->input_count + m->output_count;
    m->names = (char **)calloc((size_t)total, sizeof(char *));
    m->buffers = (float **)calloc((size_t)total, sizeof(float *));
    m->lengths = (size_t *)calloc((size_t)total, sizeof(size_t));
    m->values = (void **)calloc((size_t)total, sizeof(void *));
    if (!m->names || !m->buffers || !m->lengths || !m->values) {
        wp_onnx_destroy(m);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }

    if (!ort_check(((fn_ort_create_mem_info)g_ort_api[ORT_SLOT_CREATE_CPU_MEM_INFO])(ORT_ARENA, ORT_MEM_DEFAULT, &mem_info), g_ort_api)) {
        wp_onnx_destroy(m);
        if (out_err) *out_err = WP_STAGE_ERR_OTHER;
        return NULL;
    }
    for (int i = 0; i < total; i++) {
        bool is_in = (i < m->input_count);
        size_t idx = (size_t)(is_in ? i : (i - m->input_count));
        fn_ort_get_name gn = (fn_ort_get_name)g_ort_api[is_in ? ORT_SLOT_GET_INPUT_NAME : ORT_SLOT_GET_OUTPUT_NAME];
        if (!ort_check(gn(m->session, idx, g_ort_alloc, &m->names[i]), g_ort_api)
            || !bind_tensor(m, i, idx, is_in, mem_info)) {
            ((fn_ort_release)g_ort_api[ORT_SLOT_RELEASE_MEM_INFO])(mem_info);
            wp_onnx_destroy(m);
            if (out_err) *out_err = WP_STAGE_ERR_OTHER;
            return NULL;
        }
    }
    ((fn_ort_release)g_ort_api[ORT_SLOT_RELEASE_MEM_INFO])(mem_info);

    for (int i = 1; i < m->input_count; i++) {
        if (m->lengths[i] != m->lengths[m->input_count + i]) {
            wp_onnx_destroy(m);
            if (out_err) *out_err = WP_STAGE_ERR_OTHER;
            return NULL;
        }
    }
    return m;
}

void wp_onnx_destroy(wp_onnx_model_t *m) {
    if (!m) return;
    int total = m->input_count + m->output_count;
    if (g_ort_api) {
        for (int i = 0; i < total; i++) {
            if (m->values && m->values[i]) ((fn_ort_release)g_ort_api[ORT_SLOT_RELEASE_VALUE])(m->values[i]);
            if (m->names && m->names[i]) ((fn_ort_alloc_free)g_ort_api[ORT_SLOT_ALLOC_FREE])(g_ort_alloc, m->names[i]);
            if (m->buffers) free(m->buffers[i]);
        }
        if (m->session) ((fn_ort_release)g_ort_api[ORT_SLOT_RELEASE_SESSION])(m->session);
    }
    free(m->names);
    free(m->buffers);
    free(m->lengths);
    free(m->values);
    free(m);
    ort_release();
}

float *wp_onnx_input(wp_onnx_model_t *m) { return m ? m->buffers[0] : NULL; }
size_t wp_onnx_input_len(const wp_onnx_model_t *m) { return m ? m->lengths[0] : 0; }
const float *wp_onnx_output(const wp_onnx_model_t *m) { return m ? m->buffers[m->input_count] : NULL; }
size_t wp_onnx_output_len(const wp_onnx_model_t *m) { return m ? m->lengths[m->input_count] : 0; }
float *wp_onnx_state(wp_onnx_model_t *m, int index) { return (m && index >= 1 && index < m->input_count) ? m->buffers[index] : NULL; }
size_t wp_onnx_state_len(const wp_onnx_model_t *m, int index) { return (m && index >= 1 && index < m->input_count) ? m->lengths[index] : 0; }

bool wp_onnx_run(wp_onnx_model_t *m) {
    if (!m || !m->session) return false;
    fn_ort_run run_fn = (fn_ort_run)g_ort_api[ORT_SLOT_RUN];
    if (!ort_check(run_fn(m->session, NULL,
                          (const char *const *)m->names, m->values, (size_t)m->input_count,
                          (const char *const *)(m->names + m->input_count), (size_t)m->output_count,
                          m->values + m->input_count), g_ort_api)) {
        return false;
    }
    for (int i = 1; i < m->input_count; i++) {
        int o = m->input_count + i;
        void *tv = m->values[i]; m->values[i] = m->values[o]; m->values[o] = tv;
        float *tb = m->buffers[i]; m->buffers[i] = m->buffers[o]; m->buffers[o] = tb;
    }
    return true;
}

char *wp_onnx_metadata(wp_onnx_model_t *m, const char *key) {
    if (!m || !m->session || !key) return NULL;
    void *meta = NULL;
    if (!ort_check(((fn_ort_get_meta)g_ort_api[ORT_SLOT_GET_METADATA])(m->session, &meta), g_ort_api)) {
        return NULL;
    }
    char *val = NULL;
    char *copy = NULL;
    if (ort_check(((fn_ort_lookup_meta)g_ort_api[ORT_SLOT_LOOKUP_METADATA])(meta, g_ort_alloc, key, &val), g_ort_api) && val) {
        copy = wp_strdup(val);
        ((fn_ort_alloc_free)g_ort_api[ORT_SLOT_ALLOC_FREE])(g_ort_alloc, val);
    }
    ((fn_ort_release)g_ort_api[ORT_SLOT_RELEASE_METADATA])(meta);
    return copy;
}

/* ---- FFmpeg 7.1 (avcodec-61, avutil-59, swresample-5) ---- */

#define FF_MAX_UNIT       1024u
#define FF_PADDING        64u
#define FF_ERR_AGAIN      (-11)
#define FF_LOG_ERROR      16
#define FF_FMT_S16        1
#define FF_FMT_FLT        3
#define FF_OFF_EXTRADATA  72
#define FF_OFF_EXTRASZ    80
#define FF_OFF_TIMEBASE   84
#define FF_OFF_SR         344
#define FF_OFF_SFMT       348
#define FF_OFF_CHLAYOUT   352
#define FF_OFF_FRAMESZ    376
#define FF_OFF_PKT_DATA   24
#define FF_OFF_PKT_SIZE   32
#define FF_OFF_FRM_EXT    96
#define FF_OFF_FRM_NB     112
#define FF_OFF_FRM_FMT    116
#define FF_OFF_FRM_CH     408
#define FF_CHLAYOUT_SIZE  24

typedef void *(*fn_av_find_codec)(const char *name);
typedef uint8_t *(*fn_av_alloc_ctx)(void *codec);
typedef int (*fn_av_open2)(uint8_t *ctx, void *codec, void **opts);
typedef void (*fn_av_free_ctx)(uint8_t **ctx);
typedef void (*fn_av_flush)(uint8_t *ctx);
typedef int (*fn_av_send_pkt)(uint8_t *ctx, uint8_t *pkt);
typedef int (*fn_av_recv_frm)(uint8_t *ctx, uint8_t *frm);
typedef int (*fn_av_send_frm)(uint8_t *ctx, uint8_t *frm);
typedef int (*fn_av_recv_pkt)(uint8_t *ctx, uint8_t *pkt);
typedef uint8_t *(*fn_av_pkt_alloc)(void);
typedef void (*fn_av_pkt_free)(uint8_t **pkt);
typedef void (*fn_av_pkt_unref)(uint8_t *pkt);
typedef void *(*fn_av_mallocz)(size_t sz);
typedef void (*fn_av_log_level)(int level);
typedef uint8_t *(*fn_av_frm_alloc)(void);
typedef void (*fn_av_frm_free)(uint8_t **frm);
typedef int (*fn_av_frm_get_buf)(uint8_t *frm, int align);
typedef int (*fn_av_frm_writable)(uint8_t *frm);
typedef void (*fn_av_ch_default)(uint8_t *layout, int ch);
typedef int (*fn_av_dict_set)(void **dict, const char *k, const char *v, int flags);
typedef void (*fn_av_dict_free)(void **dict);
typedef int (*fn_swr_opts2)(void **s, uint8_t *ol, int ofmt, int orate,
                            uint8_t *il, int ifmt, int irate, int loff, void *lctx);
typedef int (*fn_swr_init)(void *s);
typedef int (*fn_swr_convert)(void *s, uint8_t **out, int oc, const uint8_t **in, int ic);
typedef void (*fn_swr_free)(void **s);

typedef struct ff_syms {
    HMODULE m_codec, m_util, m_swr;
    LONG ref;
    fn_av_find_codec find_dec, find_enc;
    fn_av_alloc_ctx alloc_ctx;
    fn_av_open2 open2;
    fn_av_free_ctx free_ctx;
    fn_av_flush flush;
    fn_av_send_pkt send_pkt;
    fn_av_recv_frm recv_frm;
    fn_av_send_frm send_frm;
    fn_av_recv_pkt recv_pkt;
    fn_av_pkt_alloc pkt_alloc;
    fn_av_pkt_free pkt_free;
    fn_av_pkt_unref pkt_unref;
    fn_av_mallocz mallocz;
    fn_av_log_level log_level;
    fn_av_frm_alloc frm_alloc;
    fn_av_frm_free frm_free;
    fn_av_frm_get_buf frm_get_buf;
    fn_av_frm_writable frm_writable;
    fn_av_ch_default ch_default;
    fn_av_dict_set dict_set;
    fn_av_dict_free dict_free;
    fn_swr_opts2 swr_opts2;
    fn_swr_init swr_init;
    fn_swr_convert swr_convert;
    fn_swr_free swr_free;
} ff_syms_t;

static ff_syms_t g_ff = {0};

static bool ff_acquire(void) {
    lock_dlls();
    if (!g_ff.m_util) {
        HMODULE mu = load_dll_from_exe_or_path(L"avutil-59.dll");
        HMODULE mc = mu ? load_dll_from_exe_or_path(L"avcodec-61.dll") : NULL;
        HMODULE ms = mc ? load_dll_from_exe_or_path(L"swresample-5.dll") : NULL;
        if (!mu || !mc || !ms) {
            if (ms) FreeLibrary(ms);
            if (mc) FreeLibrary(mc);
            if (mu) FreeLibrary(mu);
            unlock_dlls();
            return false;
        }
        g_ff.m_util = mu; g_ff.m_codec = mc; g_ff.m_swr = ms;
        g_ff.find_dec     = (fn_av_find_codec)GetProcAddress(mc, "avcodec_find_decoder_by_name");
        g_ff.find_enc     = (fn_av_find_codec)GetProcAddress(mc, "avcodec_find_encoder_by_name");
        g_ff.alloc_ctx    = (fn_av_alloc_ctx)GetProcAddress(mc, "avcodec_alloc_context3");
        g_ff.open2        = (fn_av_open2)GetProcAddress(mc, "avcodec_open2");
        g_ff.free_ctx     = (fn_av_free_ctx)GetProcAddress(mc, "avcodec_free_context");
        g_ff.flush        = (fn_av_flush)GetProcAddress(mc, "avcodec_flush_buffers");
        g_ff.send_pkt     = (fn_av_send_pkt)GetProcAddress(mc, "avcodec_send_packet");
        g_ff.recv_frm     = (fn_av_recv_frm)GetProcAddress(mc, "avcodec_receive_frame");
        g_ff.send_frm     = (fn_av_send_frm)GetProcAddress(mc, "avcodec_send_frame");
        g_ff.recv_pkt     = (fn_av_recv_pkt)GetProcAddress(mc, "avcodec_receive_packet");
        g_ff.pkt_alloc    = (fn_av_pkt_alloc)GetProcAddress(mc, "av_packet_alloc");
        g_ff.pkt_free     = (fn_av_pkt_free)GetProcAddress(mc, "av_packet_free");
        g_ff.pkt_unref    = (fn_av_pkt_unref)GetProcAddress(mc, "av_packet_unref");
        g_ff.mallocz      = (fn_av_mallocz)GetProcAddress(mu, "av_mallocz");
        g_ff.log_level    = (fn_av_log_level)GetProcAddress(mu, "av_log_set_level");
        g_ff.frm_alloc    = (fn_av_frm_alloc)GetProcAddress(mu, "av_frame_alloc");
        g_ff.frm_free     = (fn_av_frm_free)GetProcAddress(mu, "av_frame_free");
        g_ff.frm_get_buf  = (fn_av_frm_get_buf)GetProcAddress(mu, "av_frame_get_buffer");
        g_ff.frm_writable = (fn_av_frm_writable)GetProcAddress(mu, "av_frame_make_writable");
        g_ff.ch_default   = (fn_av_ch_default)GetProcAddress(mu, "av_channel_layout_default");
        g_ff.dict_set     = (fn_av_dict_set)GetProcAddress(mu, "av_dict_set");
        g_ff.dict_free    = (fn_av_dict_free)GetProcAddress(mu, "av_dict_free");
        g_ff.swr_opts2    = (fn_swr_opts2)GetProcAddress(ms, "swr_alloc_set_opts2");
        g_ff.swr_init     = (fn_swr_init)GetProcAddress(ms, "swr_init");
        g_ff.swr_convert  = (fn_swr_convert)GetProcAddress(ms, "swr_convert");
        g_ff.swr_free     = (fn_swr_free)GetProcAddress(ms, "swr_free");
        if (!g_ff.find_dec || !g_ff.alloc_ctx || !g_ff.open2 || !g_ff.free_ctx
            || !g_ff.swr_opts2 || !g_ff.swr_init || !g_ff.swr_convert || !g_ff.swr_free) {
            FreeLibrary(ms); FreeLibrary(mc); FreeLibrary(mu);
            memset(&g_ff, 0, sizeof(g_ff));
            unlock_dlls();
            return false;
        }
    }
    g_ff.ref++;
    unlock_dlls();
    return true;
}

static void ff_release(void) {
    lock_dlls();
    if (g_ff.ref > 0) g_ff.ref--;
    unlock_dlls();
}

struct wp_ffmpeg_dec {
    uint8_t *unit;
    int stream_rate;
    uint8_t *ctx;
    uint8_t *pkt;
    uint8_t *frm;
    void *swr;
};

static bool dec_create_swr(wp_ffmpeg_dec_t *d, uint8_t *in_layout, int in_fmt) {
    uint8_t mono[FF_CHLAYOUT_SIZE];
    memset(mono, 0, sizeof(mono));
    g_ff.ch_default(mono, 1);
    void *swr = NULL;
    if (g_ff.swr_opts2(&swr, mono, FF_FMT_FLT, WP_AUDIO_SAMPLE_RATE, in_layout, in_fmt, d->stream_rate, 0, NULL) < 0) {
        return false;
    }
    if (g_ff.swr_init(swr) < 0) {
        g_ff.swr_free(&swr);
        return false;
    }
    d->swr = swr;
    return true;
}

wp_ffmpeg_dec_t *wp_ffmpeg_dec_create(const char *codec, const uint8_t *config, size_t config_len,
                                      int context_rate, int stream_rate) {
    if (!ff_acquire()) return NULL;
    wp_ffmpeg_dec_t *d = (wp_ffmpeg_dec_t *)calloc(1, sizeof(*d));
    if (!d) { ff_release(); return NULL; }
    d->stream_rate = stream_rate;
    d->unit = (uint8_t *)calloc(1, FF_MAX_UNIT + FF_PADDING);
    if (!d->unit) { wp_ffmpeg_dec_destroy(d); return NULL; }

    g_ff.log_level(FF_LOG_ERROR);
    void *dec = g_ff.find_dec(codec);
    if (!dec || (d->ctx = g_ff.alloc_ctx(dec)) == NULL) {
        wp_ffmpeg_dec_destroy(d);
        return NULL;
    }
    if (config && config_len > 0) {
        uint8_t *extra = (uint8_t *)g_ff.mallocz(config_len + FF_PADDING);
        if (!extra) { wp_ffmpeg_dec_destroy(d); return NULL; }
        memcpy(extra, config, config_len);
        *(uint8_t **)(d->ctx + FF_OFF_EXTRADATA) = extra;
        *(int *)(d->ctx + FF_OFF_EXTRASZ) = (int)config_len;
    }
    if (context_rate > 0) *(int *)(d->ctx + FF_OFF_SR) = context_rate;
    if (g_ff.open2(d->ctx, dec, NULL) < 0
        || (d->pkt = g_ff.pkt_alloc()) == NULL
        || (d->frm = g_ff.frm_alloc()) == NULL) {
        wp_ffmpeg_dec_destroy(d);
        return NULL;
    }
    return d;
}

wp_ffmpeg_dec_t *wp_ffmpeg_dec_create_pcm(int pcm_rate) {
    if (!ff_acquire()) return NULL;
    wp_ffmpeg_dec_t *d = (wp_ffmpeg_dec_t *)calloc(1, sizeof(*d));
    if (!d) { ff_release(); return NULL; }
    d->stream_rate = pcm_rate;
    d->unit = (uint8_t *)calloc(1, FF_MAX_UNIT + FF_PADDING);
    uint8_t mono[FF_CHLAYOUT_SIZE];
    memset(mono, 0, sizeof(mono));
    g_ff.ch_default(mono, 1);
    if (!d->unit || !dec_create_swr(d, mono, FF_FMT_S16)) {
        wp_ffmpeg_dec_destroy(d);
        return NULL;
    }
    return d;
}

wp_ffmpeg_dec_t *wp_ffmpeg_dec_create_stereo_mic(void) {
    static const uint8_t cfg[4] = { 0xF8, 0xE6, 0x30, 0x00 };
    return wp_ffmpeg_dec_create("aac", cfg, sizeof(cfg), WP_AUDIO_SAMPLE_RATE, 64000);
}

int wp_ffmpeg_dec_decode(wp_ffmpeg_dec_t *d, const uint8_t *unit, size_t len,
                         float *output, int out_cap) {
    if (!d || !unit || len > FF_MAX_UNIT) return -1;
    memcpy(d->unit, unit, len);
    memset(d->unit + len, 0, FF_PADDING);
    if (!d->ctx) {
        uint8_t *dst = (uint8_t *)output;
        const uint8_t *src = d->unit;
        return g_ff.swr_convert(d->swr, &dst, out_cap, &src, (int)(len / 2u));
    }
    *(uint8_t **)(d->pkt + FF_OFF_PKT_DATA) = d->unit;
    *(int *)(d->pkt + FF_OFF_PKT_SIZE) = (int)len;
    if (g_ff.send_pkt(d->ctx, d->pkt) < 0) return -1;
    int total = 0;
    while (true) {
        int res = g_ff.recv_frm(d->ctx, d->frm);
        if (res == FF_ERR_AGAIN) return total;
        if (res < 0 || (!d->swr && !dec_create_swr(d, d->frm + FF_OFF_FRM_CH, *(int *)(d->frm + FF_OFF_FRM_FMT)))) {
            return -1;
        }
        uint8_t *dst = (uint8_t *)(output + total);
        int conv = g_ff.swr_convert(d->swr, &dst, out_cap - total,
                                    *(const uint8_t ***)(d->frm + FF_OFF_FRM_EXT),
                                    *(int *)(d->frm + FF_OFF_FRM_NB));
        if (conv < 0) return -1;
        total += conv;
    }
}

void wp_ffmpeg_dec_flush(wp_ffmpeg_dec_t *d) {
    if (d && d->ctx && g_ff.flush) g_ff.flush(d->ctx);
}

void wp_ffmpeg_dec_destroy(wp_ffmpeg_dec_t *d) {
    if (!d) return;
    if (d->swr && g_ff.swr_free) g_ff.swr_free(&d->swr);
    if (d->frm && g_ff.frm_free) g_ff.frm_free(&d->frm);
    if (d->pkt && g_ff.pkt_free) g_ff.pkt_free(&d->pkt);
    if (d->ctx && g_ff.free_ctx) g_ff.free_ctx(&d->ctx);
    free(d->unit);
    free(d);
    ff_release();
}

struct wp_ffmpeg_enc {
    int frame_samples;
    int16_t *queue;
    int queued;
    uint8_t *ctx;
    uint8_t *pkt;
    uint8_t *frm;
    void *swr;
};

#define FF_ENC_QUEUE_CAP 4096

static bool enc_create_swr(wp_ffmpeg_enc_t *e, int rate) {
    uint8_t mono[FF_CHLAYOUT_SIZE];
    memset(mono, 0, sizeof(mono));
    g_ff.ch_default(mono, 1);
    void *swr = NULL;
    if (g_ff.swr_opts2(&swr, mono, FF_FMT_S16, rate, mono, FF_FMT_FLT, WP_AUDIO_SAMPLE_RATE, 0, NULL) < 0) {
        return false;
    }
    if (g_ff.swr_init(swr) < 0) {
        g_ff.swr_free(&swr);
        return false;
    }
    e->swr = swr;
    return true;
}

wp_ffmpeg_enc_t *wp_ffmpeg_enc_create(const char *codec, const char *const *opt_keys,
                                      const char *const *opt_vals, size_t opt_count,
                                      int rate, int frame_samples) {
    if (!ff_acquire()) return NULL;
    wp_ffmpeg_enc_t *e = (wp_ffmpeg_enc_t *)calloc(1, sizeof(*e));
    if (!e) { ff_release(); return NULL; }
    e->frame_samples = frame_samples;
    e->queue = (int16_t *)calloc(FF_ENC_QUEUE_CAP, sizeof(int16_t));
    if (!e->queue) { wp_ffmpeg_enc_destroy(e); return NULL; }

    g_ff.log_level(FF_LOG_ERROR);
    void *enc = g_ff.find_enc(codec);
    if (!enc || (e->ctx = g_ff.alloc_ctx(enc)) == NULL) {
        wp_ffmpeg_enc_destroy(e);
        return NULL;
    }
    *(int *)(e->ctx + FF_OFF_TIMEBASE) = 1;
    *(int *)(e->ctx + FF_OFF_TIMEBASE + 4) = rate;
    *(int *)(e->ctx + FF_OFF_SR) = rate;
    *(int *)(e->ctx + FF_OFF_SFMT) = FF_FMT_S16;
    g_ff.ch_default(e->ctx + FF_OFF_CHLAYOUT, 1);

    void *dict = NULL;
    for (size_t i = 0; i < opt_count; i++) {
        if (g_ff.dict_set(&dict, opt_keys[i], opt_vals[i], 0) < 0) {
            g_ff.dict_free(&dict);
            wp_ffmpeg_enc_destroy(e);
            return NULL;
        }
    }
    int op = g_ff.open2(e->ctx, enc, &dict);
    g_ff.dict_free(&dict);
    if (op < 0 || *(int *)(e->ctx + FF_OFF_FRAMESZ) != frame_samples
        || (e->pkt = g_ff.pkt_alloc()) == NULL
        || (e->frm = g_ff.frm_alloc()) == NULL) {
        wp_ffmpeg_enc_destroy(e);
        return NULL;
    }
    *(int *)(e->frm + FF_OFF_FRM_NB) = frame_samples;
    *(int *)(e->frm + FF_OFF_FRM_FMT) = FF_FMT_S16;
    g_ff.ch_default(e->frm + FF_OFF_FRM_CH, 1);
    if (g_ff.frm_get_buf(e->frm, 0) < 0 || !enc_create_swr(e, rate)) {
        wp_ffmpeg_enc_destroy(e);
        return NULL;
    }
    return e;
}

wp_ffmpeg_enc_t *wp_ffmpeg_enc_create_pcm(int pcm_rate) {
    if (!ff_acquire()) return NULL;
    wp_ffmpeg_enc_t *e = (wp_ffmpeg_enc_t *)calloc(1, sizeof(*e));
    if (!e) { ff_release(); return NULL; }
    e->queue = (int16_t *)calloc(FF_ENC_QUEUE_CAP, sizeof(int16_t));
    if (!e->queue || !enc_create_swr(e, pcm_rate)) {
        wp_ffmpeg_enc_destroy(e);
        return NULL;
    }
    return e;
}

bool wp_ffmpeg_enc_push(wp_ffmpeg_enc_t *e, const float *pcm, int count) {
    if (!e || !e->swr || count < 0) return false;
    uint8_t *dst = (uint8_t *)(e->queue + e->queued);
    const uint8_t *src = (const uint8_t *)pcm;
    int conv = g_ff.swr_convert(e->swr, &dst, FF_ENC_QUEUE_CAP - e->queued, &src, count);
    if (conv < 0) return false;
    e->queued += conv;
    return true;
}

static void enc_dequeue(wp_ffmpeg_enc_t *e, int n) {
    e->queued -= n;
    if (e->queued > 0) {
        memmove(e->queue, e->queue + n, (size_t)e->queued * sizeof(int16_t));
    }
}

int wp_ffmpeg_enc_next(wp_ffmpeg_enc_t *e, uint8_t *output, int out_cap) {
    if (!e) return -1;
    if (!e->ctx) {
        int samples = out_cap / 2;
        if (samples > e->queued) samples = e->queued;
        if (samples > 0) {
            memcpy(output, e->queue, (size_t)samples * sizeof(int16_t));
            enc_dequeue(e, samples);
        }
        return samples * 2;
    }
    while (true) {
        int res = g_ff.recv_pkt(e->ctx, e->pkt);
        if (res == 0) {
            int sz = *(int *)(e->pkt + FF_OFF_PKT_SIZE);
            bool fits = (sz <= out_cap);
            if (fits) memcpy(output, *(const uint8_t **)(e->pkt + FF_OFF_PKT_DATA), (size_t)sz);
            g_ff.pkt_unref(e->pkt);
            return fits ? sz : -1;
        }
        if (res != FF_ERR_AGAIN) return -1;
        if (e->queued < e->frame_samples) return 0;
        if (g_ff.frm_writable(e->frm) < 0) return -1;
        memcpy(*(int16_t **)e->frm, e->queue, (size_t)e->frame_samples * sizeof(int16_t));
        enc_dequeue(e, e->frame_samples);
        if (g_ff.send_frm(e->ctx, e->frm) < 0) return -1;
    }
}

void wp_ffmpeg_enc_destroy(wp_ffmpeg_enc_t *e) {
    if (!e) return;
    if (e->swr && g_ff.swr_free) g_ff.swr_free(&e->swr);
    if (e->frm && g_ff.frm_free) g_ff.frm_free(&e->frm);
    if (e->pkt && g_ff.pkt_free) g_ff.pkt_free(&e->pkt);
    if (e->ctx && g_ff.free_ctx) g_ff.free_ctx(&e->ctx);
    free(e->queue);
    free(e);
    ff_release();
}
