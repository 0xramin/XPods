#include "common/win32_sync.h"
#include "common/log.h"
#include "service/updater.h"
#include "service/session_launcher.h"
#include <winhttp.h>
#include <bcrypt.h>
#include <wintrust.h>
#include <softpub.h>
#include <sddl.h>
#include <aclapi.h>
#include <tlhelp32.h>
#include <process.h>
#include "yyjson.h"

#define WP_UPD_HOST_W           L"api.github.com"
#ifndef WP_UPD_PATH_W
#define WP_UPD_PATH_W           L"/repos/0xramin/XPods/releases/latest"
#endif
#define WP_UPD_ASSET_NAME       "XPods-Setup.exe"
#define WP_UPD_DOWNLOAD_PREFIX  "https://github.com/0xramin/XPods/releases/download/"
#define WP_UPD_NOTES_PREFIX     "https://github.com/0xramin/XPods/releases/"
#ifndef XPODS_SIGNER_THUMBPRINT
#define XPODS_SIGNER_THUMBPRINT ""
#endif
#define WP_UPD_STAGED_VAL_W     L"UpdateStaged"
#define WP_UPD_ATTEMPTS_VAL_W   L"UpdateAttempts"
#define WP_UPD_RELAUNCH_VAL_W   L"RelaunchSessions"
#define WP_UPD_MAX_ATTEMPTS     3
#define WP_UPD_CHECK_INTERVAL_MS (5u * 60u * 60u * 1000u)
#define WP_UPD_RETRY_DELAY_MS    (5u * 60u * 1000u)

static const wchar_t *g_upd_path_w = WP_UPD_PATH_W;

static bool updater_signing_configured(void) {
    return strlen(XPODS_SIGNER_THUMBPRINT) == 64;
}

typedef struct wp_ver {
    int major;
    int minor;
    int build;
} wp_ver_t;

struct wp_updater {
    wp_updater_changed_cb changed;
    void *ctx;

    SRWLOCK lock;
    HANDLE stop_event;
    HANDLE wake_event;
    HANDLE thread;

    char etag[128];
    bool has_available;
    wp_ver_t available;
    char asset_url[512];
    char digest[128];
    char notes_url[512];
    bool checked;
    char error[16];
    wp_update_status_t status;
    bool working;
    volatile LONG now_flag;
    DWORD next_wait_ms;

    volatile LONG active_waits;
    HANDLE waits_done_ev;
};

static bool parse_version(const char *s, wp_ver_t *out) {
    if (!s) return false;
    while (*s == 'v' || *s == 'V' || *s == ' ') s++;
    int maj = 0, min = 0, bld = 0;
    int n = sscanf_s(s, "%d.%d.%d", &maj, &min, &bld);
    if (n < 2 || maj < 0 || min < 0 || bld < 0) return false;
    out->major = maj;
    out->minor = min;
    out->build = (n >= 3) ? bld : 0;
    return true;
}

static int compare_version(wp_ver_t a, wp_ver_t b) {
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.build != b.build) return (a.build < b.build) ? -1 : 1;
    return 0;
}

static void format_version(wp_ver_t v, char *out, size_t cap) {
    snprintf(out, cap, "%d.%d.%d", v.major, v.minor, v.build);
}

static wp_ver_t current_ver(void) {
    wp_ver_t v = { 1, 0, 0 };
    parse_version(XPODS_VERSION, &v);
    return v;
}

const char *wp_updater_current_version(void) {
    return XPODS_VERSION;
}

static void get_data_dir(wchar_t out[MAX_PATH]) {
    wchar_t base[MAX_PATH];
    if (GetEnvironmentVariableW(L"ProgramData", base, MAX_PATH) == 0) {
        wcscpy_s(base, MAX_PATH, L"C:\\ProgramData");
    }
    swprintf(out, MAX_PATH, L"%s\\XPods", base);
}

static void get_updates_dir(wchar_t out[MAX_PATH]) {
    wchar_t data[MAX_PATH];
    get_data_dir(data);
    swprintf(out, MAX_PATH, L"%s\\updates", data);
}

static bool reg_read_dword(const wchar_t *name, DWORD *out) {
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    DWORD type = 0, val = 0, sz = sizeof(val);
    bool ok = (RegQueryValueExW(h, name, NULL, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS && type == REG_DWORD);
    RegCloseKey(h);
    if (ok && out) *out = val;
    return ok;
}

static void reg_write_dword(const wchar_t *name, DWORD val) {
    HKEY h = NULL;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL) != ERROR_SUCCESS) return;
    RegSetValueExW(h, name, 0, REG_DWORD, (const BYTE *)&val, sizeof(val));
    RegCloseKey(h);
}

static bool reg_read_str(const wchar_t *name, wchar_t *out, DWORD out_chars) {
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    DWORD type = 0, sz = out_chars * sizeof(wchar_t);
    LSTATUS st = RegQueryValueExW(h, name, NULL, &type, (LPBYTE)out, &sz);
    RegCloseKey(h);
    if (st != ERROR_SUCCESS || type != REG_SZ) return false;
    out[out_chars - 1] = L'\0';
    return true;
}

static void reg_write_str(const wchar_t *name, const wchar_t *val) {
    HKEY h = NULL;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL) != ERROR_SUCCESS) return;
    DWORD sz = (DWORD)((wcslen(val) + 1) * sizeof(wchar_t));
    RegSetValueExW(h, name, 0, REG_SZ, (const BYTE *)val, sz);
    RegCloseKey(h);
}

