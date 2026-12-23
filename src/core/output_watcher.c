#define COBJMACROS
#include "core/output_watcher.h"
#include "core/conn_mgr.h"
#include "core/mac.h"
#include "common/log.h"
#include "xpods_native.h"
#include <mmdeviceapi.h>
#include <process.h>

#define COALESCE_DELAY_MS 250u

static const GUID WP_CLSID_MMDeviceEnumerator = {
    0xBCDE0395u, 0xE52Fu, 0x467Cu, { 0x8Eu, 0x3Du, 0xC4u, 0x57u, 0x92u, 0x91u, 0x69u, 0x2Eu }
};
static const GUID WP_IID_IMMDeviceEnumerator = {
    0xA95664D2u, 0x9614u, 0x4F35u, { 0xA7u, 0x46u, 0xDEu, 0x8Du, 0xB6u, 0x36u, 0x17u, 0xE6u }
};
static const GUID WP_IID_IMMNotificationClient = {
    0x7991EEC9u, 0x7E89u, 0x4D85u, { 0x83u, 0x90u, 0x6Cu, 0x70u, 0x3Cu, 0xECu, 0x60u, 0xC0u }
};

typedef struct wp_notif_client {
    IMMNotificationClient iface;
    LONG ref_count;
    wp_output_watcher_t *owner;
} wp_notif_client_t;

struct wp_output_watcher {
    wp_conn_mgr_t *conn;
    IMMDeviceEnumerator *enumerator;
    wp_notif_client_t *client;

    CRITICAL_SECTION lock;
    CONDITION_VARIABLE cv;
    HANDLE worker;
    bool pending;
    bool disposed;
};

static void follow_default_output(wp_output_watcher_t *w) {
    uint64_t attached = wp_conn_mgr_get_session_address(w->conn);
    wp_known_device_t *devs = NULL;
    size_t count = 0;
    if (!wp_conn_mgr_get_devices(w->conn, &devs, &count)) return;

    for (size_t i = 0; i < count; i++) {
        if (!devs[i].link_up) continue;
        int res = wpn_audio_is_default_output(devs[i].address);
        if (res <= 0) continue;
        if (devs[i].address == attached) {
            WP_LOG_INFO("follow", "default output is already the attached pair");
            free(devs);
            return;
        }
        char mac[13];
        wp_mac_format(devs[i].address, mac);
        WP_LOG_INFO("follow", "default output is %s: following", mac);
        wp_conn_mgr_follow_default_output(w->conn, devs[i].address);
        free(devs);
        return;
    }
    free(devs);
}

static unsigned __stdcall watcher_thread_proc(void *param) {
    wp_output_watcher_t *w = (wp_output_watcher_t *)param;
    while (true) {
        EnterCriticalSection(&w->lock);
        while (!w->pending && !w->disposed) {
            SleepConditionVariableCS(&w->cv, &w->lock, INFINITE);
        }
        if (w->disposed) {
            LeaveCriticalSection(&w->lock);
            break;
        }
        LeaveCriticalSection(&w->lock);

        Sleep(COALESCE_DELAY_MS);

        while (true) {
            EnterCriticalSection(&w->lock);
            bool run = w->pending && !w->disposed;
            w->pending = false;
            LeaveCriticalSection(&w->lock);
            if (!run) break;
            follow_default_output(w);
        }
    }
    return 0;
}

static void on_default_changed_owner(wp_output_watcher_t *w, EDataFlow flow, ERole role) {
    if (flow != eRender || (role != eConsole && role != eMultimedia)) return;
    EnterCriticalSection(&w->lock);
    if (!w->disposed) {
        w->pending = true;
        WakeConditionVariable(&w->cv);
    }
    LeaveCriticalSection(&w->lock);
}

