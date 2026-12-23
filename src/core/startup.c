#include "core/startup.h"

static const wchar_t g_run_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t g_val_name[] = L"XPods";

static bool wcs_contains_ci(const wchar_t *haystack, const wchar_t *needle) {
    size_t nlen = wcslen(needle);
    if (nlen == 0) return true;
    size_t hlen = wcslen(haystack);
    if (nlen > hlen) return false;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        if (_wcsnicmp(haystack + i, needle, nlen) == 0) return true;
    }
    return false;
}

bool wp_startup_is_enabled(void) {
    wchar_t exe[MAX_PATH];
    DWORD exe_len = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (exe_len == 0 || exe_len >= MAX_PATH) return false;

    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, g_run_key, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t buf[1024];
    DWORD sz = sizeof(buf);
    DWORD type = 0;
    LSTATUS st = RegQueryValueExW(key, g_val_name, NULL, &type, (LPBYTE)buf, &sz);
    RegCloseKey(key);

    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        return false;
    }
    buf[WP_ARRAY_LEN(buf) - 1] = L'\0';
    return wcs_contains_ci(buf, exe);
}

bool wp_startup_set_enabled(bool enabled) {
    HKEY key = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, g_run_key, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS) {
        return false;
    }
    LSTATUS st;
    if (enabled) {
        wchar_t exe[MAX_PATH];
        DWORD exe_len = GetModuleFileNameW(NULL, exe, MAX_PATH);
        if (exe_len == 0 || exe_len >= MAX_PATH) {
            RegCloseKey(key);
            return false;
        }
        wchar_t cmd[MAX_PATH + 32];
        int n = swprintf(cmd, WP_ARRAY_LEN(cmd), L"\"%s\" --startup", exe);
        if (n <= 0) {
            RegCloseKey(key);
            return false;
        }
        DWORD bytes = (DWORD)((size_t)(n + 1) * sizeof(wchar_t));
        st = RegSetValueExW(key, g_val_name, 0, REG_SZ, (const BYTE *)cmd, bytes);
    } else {
        st = RegDeleteValueW(key, g_val_name);
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return st == ERROR_SUCCESS;
}