static void reg_delete_val(const wchar_t *name) {
    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W, 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) return;
    RegDeleteValueW(h, name);
    RegCloseKey(h);
}

bool wp_updater_get_auto(void) {
    if (!updater_signing_configured()) return false;
    DWORD v = 0;
    if (!reg_read_dword(L"AutoUpdate", &v)) return false;
    return v != 0;
}

void wp_updater_set_auto_reg(bool on) {
    reg_write_dword(L"AutoUpdate", on ? 1u : 0u);
}

static bool is_reparse_point(const wchar_t *path) {
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    return (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

static bool sha256_handle(HANDLE file, char out_hex[65]) {
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    bool ok = false;
    uint8_t digest[32];
    uint8_t buf[65536];

    LARGE_INTEGER zero = {0};
    if (!SetFilePointerEx(file, zero, NULL, FILE_BEGIN)) return false;

    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) goto done;
    if (BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0) != 0) goto done;

    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, buf, sizeof(buf), &read, NULL)) goto done;
        if (read == 0) break;
        if (BCryptHashData(hash, buf, read, 0) != 0) goto done;
    }

    if (BCryptFinishHash(hash, digest, sizeof(digest), 0) != 0) goto done;
    for (int i = 0; i < 32; i++) {
        snprintf(out_hex + i * 2, 3, "%02X", digest[i]);
    }
    out_hex[64] = '\0';
    ok = true;

done:
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

static bool verify_authenticode_handle(HANDLE hFile, const wchar_t *path) {
    if (!updater_signing_configured()) return false;
    if (!hFile || hFile == INVALID_HANDLE_VALUE || !path || !path[0]) return false;

    WINTRUST_FILE_INFO fi;
    ZeroMemory(&fi, sizeof(fi));
    fi.cbStruct = sizeof(fi);
    fi.pcwszFilePath = path;
    fi.hFile = hFile;

    WINTRUST_DATA wtd;
    ZeroMemory(&wtd, sizeof(wtd));
    wtd.cbStruct = sizeof(wtd);
    wtd.dwUIChoice = WTD_UI_NONE;
    wtd.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    wtd.dwUnionChoice = WTD_CHOICE_FILE;
    wtd.pFile = &fi;
    wtd.dwStateAction = WTD_STATEACTION_VERIFY;
    wtd.dwProvFlags = WTD_SAFER_FLAG;

    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    LONG status = WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &action, &wtd);
    wtd.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &action, &wtd);
    if (status != ERROR_SUCCESS) {
        WP_LOG_WARN("update", "Authenticode verification failed: 0x%08lX", (unsigned long)status);
        return false;
    }

    DWORD enc = 0, content = 0, fmt = 0;
    HCERTSTORE store = NULL;
    HCRYPTMSG msg = NULL;
    PCMSG_SIGNER_INFO si = NULL;
    PCCERT_CONTEXT cert = NULL;
    bool ok = false;

    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, path,
                          CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                          CERT_QUERY_FORMAT_FLAG_BINARY,
                          0, &enc, &content, &fmt, &store, &msg, NULL)) {
        goto done;
    }
    DWORD si_sz = 0;
    if (!CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, NULL, &si_sz) || si_sz == 0) {
        goto done;
    }
    si = (PCMSG_SIGNER_INFO)malloc(si_sz);
    if (!si || !CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, si, &si_sz)) {
        goto done;
    }
    CERT_INFO ci;
    ZeroMemory(&ci, sizeof(ci));
    ci.Issuer = si->Issuer;
    ci.SerialNumber = si->SerialNumber;
    cert = CertFindCertificateInStore(store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                      0, CERT_FIND_SUBJECT_CERT, &ci, NULL);
    if (!cert) goto done;

    BCRYPT_ALG_HANDLE alg = NULL;
    uint8_t digest[32];
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0) {
        if (BCryptHash(alg, NULL, 0, cert->pbCertEncoded, cert->cbCertEncoded,
                       digest, sizeof(digest)) == 0) {
            char hex[65];
            for (int i = 0; i < 32; i++) {
                snprintf(hex + i * 2, 3, "%02X", digest[i]);
            }
            hex[64] = '\0';
            ok = (_stricmp(hex, XPODS_SIGNER_THUMBPRINT) == 0);
            if (!ok) {
                WP_LOG_WARN("update", "signer certificate thumbprint mismatch");
            }
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }

done:
    if (cert) CertFreeCertificateContext(cert);
    free(si);
    if (msg) CryptMsgClose(msg);
    if (store) CertCloseStore(store, 0);
    return ok;
}

static bool get_staged(wp_ver_t *out_ver, wchar_t out_file[MAX_PATH], char out_sha[65]) {
    wchar_t raw[MAX_PATH + 160];
    if (!reg_read_str(WP_UPD_STAGED_VAL_W, raw, (DWORD)WP_ARRAY_LEN(raw))) return false;

    wchar_t *p1 = wcschr(raw, L'|');
    if (!p1) return false;
    *p1++ = L'\0';
    wchar_t *p2 = wcschr(p1, L'|');
    if (!p2) return false;
    *p2++ = L'\0';

    char ver_u8[64];
    wp_wide_to_utf8(raw, ver_u8, (int)sizeof(ver_u8));
    if (!parse_version(ver_u8, out_ver)) return false;

    DWORD attr = GetFileAttributesW(p1);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) return false;

    if (out_file) wcsncpy_s(out_file, MAX_PATH, p1, _TRUNCATE);
    if (out_sha) wp_wide_to_utf8(p2, out_sha, 65);
    return true;
}

