#include "common/win32_sync.h"
#include "common/log.h"
#include "core/startup.h"
#include "ui/tray_app.h"
#include "ui/win32_surface.h"
#include <objbase.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>

static bool has_arg(const wchar_t *cmd, const wchar_t *flag) {
    return cmd && wcsstr(cmd, flag) != NULL;
}

static void resolve_app_log_dir(wchar_t out[MAX_PATH]) {
    wchar_t exe_dir[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        wchar_t *slash = wcsrchr(exe_dir, L'\\');
        if (slash) *slash = L'\0';
        wchar_t marker[MAX_PATH] = {0};
        if (swprintf(marker, WP_ARRAY_LEN(marker), L"%s\\portable.txt", exe_dir) > 0 &&
            GetFileAttributesW(marker) != INVALID_FILE_ATTRIBUTES) {
            swprintf(out, MAX_PATH, L"%s\\logs", exe_dir);
            return;
        }
    }
    wchar_t *local = NULL;
    if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &local)) && local) {
        swprintf(out, MAX_PATH, L"%s\\XPods\\logs", local);
        CoTaskMemFree(local);
    } else {
        wcscpy_s(out, MAX_PATH, L".\\logs");
    }
}

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE hprev, LPWSTR cmdline, int show) {
    (void)hprev;
    (void)show;

    if (has_arg(cmdline, L"--register-startup")) {
        return wp_startup_set_enabled(true) ? 0 : 1;
    }

    bool start_hidden = has_arg(cmdline, L"--startup");

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wp_tray_menu_allow_dark_mode();

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    (void)hr;

    HANDLE activate_ev = CreateEventW(NULL, FALSE, FALSE, L"Local\\XPods.Activate");
    HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\XPods");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (activate_ev) {
            SetEvent(activate_ev);
            CloseHandle(activate_ev);
        }
        if (mutex) CloseHandle(mutex);
        CoUninitialize();
        return 0;
    }

    wchar_t log_dir[MAX_PATH] = {0};
    resolve_app_log_dir(log_dir);
    wp_log_init(log_dir, L"app.log", false);
    WP_LOG_INFO("xpods", "XPods C99 starting (hidden=%d)", (int)start_hidden);

    wp_tray_app_t *app = wp_tray_app_create(hinst, start_hidden);
    int rc = app ? wp_tray_app_run(app, activate_ev) : 1;
    if (app) wp_tray_app_destroy(app);

    wp_log_shutdown();
    if (activate_ev) CloseHandle(activate_ev);
    if (mutex) CloseHandle(mutex);
    CoUninitialize();
    return rc;
}
