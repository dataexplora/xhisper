#include "common.h"
#include "config.h"
#include "system.h"
#include "transcribe.h"
#include "ui.h"

App g_app;

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE prev, PWSTR cmdLine, int nShow)
{
    (void)prev; (void)cmdLine; (void)nShow;

    memset(&g_app, 0, sizeof(g_app));
    g_app.state = ST_IDLE;

    config_init_paths();

    /* Client commands to an already-running instance:
     *   xhisper.exe --toggle   (start/stop dictation; bind an external key to this)
     *   xhisper.exe --quit
     * The resident window is message-only, so search under HWND_MESSAGE. */
    if (cmdLine && (wcsstr(cmdLine, L"--toggle") || wcsstr(cmdLine, L"--quit"))) {
        HWND hExisting = FindWindowExW(HWND_MESSAGE, NULL, XH_WND_CLASS, NULL);
        if (hExisting) {
            WORD cmd = wcsstr(cmdLine, L"--quit") ? IDM_QUIT : IDM_TOGGLE;
            PostMessageW(hExisting, WM_COMMAND, MAKEWPARAM(cmd, 0), 0);
        }
        return 0;
    }

    if (!system_single_instance()) {
        MessageBoxW(NULL, L"xhisper is already running (see the tray icon).",
                    L"xhisper", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    config_load();
    keystate_load();

    if (!ui_init(hInst)) {
        MessageBoxW(NULL, L"Failed to initialize xhisper UI. See xhisper.log.",
                    L"xhisper", MB_OK | MB_ICONERROR);
        return 1;
    }

    watcher_start();
    xh_log("xhisper started (exe=%ls)", g_app.exePath);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    watcher_stop();
    ui_shutdown();
    xh_log("xhisper stopped");
    if (g_app.hMutex) CloseHandle(g_app.hMutex);
    return 0;
}