static int attempts_for(wp_ver_t ver) {
    wchar_t raw[128];
    if (!reg_read_str(WP_UPD_ATTEMPTS_VAL_W, raw, (DWORD)WP_ARRAY_LEN(raw))) return 0;
    wchar_t *sep = wcschr(raw, L'|');
    if (!sep) return 0;
    *sep++ = L'\0';
    char ver_u8[64], target[64];
    wp_wide_to_utf8(raw, ver_u8, (int)sizeof(ver_u8));
    format_version(ver, target, sizeof(target));
    if (strcmp(ver_u8, target) != 0) return 0;
    return _wtoi(sep);
}

static bool folder_is_own(void) {
    wchar_t data[MAX_PATH], upd[MAX_PATH];
    get_data_dir(data);
    get_updates_dir(upd);
    if (is_reparse_point(data)) {
        WP_LOG_WARN("update", "ProgramData\\XPods is a link: update files not touched");
        return false;
    }
    if (is_reparse_point(upd)) {
        WP_LOG_WARN("update", "ProgramData\\XPods\\updates is a link: update files not touched");
        return false;
    }
    return true;
}

static void remove_leftovers(void) {
    if (!folder_is_own()) return;

    wp_ver_t sv;
    wchar_t keep[MAX_PATH] = {0};
    char sha[65];
    bool has_keep = get_staged(&sv, keep, sha);

    wchar_t upd[MAX_PATH], pattern[MAX_PATH];
    get_updates_dir(upd);
    swprintf(pattern, MAX_PATH, L"%s\\*.exe", upd);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        wchar_t full[MAX_PATH];
        swprintf(full, MAX_PATH, L"%s\\%s", upd, fd.cFileName);
        if (has_keep && wp_weq_ci(full, keep)) continue;
        if (DeleteFileW(full)) {
            char name_u8[MAX_PATH];
            wp_wide_to_utf8(fd.cFileName, name_u8, (int)sizeof(name_u8));
            WP_LOG_INFO("update", "removed %s", name_u8);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void clear_staged(void) {
    reg_delete_val(WP_UPD_STAGED_VAL_W);
    reg_delete_val(WP_UPD_ATTEMPTS_VAL_W);
    remove_leftovers();
}

void wp_updater_protect_data_folder(void) {
    wchar_t data[MAX_PATH];
    get_data_dir(data);
    wp_create_dirs_w(data);
    if (is_reparse_point(data)) {
        WP_LOG_WARN("update", "ProgramData\\XPods is a link: not protected");
        return;
    }
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)",
            SDDL_REVISION_1, &sd, NULL)) {
        WP_LOG_WARN("update", "SDDL conversion failed: %lu", GetLastError());
        return;
    }
    PACL dacl = NULL;
    BOOL present = FALSE, defaulted = FALSE;
    if (GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) && present) {
        DWORD err = SetNamedSecurityInfoW(data, SE_FILE_OBJECT,
                                          DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                          NULL, NULL, dacl, NULL);
        if (err != ERROR_SUCCESS) {
            WP_LOG_WARN("update", "ProgramData\\XPods not protected: error %lu", err);
        }
    }
    LocalFree(sd);
}

static bool prepare_updates_folder(void) {
    wchar_t data[MAX_PATH], upd[MAX_PATH];
    get_data_dir(data);
    get_updates_dir(upd);
    wp_create_dirs_w(data);
    if (is_reparse_point(data)) return false;

    if (GetFileAttributesW(upd) != INVALID_FILE_ATTRIBUTES && is_reparse_point(upd)) {
        WP_LOG_WARN("update", "updates folder was a link; removed");
        RemoveDirectoryW(upd);
    }

    wp_create_dirs_w(upd);
    PSECURITY_DESCRIPTOR sd = NULL;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &sd, NULL)) {
        PACL dacl = NULL;
        BOOL present = FALSE, defaulted = FALSE;
        if (GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) && present) {
            SetNamedSecurityInfoW(upd, SE_FILE_OBJECT,
                                  DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                  NULL, NULL, dacl, NULL);
        }
        LocalFree(sd);
    }
    return true;
}

