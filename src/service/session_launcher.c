#include "common/win32_sync.h"
#include "common/log.h"
#include "service/session_launcher.h"
#include <wtsapi32.h>
#include <userenv.h>

void wp_session_launcher_start(uint32_t session_id, const wchar_t *exe_path) {
    if (!exe_path || !exe_path[0]) return;

    HANDLE token = NULL;
    if (!WTSQueryUserToken((DWORD)session_id, &token)) {
        WP_LOG_WARN("update", "no signed-in user in session %u (Win32 error %lu); app not reopened",
                    session_id, GetLastError());
        return;
    }

    LPVOID env = NULL;
    CreateEnvironmentBlock(&env, token, FALSE);

    wchar_t cmd[MAX_PATH + 8];
    swprintf(cmd, WP_ARRAY_LEN(cmd), L"\"%s\"", exe_path);

    wchar_t dir[MAX_PATH];
    wcsncpy_s(dir, MAX_PATH, exe_path, _TRUNCATE);
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) *slash = L'\0';
    else dir[0] = L'\0';

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.lpDesktop = L"winsta0\\default";

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    if (!CreateProcessAsUserW(token, NULL, cmd, NULL, NULL, FALSE,
                              CREATE_UNICODE_ENVIRONMENT, env,
                              dir[0] ? dir : NULL, &si, &pi)) {
        WP_LOG_WARN("update", "app not reopened in session %u: Win32 error %lu",
                    session_id, GetLastError());
    } else {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        WP_LOG_INFO("update", "app reopened in session %u", session_id);
    }

    if (env) DestroyEnvironmentBlock(env);
    CloseHandle(token);
}
