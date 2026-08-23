#include "system.h"
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>

/* ---------- unicode helpers ---------- */
wchar_t *utf8_to_wide(const char *s)
{
    if (!s) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

char *wide_to_utf8(const wchar_t *w)
{
    if (!w) return NULL;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    char *s = (char *)malloc((size_t)n);
    if (!s) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

/* ---------- logging ---------- */
void xh_log(const char *fmt, ...)
{
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, ap);
    va_end(ap);

    if (!g_app.logFile[0]) return;
    HANDLE h = CreateFileW(g_app.logFile, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFilePointer(h, 0, NULL, FILE_END);

    SYSTEMTIME st; GetLocalTime(&st);
    char line[2200];
    int n = _snprintf_s(line, sizeof(line), _TRUNCATE,
        "[%02d:%02d:%02d.%03d] %s\r\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
    DWORD wrote = 0;
    if (n > 0) WriteFile(h, line, (DWORD)n, &wrote, NULL);
    CloseHandle(h);
}

/* ---------- single instance ---------- */
int system_single_instance(void)
{
    g_app.hMutex = CreateMutexW(NULL, TRUE, XH_MUTEX_NAME);
    if (!g_app.hMutex) return 1; /* can't tell; allow */
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    return 1;
}

/* ---------- autostart (HKCU Run) ---------- */
static const wchar_t *RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

int autostart_is_enabled(void)
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS)
        return 0;
    wchar_t buf[MAX_PATH + 4];
    DWORD sz = sizeof(buf), type = 0;
    LONG r = RegQueryValueExW(k, XH_AUTOSTART_VALUE, NULL, &type, (LPBYTE)buf, &sz);
    RegCloseKey(k);
    return (r == ERROR_SUCCESS && type == REG_SZ);
}

void autostart_set(int enable)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS)
        return;
    if (enable) {
        wchar_t q[MAX_PATH + 4];
        swprintf_s(q, MAX_PATH + 4, L"\"%s\"", g_app.exePath);
        RegSetValueExW(k, XH_AUTOSTART_VALUE, 0, REG_SZ,
                       (const BYTE *)q, (DWORD)((wcslen(q) + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, XH_AUTOSTART_VALUE);
    }
    RegCloseKey(k);
    xh_log("autostart set to %d", enable);
}

/* ---------- firewall allow rule (best effort) ---------- */
void firewall_whitelist(void)
{
    /* Outbound HTTPS is allowed by default on Windows; this adds an explicit
     * allow rule so xhisper is visibly whitelisted. netsh needs elevation;
     * if we're not elevated it simply fails and we log it. */
    wchar_t cmd[1024];
    swprintf_s(cmd, 1024,
        L"advfirewall firewall add rule name=\"xhisper\" dir=out action=allow "
        L"program=\"%s\" enable=yes profile=any",
        g_app.exePath);

    SHELLEXECUTEINFOW sei = {0};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";           /* prompt for elevation */
    sei.lpFile = L"netsh";
    sei.lpParameters = cmd;
    sei.nShow = SW_HIDE;
    if (ShellExecuteExW(&sei)) {
        if (sei.hProcess) {
            WaitForSingleObject(sei.hProcess, 15000);
            CloseHandle(sei.hProcess);
        }
        xh_log("firewall rule add attempted");
    } else {
        xh_log("firewall rule add failed (err=%lu)", GetLastError());
    }
}

void system_open_config_dir(void)
{
    ShellExecuteW(NULL, L"open", g_app.cfgDir, NULL, NULL, SW_SHOWNORMAL);
}

/* ---------- config directory watcher ---------- */
static DWORD WINAPI watch_proc(LPVOID param)
{
    (void)param;
    HANDLE hDir = CreateFileW(g_app.cfgDir, FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (hDir == INVALID_HANDLE_VALUE) {
        xh_log("watcher: cannot open cfg dir (err=%lu)", GetLastError());
        return 1;
    }
    __declspec(align(4)) char buf[8192];
    while (!InterlockedCompareExchange(&g_app.watchStop, 0, 0)) {
        DWORD ret = 0;
        if (ReadDirectoryChangesW(hDir, buf, sizeof(buf), FALSE,
                FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME,
                &ret, NULL, NULL)) {
            if (InterlockedCompareExchange(&g_app.watchStop, 0, 0)) break;
            /* Only react to our config files, not the log/last.txt or others. */
            int relevant = 0;
            FILE_NOTIFY_INFORMATION *fni = (FILE_NOTIFY_INFORMATION *)buf;
            for (;;) {
                int chars = (int)(fni->FileNameLength / sizeof(wchar_t));
                if ((chars == 9  && _wcsnicmp(fni->FileName, L"xhisperrc", 9) == 0) ||
                    (chars == 3  && _wcsnicmp(fni->FileName, L"env", 3) == 0))
                    relevant = 1;
                if (fni->NextEntryOffset == 0) break;
                fni = (FILE_NOTIFY_INFORMATION *)((char *)fni + fni->NextEntryOffset);
            }
            if (relevant) {
                Sleep(150); /* debounce: editors write in bursts */
                if (g_app.hwndMain) PostMessageW(g_app.hwndMain, WM_XH_CONFIG, 0, 0);
            }
        } else {
            Sleep(500);
        }
    }
    CloseHandle(hDir);
    return 0;
}

void watcher_start(void)
{
    g_app.watchStop = 0;
    g_app.hWatchThread = CreateThread(NULL, 0, watch_proc, NULL, 0, NULL);
}

void watcher_stop(void)
{
    InterlockedExchange(&g_app.watchStop, 1);
    if (g_app.hWatchThread) {
        /* wake the blocking ReadDirectoryChangesW by touching nothing special;
         * it will exit on next change or we just wait briefly then continue. */
        WaitForSingleObject(g_app.hWatchThread, 1000);
        CloseHandle(g_app.hWatchThread);
        g_app.hWatchThread = NULL;
    }
}