static void record_app_sessions(void) {
    uint32_t sessions[32];
    size_t count = 0;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe;
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (_wcsicmp(pe.szExeFile, L"XPods.exe") == 0) {
                    DWORD sid = 0;
                    if (ProcessIdToSessionId(pe.th32ProcessID, &sid)) {
                        bool exists = false;
                        for (size_t i = 0; i < count; i++) {
                            if (sessions[i] == sid) { exists = true; break; }
                        }
                        if (!exists && count < WP_ARRAY_LEN(sessions)) {
                            sessions[count++] = sid;
                        }
                    }
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    wchar_t list[256] = {0};
    size_t pos = 0;
    for (size_t i = 0; i < count && pos + 16 < WP_ARRAY_LEN(list); i++) {
        pos += (size_t)swprintf(list + pos, WP_ARRAY_LEN(list) - pos, L"%s%u", i ? L"," : L"", sessions[i]);
    }
    reg_write_str(WP_UPD_RELAUNCH_VAL_W, list);
}

static void wait_for_apps_to_close(void) {
    for (int i = 0; i < 100; i++) {
        bool found = false;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe;
            pe.dwSize = sizeof(pe);
            if (Process32FirstW(snap, &pe)) {
                do {
                    if (_wcsicmp(pe.szExeFile, L"XPods.exe") == 0) {
                        found = true;
                        break;
                    }
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
        }
        if (!found) return;
        Sleep(100);
    }
    WP_LOG_WARN("update", "the app did not close within 10 s; Setup closes it");
}

void wp_updater_relaunch_app(void) {
    wchar_t sessions[256] = {0};
    reg_read_str(WP_UPD_RELAUNCH_VAL_W, sessions, (DWORD)WP_ARRAY_LEN(sessions));
    reg_delete_val(WP_UPD_RELAUNCH_VAL_W);

    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash) *(slash + 1) = L'\0';
    wcscat_s(exe, MAX_PATH, L"XPods.exe");

    wchar_t *ctx = NULL;
    for (wchar_t *tok = wcstok_s(sessions, L",", &ctx); tok; tok = wcstok_s(NULL, L",", &ctx)) {
        uint32_t sid = (uint32_t)wcstoul(tok, NULL, 10);
        wp_session_launcher_start(sid, exe);
    }
}

typedef struct setup_wait_ctx {
    HANDLE proc;
    HANDLE stop_event;
    wp_updater_t *owner;
    wp_ver_t ver;
    wp_updater_failed_cb failed;
    void *ctx;
} setup_wait_ctx_t;

static void updater_wait_leave(wp_updater_t *u) {
    if (!u) return;
    if (InterlockedDecrement(&u->active_waits) == 0 && u->waits_done_ev) {
        SetEvent(u->waits_done_ev);
    }
}

static unsigned __stdcall setup_wait_thread(void *arg) {
    setup_wait_ctx_t *sc = (setup_wait_ctx_t *)arg;
    wp_updater_t *owner = sc->owner;
    DWORD wr = WAIT_OBJECT_0;
    if (sc->stop_event) {
        HANDLE waits[2] = { sc->stop_event, sc->proc };
        wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
    } else {
        WaitForSingleObject(sc->proc, INFINITE);
        wr = WAIT_OBJECT_0 + 1;
    }
    if (wr != WAIT_OBJECT_0 || !sc->stop_event) {
        DWORD code = 0;
        GetExitCodeProcess(sc->proc, &code);
        char vstr[32];
        format_version(sc->ver, vstr, sizeof(vstr));
        WP_LOG_WARN("update", "Setup %s ended (exit code %lu) without replacing this service", vstr, code);
        if (sc->failed) sc->failed(sc->ctx);
    }
    CloseHandle(sc->proc);
    free(sc);
    updater_wait_leave(owner);
    return 0;
}

static bool launch_staged(wp_updater_t *owner, wp_ver_t ver, const wchar_t *file, const char *expected_sha,
                          bool app_running, wp_updater_failed_cb failed, void *ctx) {
    if (!updater_signing_configured()) {
        WP_LOG_WARN("update", "refusing to run unsigned installer as SYSTEM");
        return false;
    }

    HANDLE hold = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hold == INVALID_HANDLE_VALUE) {
        WP_LOG_ERROR("update", "Setup file cannot be opened: %lu", GetLastError());
        return false;
    }

    char actual[65];
    if (!sha256_handle(hold, actual) || _stricmp(actual, expected_sha) != 0) {
        char vstr[32];
        format_version(ver, vstr, sizeof(vstr));
        WP_LOG_WARN("update", "staged %s changed on disk; removed", vstr);
        CloseHandle(hold);
        clear_staged();
        return false;
    }

    if (!verify_authenticode_handle(hold, file)) {
        char vstr[32];
        format_version(ver, vstr, sizeof(vstr));
        WP_LOG_WARN("update", "staged %s failed Authenticode signature check; removed", vstr);
        CloseHandle(hold);
        clear_staged();
        return false;
    }

    if (app_running) {
        wait_for_apps_to_close();
    }

    char vstr[32];
    format_version(ver, vstr, sizeof(vstr));
    int attempts = attempts_for(ver) + 1;
    wchar_t att_w[64];
    swprintf(att_w, WP_ARRAY_LEN(att_w), L"%S|%d", vstr, attempts);
    reg_write_str(WP_UPD_ATTEMPTS_VAL_W, att_w);

    wchar_t log_path[MAX_PATH];
    wcsncpy_s(log_path, MAX_PATH, file, _TRUNCATE);
    wchar_t *slash = wcsrchr(log_path, L'\\');
    if (slash) *(slash + 1) = L'\0';
    swprintf(log_path + wcslen(log_path), MAX_PATH - wcslen(log_path), L"setup-%S.log", vstr);

    wchar_t cmd[MAX_PATH * 2 + 128];
    swprintf(cmd, WP_ARRAY_LEN(cmd),
             L"\"%s\" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /FROMSERVICE=1 \"/LOG=%s\"",
             file, log_path);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    BOOL ok = CreateProcessW(file, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(hold);
    if (!ok) {
        WP_LOG_ERROR("update", "Setup %s could not start: Win32 error %lu", vstr, GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    WP_LOG_INFO("update", "Setup %s started (attempt %d)", vstr, attempts);

    setup_wait_ctx_t *sc = (setup_wait_ctx_t *)calloc(1, sizeof(*sc));
    if (sc) {
        sc->proc = pi.hProcess;
        sc->stop_event = owner ? owner->stop_event : NULL;
        sc->owner = owner;
        sc->ver = ver;
        sc->failed = failed;
        sc->ctx = ctx;
        if (owner && InterlockedIncrement(&owner->active_waits) == 1 && owner->waits_done_ev) {
            ResetEvent(owner->waits_done_ev);
        }
        HANDLE t = (HANDLE)_beginthreadex(NULL, 0, setup_wait_thread, sc, 0, NULL);
        if (t) CloseHandle(t);
        else { CloseHandle(pi.hProcess); free(sc); updater_wait_leave(owner); }
    } else {
        CloseHandle(pi.hProcess);
    }
    return true;
}

static unsigned __stdcall cleanup_after_setup_thread(void *arg) {
    (void)arg;
    remove_leftovers();
    return 0;
}

bool wp_updater_install_staged_at_start(wp_updater_failed_cb failed, void *ctx) {
    wp_ver_t ver;
    wchar_t file[MAX_PATH];
    char sha[65];
    if (!get_staged(&ver, file, sha)) return false;

    if (compare_version(ver, current_ver()) <= 0) {
        char vstr[32];
        format_version(ver, vstr, sizeof(vstr));
        WP_LOG_INFO("update", "%s is installed; removing the staged copy", vstr);
        clear_staged();
        HANDLE t = (HANDLE)_beginthreadex(NULL, 0, cleanup_after_setup_thread, NULL, 0, NULL);
        if (t) CloseHandle(t);
        return false;
    }

    if (attempts_for(ver) >= WP_UPD_MAX_ATTEMPTS) {
        char vstr[32];
        format_version(ver, vstr, sizeof(vstr));
        WP_LOG_WARN("update", "%s failed to install %d times; waiting for newer release", vstr, WP_UPD_MAX_ATTEMPTS);
        return false;
    }

    record_app_sessions();
    return launch_staged(NULL, ver, file, sha, false, failed, ctx);
}

static void notify_changed(wp_updater_t *u) {
    if (u->changed) u->changed(u->ctx);
}

static void set_status(wp_updater_t *u, wp_update_status_t st) {
    AcquireSRWLockExclusive(&u->lock);
    u->status = st;
    ReleaseSRWLockExclusive(&u->lock);
    notify_changed(u);
}

static void set_error(wp_updater_t *u, const char *err) {
    AcquireSRWLockExclusive(&u->lock);
    strncpy_s(u->error, sizeof(u->error), err ? err : "", _TRUNCATE);
    ReleaseSRWLockExclusive(&u->lock);
    notify_changed(u);
}

static void setup_failed_cb(void *ctx) {
    wp_updater_t *u = (wp_updater_t *)ctx;
    WP_LOG_WARN("update", "the update was not installed");
    wp_ver_t sv;
    char sha[65];
    bool ready = get_staged(&sv, NULL, sha) && compare_version(sv, current_ver()) > 0;
    AcquireSRWLockExclusive(&u->lock);
    u->status = ready ? WP_UPD_READY : WP_UPD_IDLE;
    strncpy_s(u->error, sizeof(u->error), "D3", _TRUNCATE);
    ReleaseSRWLockExclusive(&u->lock);
    notify_changed(u);
    wp_updater_relaunch_app();
}

static bool http_get_buffer(const wchar_t *host, const wchar_t *path, const char *if_none_match,
                            DWORD *out_status, char **out_body, size_t *out_len, char out_etag[128]) {
    *out_status = 0;
    *out_body = NULL;
    *out_len = 0;
    if (out_etag) out_etag[0] = '\0';

    wchar_t ua[64];
    swprintf(ua, WP_ARRAY_LEN(ua), L"XPods/%S", XPODS_VERSION);

    HINTERNET hSession = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    WinHttpSetTimeouts(hSession, 15000, 15000, 30000, 30000);

    HINTERNET hConnect = WinHttpConnect(hSession, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) { WinHttpCloseHandle(hSession); return false; }

    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hReq) { WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return false; }

    WinHttpAddRequestHeaders(hReq, L"Accept: application/vnd.github+json\r\n", (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
    if (if_none_match && if_none_match[0]) {
        wchar_t hdr[192];
        swprintf(hdr, WP_ARRAY_LEN(hdr), L"If-None-Match: %S\r\n", if_none_match);
        WinHttpAddRequestHeaders(hReq, hdr, (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD);
    }

    bool ok = false;
    if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, 0) ||
        !WinHttpReceiveResponse(hReq, NULL)) {
        goto done;
    }

    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &sz, NULL);
    *out_status = status;

    if (out_etag) {
        wchar_t etag_w[128] = {0};
        DWORD esz = sizeof(etag_w);
        if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_ETAG, NULL, etag_w, &esz, NULL)) {
            wp_wide_to_utf8(etag_w, out_etag, 128);
        }
    }

    if (status == 200) {
        size_t cap = 65536, len = 0;
        char *buf = (char *)malloc(cap);
        if (!buf) goto done;
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) break;
            if (len + avail + 1 > cap) {
                size_t ncap = (len + avail + 1) * 2;
                if (ncap > 8u * 1024u * 1024u) { free(buf); goto done; }
                char *nb = (char *)realloc(buf, ncap);
                if (!nb) { free(buf); goto done; }
                buf = nb; cap = ncap;
            }
            DWORD read = 0;
            if (!WinHttpReadData(hReq, buf + len, avail, &read) || read == 0) break;
            len += read;
        }
        buf[len] = '\0';
        *out_body = buf;
        *out_len = len;
    }
    ok = true;

