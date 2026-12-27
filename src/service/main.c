#include "common/win32_sync.h"
#include "common/log.h"
#include "service/engine.h"
#include "service/radio_driver.h"
#include "service/usbip.h"
#include "service/updater.h"
#include <mmsystem.h>
#include <aclapi.h>
#include <sddl.h>

#pragma comment(lib, "winmm.lib")

#define WP_SERVICE_NAME_W L"XPodsService"

static SERVICE_STATUS_HANDLE g_svc_handle = NULL;
static wp_engine_t *g_engine = NULL;

static void report_status(DWORD state, DWORD exit_code, DWORD wait_hint) {
    if (!g_svc_handle) return;
    static DWORD checkpoint = 1;
    SERVICE_STATUS ss;
    ZeroMemory(&ss, sizeof(ss));
    ss.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    ss.dwCurrentState = state;
    ss.dwWin32ExitCode = exit_code;
    ss.dwWaitHint = wait_hint;
    if (state == SERVICE_START_PENDING) {
        ss.dwControlsAccepted = 0;
    } else {
        ss.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_POWEREVENT;
    }
    if (state == SERVICE_RUNNING || state == SERVICE_STOPPED) ss.dwCheckPoint = 0;
    else ss.dwCheckPoint = checkpoint++;
    SetServiceStatus(g_svc_handle, &ss);
}

static DWORD WINAPI service_ctrl_handler(DWORD ctrl, DWORD event_type, LPVOID event_data, LPVOID ctx) {
    (void)event_data; (void)ctx;
    switch (ctrl) {
    case SERVICE_CONTROL_STOP:
        report_status(SERVICE_STOP_PENDING, NO_ERROR, 45000);
        WP_LOG_INFO("service", "stop");
        if (g_engine) {
            wp_engine_stop(g_engine, !wp_engine_get_keep_adapter_on_stop(), false);
            wp_engine_destroy(g_engine);
            g_engine = NULL;
        }
        wp_log_shutdown();
        report_status(SERVICE_STOPPED, NO_ERROR, 0);
        return NO_ERROR;
    case SERVICE_CONTROL_SHUTDOWN:
        report_status(SERVICE_STOP_PENDING, NO_ERROR, 15000);
        WP_LOG_INFO("service", "shutdown");
        if (g_engine) {
            wp_engine_stop(g_engine, false, true);
            wp_engine_destroy(g_engine);
            g_engine = NULL;
        }
        wp_log_shutdown();
        report_status(SERVICE_STOPPED, NO_ERROR, 0);
        return NO_ERROR;
    case SERVICE_CONTROL_POWEREVENT:
        if (event_type == PBT_APMSUSPEND && g_engine) wp_engine_on_suspend(g_engine);
        else if ((event_type == PBT_APMRESUMESUSPEND || event_type == PBT_APMRESUMEAUTOMATIC) && g_engine) wp_engine_on_resume(g_engine);
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static void WINAPI service_main(DWORD argc, LPWSTR *argv) {
    (void)argc; (void)argv;
    g_svc_handle = RegisterServiceCtrlHandlerExW(WP_SERVICE_NAME_W, service_ctrl_handler, NULL);
    if (!g_svc_handle) return;

    report_status(SERVICE_START_PENDING, NO_ERROR, 10000);
    timeBeginPeriod(1);
    wp_log_init(NULL, L"service.log", false);
    WP_LOG_INFO("service", "start, version %s (C99)", XPODS_VERSION);

    g_engine = wp_engine_create();
    if (g_engine) wp_engine_start(g_engine);
    report_status(SERVICE_RUNNING, NO_ERROR, 0);
}

static int run_sc(const wchar_t *args) {
    wchar_t cmd[1024];
    swprintf(cmd, WP_ARRAY_LEN(cmd), L"sc.exe %s", args);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return 1;
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}

static bool is_trusted_service_sid(PSID sid) {
    WELL_KNOWN_SID_TYPE wk[3] = {
        WinLocalSystemSid,
        WinBuiltinAdministratorsSid,
        WinCreatorOwnerSid
    };
    for (int i = 0; i < 3; i++) {
        BYTE buf[SECURITY_MAX_SID_SIZE];
        DWORD sz = sizeof(buf);
        if (CreateWellKnownSid(wk[i], NULL, buf, &sz) && EqualSid(sid, buf)) {
            return true;
        }
    }
    PSID ti = NULL;
    bool ok = false;
    if (ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464", &ti)) {
        ok = (EqualSid(sid, ti) != FALSE);
        LocalFree(ti);
    }
    return ok;
}

static bool dacl_only_trusted_writers(const wchar_t *path) {
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    DWORD err = GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                      NULL, NULL, &dacl, NULL, &sd);
    if (err != ERROR_SUCCESS || !dacl) {
        if (sd) LocalFree(sd);
        return false;
    }
    const ACCESS_MASK write_mask = FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA |
                                   FILE_WRITE_ATTRIBUTES | DELETE | WRITE_DAC |
                                   WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;
    bool secure = true;
    ACL_SIZE_INFORMATION info;
    if (GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation)) {
        for (DWORD i = 0; i < info.AceCount; i++) {
            LPVOID ace_ptr = NULL;
            if (!GetAce(dacl, i, &ace_ptr)) continue;
            PACE_HEADER hdr = (PACE_HEADER)ace_ptr;
            if (hdr->AceType == ACCESS_ALLOWED_ACE_TYPE) {
                ACCESS_ALLOWED_ACE *aa = (ACCESS_ALLOWED_ACE *)ace_ptr;
                if ((aa->Mask & write_mask) != 0 && !is_trusted_service_sid((PSID)&aa->SidStart)) {
                    secure = false;
                    break;
                }
            }
        }
    } else {
        secure = false;
    }
    LocalFree(sd);
    return secure;
}