static HRESULT STDMETHODCALLTYPE nc_QueryInterface(IMMNotificationClient *self, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &WP_IID_IMMNotificationClient)) {
        *ppv = self;
        self->lpVtbl->AddRef(self);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE nc_AddRef(IMMNotificationClient *self) {
    wp_notif_client_t *c = (wp_notif_client_t *)self;
    return (ULONG)InterlockedIncrement(&c->ref_count);
}

static ULONG STDMETHODCALLTYPE nc_Release(IMMNotificationClient *self) {
    wp_notif_client_t *c = (wp_notif_client_t *)self;
    ULONG ref = (ULONG)InterlockedDecrement(&c->ref_count);
    if (ref == 0) free(c);
    return ref;
}

static HRESULT STDMETHODCALLTYPE nc_OnDeviceStateChanged(IMMNotificationClient *self, LPCWSTR id, DWORD state) {
    (void)self; (void)id; (void)state;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nc_OnDeviceAdded(IMMNotificationClient *self, LPCWSTR id) {
    (void)self; (void)id;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nc_OnDeviceRemoved(IMMNotificationClient *self, LPCWSTR id) {
    (void)self; (void)id;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nc_OnDefaultDeviceChanged(IMMNotificationClient *self, EDataFlow flow,
                                                           ERole role, LPCWSTR id) {
    wp_notif_client_t *c = (wp_notif_client_t *)self;
    (void)id;
    if (c->owner) on_default_changed_owner(c->owner, flow, role);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE nc_OnPropertyValueChanged(IMMNotificationClient *self, LPCWSTR id,
                                                             const PROPERTYKEY key) {
    (void)self; (void)id; (void)key;
    return S_OK;
}

static IMMNotificationClientVtbl g_nc_vtbl = {
    nc_QueryInterface,
    nc_AddRef,
    nc_Release,
    nc_OnDeviceStateChanged,
    nc_OnDeviceAdded,
    nc_OnDeviceRemoved,
    nc_OnDefaultDeviceChanged,
    nc_OnPropertyValueChanged
};

wp_output_watcher_t *wp_output_watcher_create(wp_conn_mgr_t *conn) {
    wp_output_watcher_t *w = (wp_output_watcher_t *)calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->conn = conn;
    InitializeCriticalSection(&w->lock);
    InitializeConditionVariable(&w->cv);

    IMMDeviceEnumerator *en = NULL;
    HRESULT hr = CoCreateInstance(&WP_CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
                                  &WP_IID_IMMDeviceEnumerator, (void **)&en);
    if (FAILED(hr) || !en) {
        WP_LOG_WARN("follow", "default output not followed: MMDeviceEnumerator error 0x%08lX", (unsigned long)hr);
        return w;
    }

    wp_notif_client_t *client = (wp_notif_client_t *)calloc(1, sizeof(*client));
    if (!client) {
        IMMDeviceEnumerator_Release(en);
        return w;
    }
    client->iface.lpVtbl = &g_nc_vtbl;
    client->ref_count = 1;
    client->owner = w;

    hr = IMMDeviceEnumerator_RegisterEndpointNotificationCallback(en, &client->iface);
    if (FAILED(hr)) {
        WP_LOG_WARN("follow", "default output not followed: register error 0x%08lX", (unsigned long)hr);
        free(client);
        IMMDeviceEnumerator_Release(en);
        return w;
    }

    w->enumerator = en;
    w->client = client;
    uintptr_t th = _beginthreadex(NULL, 0, watcher_thread_proc, w, 0, NULL);
    if (th != 0) w->worker = (HANDLE)th;
    WP_LOG_INFO("follow", "following the default output");
    return w;
}

void wp_output_watcher_destroy(wp_output_watcher_t *w) {
    if (!w) return;
    EnterCriticalSection(&w->lock);
    w->disposed = true;
    WakeAllConditionVariable(&w->cv);
    LeaveCriticalSection(&w->lock);

    if (w->enumerator && w->client) {
        HRESULT hr = IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(w->enumerator, &w->client->iface);
        WP_LOG_INFO("follow", "stopped, unregister 0x%08lX", (unsigned long)hr);
        w->client->owner = NULL;
    }
    if (w->worker) {
        WaitForSingleObject(w->worker, INFINITE);
        CloseHandle(w->worker);
    }
    if (w->client) {
        w->client->iface.lpVtbl->Release(&w->client->iface);
    }
    if (w->enumerator) {
        IMMDeviceEnumerator_Release(w->enumerator);
    }
    DeleteCriticalSection(&w->lock);
    free(w);
}