done:
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return ok;
}

static bool http_download_file(const char *url_u8, const wchar_t *dest) {
    wchar_t url_w[512];
    wp_utf8_to_wide(url_u8, url_w, (int)WP_ARRAY_LEN(url_w));

    URL_COMPONENTS uc;
    ZeroMemory(&uc, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {0}, path[512] = {0};
    uc.lpszHostName = host; uc.dwHostNameLength = (DWORD)WP_ARRAY_LEN(host);
    uc.lpszUrlPath = path; uc.dwUrlPathLength = (DWORD)WP_ARRAY_LEN(path);
    if (!WinHttpCrackUrl(url_w, 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) return false;

    wchar_t ua[64];
    swprintf(ua, WP_ARRAY_LEN(ua), L"XPods/%S", XPODS_VERSION);
    HINTERNET hSession = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    WinHttpSetTimeouts(hSession, 15000, 15000, 30000, 600000);

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) { WinHttpCloseHandle(hSession); return false; }

    HINTERNET hReq = WinHttpOpenRequest(hConnect, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hReq) { WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return false; }

    bool ok = false;
    HANDLE f = INVALID_HANDLE_VALUE;
    if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, 0) ||
        !WinHttpReceiveResponse(hReq, NULL)) {
        goto done;
    }

    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &sz, NULL);
    if (status != 200) goto done;

    f = CreateFileW(dest, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) goto done;

    uint8_t buf[65536];
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(hReq, buf, sizeof(buf), &read)) goto done;
        if (read == 0) break;
        DWORD written = 0;
        if (!WriteFile(f, buf, read, &written, NULL) || written != read) goto done;
    }
    ok = true;