static bool check_service_path_secure(const wchar_t *exe_path) {
    if (!exe_path || !exe_path[0]) return false;

    /* Reject reparse points on the executable or any parent directory. */
    wchar_t cur[MAX_PATH];
    wcsncpy_s(cur, MAX_PATH, exe_path, _TRUNCATE);
    for (;;) {
        DWORD attr = GetFileAttributesW(cur);
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            return false;
        }
        wchar_t *slash = wcsrchr(cur, L'\\');
        if (!slash) break;
        if (slash == cur || (slash == cur + 2 && cur[1] == L':')) break;
        *slash = L'\0';
    }

    if (!dacl_only_trusted_writers(exe_path)) return false;

    wchar_t dir[MAX_PATH];
    wcsncpy_s(dir, MAX_PATH, exe_path, _TRUNCATE);
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (!slash) return false;
    if (slash == dir + 2 && dir[1] == L':') *(slash + 1) = L'\0';
    else *slash = L'\0';
    return dacl_only_trusted_writers(dir);
}

static int cmd_install(bool start, bool allow_writable) {
    wchar_t exe[MAX_PATH], args[1024];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (!allow_writable && !check_service_path_secure(exe)) {
        fprintf(stderr,
                "Refusing to install XPodsService (LocalSystem) from a user-writable or symlinked path.\n"
                "Install to Program Files using XPods-Setup.exe or run enable-bluetooth-service.cmd.\n");
        return 1;
    }
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    bool exists = false;
    if (scm) {
        SC_HANDLE svc = OpenServiceW(scm, WP_SERVICE_NAME_W, SERVICE_QUERY_STATUS);
        if (svc) { exists = true; CloseServiceHandle(svc); }
        CloseServiceHandle(scm);
    }
    swprintf(args, WP_ARRAY_LEN(args),
             L"%s %s binPath= \"\\\"%s\\\"\" start= auto obj= LocalSystem DisplayName= \"XPods Bluetooth Service\"",
             exists ? L"config" : L"create", WP_SERVICE_NAME_W, exe);
    int r = run_sc(args);
    if (r != 0) return r;
    swprintf(args, WP_ARRAY_LEN(args),
             L"description %s \"Runs the Bluetooth adapter for XPods: the AirPods control channel and the XPods microphone.\"",
             WP_SERVICE_NAME_W);
    run_sc(args);
    swprintf(args, WP_ARRAY_LEN(args),
             L"failure %s reset= 600 actions= restart/1000/restart/5000/run/0 command= \"\\\"%s\\\" --guard\"",
             WP_SERVICE_NAME_W, exe);
    if (run_sc(args) != 0) return 1;
    run_sc(L"failureflag XPodsService 1");

    wp_engine_set_guard_tripped(false);
    wp_engine_set_uninstalling(false);
    wp_engine_set_waits_for_restart(!start);
    wp_usbip_set_shutdown_task(false);
    if (!start) return 0;

    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return 1;
    SC_HANDLE svc = OpenServiceW(scm, WP_SERVICE_NAME_W, SERVICE_START | SERVICE_QUERY_STATUS);
    int rc = 1;
    if (svc) {
        if (StartServiceW(svc, 0, NULL) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) rc = 0;
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return rc;
}

static int cmd_stop(bool keep_adapter) {
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return 0;
    SC_HANDLE svc = OpenServiceW(scm, WP_SERVICE_NAME_W, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!svc) { CloseServiceHandle(scm); return 0; }
    wp_engine_set_keep_adapter_on_stop(keep_adapter);
    SERVICE_STATUS ss;
    ControlService(svc, SERVICE_CONTROL_STOP, &ss);
    for (int i = 0; i < 120; i++) {
        if (QueryServiceStatus(svc, &ss) && ss.dwCurrentState == SERVICE_STOPPED) break;
        Sleep(500);
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return (ss.dwCurrentState == SERVICE_STOPPED) ? 0 : 1;
}

static int cmd_uninstall(void) {
    wp_engine_set_uninstalling(true);
    int stopped = cmd_stop(false);
    run_sc(L"delete XPodsService");
    if (stopped != 0) return 1;
    wp_usbip_set_shutdown_task(true);
    if (!wp_engine_restore_native()) return 1;
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, WP_SVC_STATE_KEY_W);
    return 0;
}

static int cmd_guard(void) {
    wp_log_init(NULL, L"service.log", true);
    WP_LOG_WARN("guard", "service keeps failing: giving adapter back to Windows");
    wp_engine_set_guard_tripped(true);
    bool restored = wp_engine_restore_native();
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (scm) {
        SC_HANDLE svc = OpenServiceW(scm, WP_SERVICE_NAME_W, SERVICE_START);
        if (svc) { StartServiceW(svc, 0, NULL); CloseServiceHandle(svc); }
        CloseServiceHandle(scm);
    }
    wp_log_shutdown();
    return restored ? 0 : 1;
}

static int cmd_status(void) {
    const char *st = "not installed";
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (scm) {
        SC_HANDLE svc = OpenServiceW(scm, WP_SERVICE_NAME_W, SERVICE_QUERY_STATUS);
        if (svc) {
            SERVICE_STATUS ss;
            if (QueryServiceStatus(svc, &ss)) {
                st = (ss.dwCurrentState == SERVICE_RUNNING) ? "Running" :
                     (ss.dwCurrentState == SERVICE_STOPPED) ? "Stopped" : "Pending";
            }
            CloseServiceHandle(svc);
        }
        CloseServiceHandle(scm);
    }
    wchar_t id[WP_RADIO_ID_CAP];
    bool has = wp_radio_get_stored_instance(id);
    char id_u8[256] = "none";
    if (has) wp_wide_to_utf8(id, id_u8, (int)sizeof(id_u8));
    printf("service: %s\n", st);
    printf("adapter: %s%s\n", id_u8,
           (has && wp_radio_is_present(id)) ? (wp_radio_is_on_winusb(id) ? " (WinUSB)" : " (native driver)") : "");
    printf("guard tripped: %s\n", wp_engine_get_guard_tripped() ? "true" : "false");
    return 0;
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) {
        SERVICE_TABLE_ENTRYW table[] = {
            { (LPWSTR)WP_SERVICE_NAME_W, service_main },
            { NULL, NULL }
        };
        if (!StartServiceCtrlDispatcherW(table)) {
            fprintf(stderr, "Run as a Windows service or pass --status / --install / --stop / --uninstall / --restore-native / --replug / --guard\n");
            return 1;
        }
        return 0;
    }
    const wchar_t *arg = argv[1];
    if (wcscmp(arg, L"--install") == 0) {
        bool start = true;
        bool allow_writable = false;
        for (int i = 2; i < argc; i++) {
            if (wcscmp(argv[i], L"--no-start") == 0) start = false;
            else if (wcscmp(argv[i], L"--allow-writable") == 0) allow_writable = true;
        }
        return cmd_install(start, allow_writable);
    }
    if (wcscmp(arg, L"--stop") == 0) return cmd_stop(true);
    if (wcscmp(arg, L"--uninstall") == 0) return cmd_uninstall();
    if (wcscmp(arg, L"--restore-native") == 0) return wp_engine_restore_native() ? 0 : 1;
    if (wcscmp(arg, L"--replug") == 0) {
        wchar_t id[WP_RADIO_ID_CAP];
        return (wp_radio_find(id, NULL) && wp_radio_cycle_port(id)) ? 0 : 1;
    }
    if (wcscmp(arg, L"--guard") == 0) return cmd_guard();
    if (wcscmp(arg, L"--status") == 0) return cmd_status();
    fprintf(stderr, "usage: xpods-svc.exe [--install [--no-start] [--allow-writable] | --stop | --uninstall | --restore-native | --replug | --guard | --status]\n");
    return 2;
}