done:
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (!ok) DeleteFileW(dest);
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return ok;
}

static bool do_check(wp_updater_t *u) {
    if (!g_upd_path_w || g_upd_path_w[0] == L'\0') {
        AcquireSRWLockExclusive(&u->lock);
        u->checked = true;
        u->has_available = false;
        u->error[0] = '\0';
        ReleaseSRWLockExclusive(&u->lock);
        return true;
    }

    char etag[128];
    AcquireSRWLockShared(&u->lock);
    strncpy_s(etag, sizeof(etag), u->etag, _TRUNCATE);
    ReleaseSRWLockShared(&u->lock);

    DWORD status = 0;
    char *body = NULL;
    size_t body_len = 0;
    char new_etag[128] = {0};
    if (!http_get_buffer(WP_UPD_HOST_W, g_upd_path_w, etag, &status, &body, &body_len, new_etag)) {
        return false;
    }
    if (status == 304 || status == 404) {
        AcquireSRWLockExclusive(&u->lock);
        u->checked = true;
        ReleaseSRWLockExclusive(&u->lock);
        free(body);
        return true;
    }
    if (status != 200 || !body) {
        free(body);
        return false;
    }

    yyjson_doc *doc = yyjson_read(body, body_len, 0);
    free(body);
    if (!doc) return false;

    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *tag_v = yyjson_obj_get(root, "tag_name");
    const char *tag = yyjson_is_str(tag_v) ? yyjson_get_str(tag_v) : "";
    wp_ver_t latest;
    if (!parse_version(tag, &latest)) {
        WP_LOG_WARN("update", "check: tag \"%s\" is not a version", tag);
        yyjson_doc_free(doc);
        return true;
    }

    wp_ver_t sv;
    char ssha[65];
    if (get_staged(&sv, NULL, ssha) && compare_version(sv, latest) > 0) {
        char svs[32], ls[32];
        format_version(sv, svs, sizeof(svs));
        format_version(latest, ls, sizeof(ls));
        WP_LOG_INFO("update", "staged %s is newer than latest %s; removed", svs, ls);
        clear_staged();
    }

    const char *asset_url = NULL;
    const char *digest = NULL;
    yyjson_val *assets = yyjson_obj_get(root, "assets");
    if (yyjson_is_arr(assets)) {
        size_t idx, max;
        yyjson_val *item;
        yyjson_arr_foreach(assets, idx, max, item) {
            yyjson_val *nm = yyjson_obj_get(item, "name");
            if (yyjson_is_str(nm) && strcmp(yyjson_get_str(nm), WP_UPD_ASSET_NAME) == 0) {
                yyjson_val *dl = yyjson_obj_get(item, "browser_download_url");
                yyjson_val *dg = yyjson_obj_get(item, "digest");
                if (yyjson_is_str(dl)) asset_url = yyjson_get_str(dl);
                if (yyjson_is_str(dg)) digest = yyjson_get_str(dg);
            }
        }
    }

    yyjson_val *html = yyjson_obj_get(root, "html_url");
    const char *notes = yyjson_is_str(html) ? yyjson_get_str(html) : "";
    if (_strnicmp(notes, WP_UPD_NOTES_PREFIX, strlen(WP_UPD_NOTES_PREFIX)) != 0) {
        notes = "";
    }

    bool is_newer = (compare_version(latest, current_ver()) > 0) && (asset_url != NULL || notes[0] != '\0');
    AcquireSRWLockExclusive(&u->lock);
    u->checked = true;
    if (new_etag[0]) strncpy_s(u->etag, sizeof(u->etag), new_etag, _TRUNCATE);
    u->has_available = is_newer;
    if (is_newer) u->available = latest;
    strncpy_s(u->asset_url, sizeof(u->asset_url), asset_url ? asset_url : "", _TRUNCATE);
    strncpy_s(u->digest, sizeof(u->digest), digest ? digest : "", _TRUNCATE);
    strncpy_s(u->notes_url, sizeof(u->notes_url), notes, _TRUNCATE);
    if (!is_newer) u->error[0] = '\0';
    ReleaseSRWLockExclusive(&u->lock);

    char ls[32];
    format_version(latest, ls, sizeof(ls));
    WP_LOG_INFO("update", "check: latest %s, installed %s, asset %s", ls, XPODS_VERSION, asset_url ? "found" : "missing");
    yyjson_doc_free(doc);
    return true;
}

static bool do_download(wp_updater_t *u, wp_ver_t ver, wchar_t out_file[MAX_PATH], char out_sha[65]) {
    if (!updater_signing_configured()) {
        WP_LOG_WARN("update", "download refused: release signing thumbprint is not configured");
        set_error(u, "S1");
        return false;
    }

    char url[512], digest[128];
    AcquireSRWLockShared(&u->lock);
    strncpy_s(url, sizeof(url), u->asset_url, _TRUNCATE);
    strncpy_s(digest, sizeof(digest), u->digest, _TRUNCATE);
    ReleaseSRWLockShared(&u->lock);

    if (_strnicmp(url, WP_UPD_DOWNLOAD_PREFIX, strlen(WP_UPD_DOWNLOAD_PREFIX)) != 0 ||
        _strnicmp(digest, "sha256:", 7) != 0) {
        WP_LOG_WARN("update", "download refused: untrusted URL or missing sha256 digest");
        set_error(u, "D2");
        return false;
    }
    const char *expected = digest + 7;
    if (strlen(expected) != 64) {
        set_error(u, "D2");
        return false;
    }

    if (!prepare_updates_folder()) {
        set_error(u, "D1");
        return false;
    }

    char vstr[32];
    format_version(ver, vstr, sizeof(vstr));
    wchar_t upd[MAX_PATH];
    get_updates_dir(upd);
    swprintf(out_file, MAX_PATH, L"%s\\XPods-Setup-%S.exe", upd, vstr);

    if (!http_download_file(url, out_file)) {
        set_error(u, "D1");
        return false;
    }

    HANDLE vf = CreateFileW(out_file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (vf == INVALID_HANDLE_VALUE) {
        DeleteFileW(out_file);
        set_error(u, "D1");
        return false;
    }
    if (!sha256_handle(vf, out_sha) || _stricmp(out_sha, expected) != 0) {
        CloseHandle(vf);
        WP_LOG_WARN("update", "download of %s does not match its digest", vstr);
        DeleteFileW(out_file);
        set_error(u, "D2");
        return false;
    }
    if (!verify_authenticode_handle(vf, out_file)) {
        CloseHandle(vf);
        WP_LOG_WARN("update", "download of %s failed Authenticode signature verification", vstr);
        DeleteFileW(out_file);
        set_error(u, "S1");
        return false;
    }
    CloseHandle(vf);

    wchar_t staged_w[MAX_PATH + 128];
    swprintf(staged_w, WP_ARRAY_LEN(staged_w), L"%S|%s|%S", vstr, out_file, out_sha);
    reg_write_str(WP_UPD_STAGED_VAL_W, staged_w);
    WP_LOG_INFO("update", "downloaded %s, digest and signature verified", vstr);
    set_error(u, "");
    return true;
}

static void run_once(wp_updater_t *u) {
    AcquireSRWLockExclusive(&u->lock);
    if (u->working) {
        ReleaseSRWLockExclusive(&u->lock);
        return;
    }
    u->working = true;
    ReleaseSRWLockExclusive(&u->lock);

    remove_leftovers();
    set_status(u, WP_UPD_CHECKING);

    bool check_ok = do_check(u);
    bool now = (InterlockedCompareExchange(&u->now_flag, 0, 0) != 0);

    if (!check_ok && now) {
        wp_ver_t off;
        char off_sha[65];
        if (get_staged(&off, NULL, off_sha) && compare_version(off, current_ver()) > 0) {
            AcquireSRWLockExclusive(&u->lock);
            u->has_available = true;
            u->available = off;
            ReleaseSRWLockExclusive(&u->lock);
            check_ok = true;
        }
    }

    if (!check_ok) {
        u->next_wait_ms = WP_UPD_RETRY_DELAY_MS;
        goto finish;
    }
    u->next_wait_ms = WP_UPD_CHECK_INTERVAL_MS;

    bool has_avail = false;
    wp_ver_t avail = {0};
    AcquireSRWLockShared(&u->lock);
    has_avail = u->has_available;
    avail = u->available;
    ReleaseSRWLockShared(&u->lock);

    if (!has_avail || !updater_signing_configured() || (!now && !wp_updater_get_auto())) {
        goto finish;
    }

    wp_ver_t sv;
    wchar_t sfile[MAX_PATH];
    char ssha[65];
    bool have_staged = get_staged(&sv, sfile, ssha) && compare_version(sv, avail) == 0;
    if (!have_staged) {
        set_status(u, WP_UPD_DOWNLOADING);
        if (!do_download(u, avail, sfile, ssha)) {
            u->next_wait_ms = WP_UPD_RETRY_DELAY_MS;
            goto finish;
        }
    }

    if (!now) {
        char vstr[32];
        format_version(avail, vstr, sizeof(vstr));
        WP_LOG_INFO("update", "%s ready; installs the next time XPods starts", vstr);
        goto finish;
    }

    record_app_sessions();
    set_status(u, WP_UPD_INSTALLING);
    if (!launch_staged(u, avail, sfile, ssha, true, setup_failed_cb, u)) {
        setup_failed_cb(u);
    }

finish:
    {
        wp_ver_t cur_sv;
        char cur_sha[65];
        bool ready = get_staged(&cur_sv, NULL, cur_sha) && compare_version(cur_sv, current_ver()) > 0;
        AcquireSRWLockExclusive(&u->lock);
        u->working = false;
        InterlockedExchange(&u->now_flag, 0);
        if (u->status != WP_UPD_INSTALLING) {
            u->status = ready ? WP_UPD_READY : WP_UPD_IDLE;
        }
        ReleaseSRWLockExclusive(&u->lock);
        notify_changed(u);
    }
}

static unsigned __stdcall updater_thread(void *arg) {
    wp_updater_t *u = (wp_updater_t *)arg;
    HANDLE waits[2] = { u->stop_event, u->wake_event };
    for (;;) {
        run_once(u);
        DWORD rc = WaitForMultipleObjects(2, waits, FALSE, u->next_wait_ms);
        if (rc == WAIT_OBJECT_0) break;
    }
    return 0;
}

wp_updater_t *wp_updater_create(wp_updater_changed_cb changed, void *ctx) {
    wp_updater_t *u = (wp_updater_t *)calloc(1, sizeof(*u));
    if (!u) return NULL;
    u->changed = changed;
    u->ctx = ctx;
    InitializeSRWLock(&u->lock);
    u->stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    u->wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    u->waits_done_ev = CreateEventW(NULL, TRUE, TRUE, NULL);
    u->next_wait_ms = WP_UPD_CHECK_INTERVAL_MS;

    wp_ver_t sv;
    char ssha[65];
    if (get_staged(&sv, NULL, ssha) && compare_version(sv, current_ver()) > 0) {
        u->has_available = true;
        u->available = sv;
        u->status = WP_UPD_READY;
        if (attempts_for(sv) >= WP_UPD_MAX_ATTEMPTS) {
            strcpy_s(u->error, sizeof(u->error), "D3");
        }
    }

    u->thread = (HANDLE)_beginthreadex(NULL, 0, updater_thread, u, 0, NULL);
    return u;
}

void wp_updater_destroy(wp_updater_t *u) {
    if (!u) return;
    if (u->stop_event) SetEvent(u->stop_event);
    if (u->thread) {
        WaitForSingleObject(u->thread, 5000);
        CloseHandle(u->thread);
    }
    if (u->waits_done_ev) {
        WaitForSingleObject(u->waits_done_ev, 5000);
        CloseHandle(u->waits_done_ev);
    }
    if (u->stop_event) CloseHandle(u->stop_event);
    if (u->wake_event) CloseHandle(u->wake_event);
    free(u);
}

void wp_updater_get_state(wp_updater_t *u, wp_updater_state_t *out) {
    ZeroMemory(out, sizeof(*out));
    strncpy_s(out->current, sizeof(out->current), XPODS_VERSION, _TRUNCATE);
    out->auto_update = wp_updater_get_auto();
    if (!u) return;

    AcquireSRWLockShared(&u->lock);
    out->status = u->status;
    out->checked = u->checked;
    if (u->has_available) format_version(u->available, out->available, sizeof(out->available));
    strncpy_s(out->notes_url, sizeof(out->notes_url), u->notes_url, _TRUNCATE);
    strncpy_s(out->error, sizeof(out->error), u->error, _TRUNCATE);
    ReleaseSRWLockShared(&u->lock);
}

void wp_updater_set_auto(wp_updater_t *u, bool on) {
    wp_updater_set_auto_reg(on);
    WP_LOG_INFO("update", "auto-update %s", on ? "on" : "off");
    if (u) {
        notify_changed(u);
        if (on) wp_updater_check_now(u);
    }
}

void wp_updater_check_now(wp_updater_t *u) {
    if (u && u->wake_event) SetEvent(u->wake_event);
}

void wp_updater_update_now(wp_updater_t *u) {
    if (!u) return;
    InterlockedExchange(&u->now_flag, 1);
    if (u->wake_event) SetEvent(u->wake_event);
}

void wp_updater_app_started(wp_updater_t *u) {
    if (!u) return;
    wp_ver_t sv;
    char sha[65];
    if (get_staged(&sv, NULL, sha) && compare_version(sv, current_ver()) > 0 && attempts_for(sv) < WP_UPD_MAX_ATTEMPTS) {
        char vstr[32];
        format_version(sv, vstr, sizeof(vstr));
        WP_LOG_INFO("update", "the app started with %s downloaded: installing it now", vstr);
        wp_updater_update_now(u);
    }
}
