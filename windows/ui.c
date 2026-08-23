#include "ui.h"
#include "audio.h"
#include "config.h"
#include "system.h"
#include <shellapi.h>
#include <stdlib.h>
#include <string.h>

#define BAR_W 240
#define BAR_H 40

static NOTIFYICONDATAW g_nid;
static HICON g_iconIdle = NULL, g_iconRec = NULL, g_iconBusy = NULL;
static HFONT g_font = NULL;

/* ---------- dynamically drawn status icons (colored dot) ---------- */
static HICON make_dot_icon(COLORREF color)
{
    const int S = 32;
    BITMAPV5HEADER bi;
    memset(&bi, 0, sizeof(bi));
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = S; bi.bV5Height = S;
    bi.bV5Planes = 1; bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;

    HDC hdc = GetDC(NULL);
    void *bits = NULL;
    HBITMAP color_bmp = CreateDIBSection(hdc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, hdc);
    if (!color_bmp) return NULL;

    unsigned *px = (unsigned *)bits;
    double cx = (S - 1) / 2.0, cy = (S - 1) / 2.0, r = S * 0.42;
    int R = GetRValue(color), G = GetGValue(color), B = GetBValue(color);
    for (int y = 0; y < S; y++) {
        for (int x = 0; x < S; x++) {
            double dx = x - cx, dy = y - cy;
            double d = dx*dx + dy*dy;
            double edge = r*r;
            unsigned a = 0;
            if (d <= edge) {
                double dist = (edge - d) / edge;
                a = (dist < 0.15) ? (unsigned)(255 * (dist / 0.15)) : 255;
                if (a > 255) a = 255;
            }
            px[y*S + x] = (a << 24) | (R << 16) | (G << 8) | B;
        }
    }

    HBITMAP mask = CreateBitmap(S, S, 1, 1, NULL);
    ICONINFO ii = {0};
    ii.fIcon = TRUE; ii.hbmMask = mask; ii.hbmColor = color_bmp;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color_bmp);
    DeleteObject(mask);
    return icon;
}

static HICON icon_for_state(int st)
{
    switch (st) {
        case ST_RECORDING:    return g_iconRec;
        case ST_TRANSCRIBING: return g_iconBusy;
        default:              return g_iconIdle;
    }
}

/* ---------- floating bar ---------- */
static void bar_position(void)
{
    if (!g_app.hwndBar) return;
    RECT wa;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
        wa.left = 0; wa.top = 0;
        wa.right = GetSystemMetrics(SM_CXSCREEN);
        wa.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    int x = (wa.left + wa.right) / 2 - BAR_W / 2;
    int y = wa.bottom - BAR_H - 12;
    SetWindowPos(g_app.hwndBar, HWND_TOPMOST, x, y, BAR_W, BAR_H,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    HRGN rgn = CreateRoundRectRgn(0, 0, BAR_W + 1, BAR_H + 1, 18, 18);
    SetWindowRgn(g_app.hwndBar, rgn, TRUE);
}

static void bar_paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int w = rc.right, h = rc.bottom;

    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
    HBITMAP old = (HBITMAP)SelectObject(mem, bmp);

    HBRUSH bg = CreateSolidBrush(RGB(28, 28, 32));
    FillRect(mem, &rc, bg);
    DeleteObject(bg);

    int st = (int)InterlockedCompareExchange(&g_app.state, 0, 0);
    COLORREF dotc = RGB(120,120,128);
    const wchar_t *label = L"xhisper  \x2022  idle";
    if (st == ST_RECORDING)    { dotc = RGB(235,70,70);  label = L"recording\x2026"; }
    else if (st == ST_TRANSCRIBING) { dotc = RGB(240,185,60); label = L"transcribing\x2026"; }

    /* status dot */
    int cy = h / 2;
    HBRUSH db = CreateSolidBrush(dotc);
    HPEN dp = CreatePen(PS_SOLID, 1, dotc);
    HBRUSH ob = (HBRUSH)SelectObject(mem, db);
    HPEN op = (HPEN)SelectObject(mem, dp);
    Ellipse(mem, 14, cy - 6, 26, cy + 6);
    SelectObject(mem, ob); SelectObject(mem, op);
    DeleteObject(db); DeleteObject(dp);

    /* label */
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, RGB(232,232,236));
    HFONT of = (HFONT)SelectObject(mem, g_font);
    RECT tr = { 36, 0, w - 12, h };
    DrawTextW(mem, label, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);

    /* level meter while recording */
    if (st == ST_RECORDING) {
        int lvl = (int)InterlockedCompareExchange(&g_app.level, 0, 0);
        int mx = 132, my = cy - 5, mw = w - mx - 16, mh = 10;
        HBRUSH track = CreateSolidBrush(RGB(50,50,56));
        RECT trk = { mx, my, mx + mw, my + mh };
        FillRect(mem, &trk, track);
        DeleteObject(track);
        int fw = (mw * lvl) / 100;
        if (fw > 0) {
            HBRUSH fill = CreateSolidBrush(RGB(90,200,120));
            RECT fr = { mx, my, mx + fw, my + mh };
            FillRect(mem, &fr, fill);
            DeleteObject(fill);
        }
    }
    SelectObject(mem, of);

    BitBlt(dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK bar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
        case WM_PAINT: bar_paint(hwnd); return 0;
        case WM_NCHITTEST: return HTTRANSPARENT; /* click-through */
        case WM_ERASEBKGND: return 1;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void ui_apply_bar(void)
{
    if (!g_app.hwndBar) return;
    if (g_app.cfg.show_bar) {
        bar_position();
        InvalidateRect(g_app.hwndBar, NULL, FALSE);
    } else {
        ShowWindow(g_app.hwndBar, SW_HIDE);
    }
}

/* ---------- tray ---------- */
static void tray_update(void)
{
    int st = (int)InterlockedCompareExchange(&g_app.state, 0, 0);
    g_nid.hIcon = icon_for_state(st);
    const wchar_t *tip = L"xhisper - idle";
    if (st == ST_RECORDING) tip = L"xhisper - recording";
    else if (st == ST_TRANSCRIBING) tip = L"xhisper - transcribing";
    wcscpy_s(g_nid.szTip, ARRAYSIZE(g_nid.szTip), tip);
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

static void show_tray_menu(HWND hwnd)
{
    POINT pt; GetCursorPos(&pt);
    HMENU m = CreatePopupMenu();
    int st = (int)InterlockedCompareExchange(&g_app.state, 0, 0);
    AppendMenuW(m, MF_STRING, IDM_TOGGLE,
                st == ST_RECORDING ? L"Stop && transcribe" : L"Start dictation");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (g_app.cfg.show_bar ? MF_CHECKED : 0), IDM_SHOWBAR, L"Floating bar");
    AppendMenuW(m, MF_STRING | (autostart_is_enabled() ? MF_CHECKED : 0), IDM_AUTOSTART, L"Start with Windows");
    AppendMenuW(m, MF_STRING, IDM_FIREWALL, L"Whitelist in firewall\x2026");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_RELOAD, L"Reload config");
    AppendMenuW(m, MF_STRING, IDM_OPENCONFIG, L"Open config folder");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_QUIT, L"Quit xhisper");

    SetForegroundWindow(hwnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(m);
}

/* ---------- state machine ---------- */
void app_set_state(int st)
{
    InterlockedExchange(&g_app.state, st);
    if (g_app.hwndMain) PostMessageW(g_app.hwndMain, WM_XH_STATE, (WPARAM)st, 0);
}

static void ptt_start_recording(void)
{
    if ((int)InterlockedCompareExchange(&g_app.state, 0, 0) != ST_IDLE) return;
    app_set_state(ST_RECORDING);
    if (!audio_start()) app_set_state(ST_IDLE);
}

static void ptt_stop_transcribe(void)
{
    if ((int)InterlockedCompareExchange(&g_app.state, 0, 0) == ST_RECORDING)
        audio_stop(); /* worker finalizes -> transcribing -> idle */
}

/* ---------- push-to-talk / double-tap / continuous state machine ----------
 * Mirrors xhisper_rightctrl_daemon.sh:
 *   hold  -> record while held; release = stop + transcribe (push-to-talk)
 *   quick tap -> record, then wait double_tap_ms for a second tap
 *   double tap -> continuous (latched) mode; tap again to stop
 * All PTT state is touched only on the main thread (LL hook + WM_TIMER). */
static HHOOK g_kbHook = NULL;
static int   g_pttDown = 0;        /* physical key currently down (dedupe repeats) */
static int   g_continuous = 0;     /* latched recording */
static int   g_pendingStop = 0;    /* double-tap wait timer active */
static int   g_blockUntilRelease = 0;
static DWORD g_pressStartMs = 0;

static void ptt_on_down(void)
{
    int st = (int)InterlockedCompareExchange(&g_app.state, 0, 0);
    if (st == ST_TRANSCRIBING) { g_blockUntilRelease = 1; return; }
    if (g_blockUntilRelease) return;

    g_pressStartMs = GetTickCount();

    if (st == ST_RECORDING && g_continuous) {
        /* tap while latched -> stop */
        g_continuous = 0;
        ptt_stop_transcribe();
        g_blockUntilRelease = 1;
        xh_log("ptt: tap in continuous -> stop");
        return;
    }
    if (st == ST_RECORDING && g_pendingStop) {
        /* second tap inside the window -> continuous mode */
        KillTimer(g_app.hwndMain, XH_TIMER_PENDING_STOP);
        g_pendingStop = 0;
        g_continuous = 1;
        xh_log("ptt: double-tap -> continuous mode");
        return;
    }
    if (st == ST_IDLE) {
        ptt_start_recording();
    }
}

static void ptt_on_up(void)
{
    if (g_blockUntilRelease) { g_blockUntilRelease = 0; return; }
    if (g_continuous) return; /* latched: ignore release */

    if ((int)InterlockedCompareExchange(&g_app.state, 0, 0) == ST_RECORDING) {
        DWORD held = GetTickCount() - g_pressStartMs;
        if ((int)held > g_app.cfg.double_tap_ms) {
            xh_log("ptt: held %lums -> stop", held);
            ptt_stop_transcribe();
        } else {
            g_pendingStop = 1;
            SetTimer(g_app.hwndMain, XH_TIMER_PENDING_STOP, (UINT)g_app.cfg.double_tap_ms, NULL);
        }
    }
}

/* Called from WM_TIMER when the double-tap window elapsed with no second tap. */
void ptt_pending_stop_fire(void)
{
    KillTimer(g_app.hwndMain, XH_TIMER_PENDING_STOP);
    g_pendingStop = 0;
    if ((int)InterlockedCompareExchange(&g_app.state, 0, 0) == ST_RECORDING && !g_continuous)
        ptt_stop_transcribe();
}

static LRESULT CALLBACK ll_kb_proc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION) {
        KBDLLHOOKSTRUCT *k = (KBDLLHOOKSTRUCT *)lParam;
        if (k->vkCode == g_app.cfg.ptt_vk) {
            if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
                if (!g_pttDown) { g_pttDown = 1; ptt_on_down(); }
            } else if (wParam == WM_KEYUP || wParam == WM_SYSKEYUP) {
                g_pttDown = 0; ptt_on_up();
            }
            return 1; /* consume the PTT key so apps never see it (no Ctrl chords) */
        }
    }
    return CallNextHookEx(NULL, nCode, wParam, lParam);
}

/* Tray double-click / CLI --toggle: simple latching start/stop. */
void app_toggle(void)
{
    int st = (int)InterlockedCompareExchange(&g_app.state, 0, 0);
    if (st == ST_IDLE) {
        ptt_start_recording();
    } else if (st == ST_RECORDING) {
        g_continuous = 0; g_pendingStop = 0;
        ptt_stop_transcribe();
    }
}

void ui_apply_hotkey(void)
{
    if (!g_kbHook) {
        g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, ll_kb_proc, g_app.hInst, 0);
        if (!g_kbHook) xh_log("ptt: SetWindowsHookEx failed err=%lu", GetLastError());
        else xh_log("ptt: keyboard hook installed (ptt_vk=0x%02X)", g_app.cfg.ptt_vk);
    }
    /* ptt_vk / double_tap_ms are read live in the hook, so config changes apply
     * immediately without reinstalling the hook. */
}

/* ---------- main window proc ---------- */
static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
        case WM_XH_TRAY:
            if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU)
                show_tray_menu(hwnd);
            else if (LOWORD(lp) == WM_LBUTTONDBLCLK)
                app_toggle();
            return 0;

        case WM_TIMER:
            if (wp == XH_TIMER_PENDING_STOP) ptt_pending_stop_fire();
            return 0;

        case WM_XH_STATE:
            tray_update();
            if (g_app.cfg.show_bar && g_app.hwndBar)
                InvalidateRect(g_app.hwndBar, NULL, FALSE);
            return 0;

        case WM_XH_LEVEL:
            if (g_app.cfg.show_bar && g_app.hwndBar)
                InvalidateRect(g_app.hwndBar, NULL, FALSE);
            return 0;

        case WM_XH_CONFIG:
            config_load();
            ui_apply_hotkey();
            ui_apply_bar();
            tray_update();
            return 0;

        case WM_DISPLAYCHANGE:
        case WM_SETTINGCHANGE:
            if (g_app.cfg.show_bar) bar_position();
            return 0;

        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDM_TOGGLE: app_toggle(); break;
                case IDM_SHOWBAR:
                    g_app.cfg.show_bar = !g_app.cfg.show_bar;
                    ui_apply_bar();
                    break;
                case IDM_AUTOSTART:
                    autostart_set(!autostart_is_enabled());
                    break;
                case IDM_FIREWALL:
                    firewall_whitelist();
                    break;
                case IDM_RELOAD:
                    config_load(); ui_apply_hotkey(); ui_apply_bar(); tray_update();
                    break;
                case IDM_OPENCONFIG: system_open_config_dir(); break;
                case IDM_QUIT: DestroyWindow(hwnd); break;
            }
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int ui_init(HINSTANCE hInst)
{
    g_app.hInst = hInst;

    g_font = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    g_iconIdle = make_dot_icon(RGB(150,150,158));
    g_iconRec  = make_dot_icon(RGB(235,70,70));
    g_iconBusy = make_dot_icon(RGB(240,185,60));

    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = main_proc;
    wc.hInstance = hInst;
    wc.lpszClassName = XH_WND_CLASS;
    RegisterClassExW(&wc);

    g_app.hwndMain = CreateWindowExW(0, XH_WND_CLASS, L"xhisper", WS_OVERLAPPED,
                                     0, 0, 0, 0, HWND_MESSAGE, NULL, hInst, NULL);
    if (!g_app.hwndMain) { xh_log("ui: main window failed %lu", GetLastError()); return 0; }

    WNDCLASSEXW bc = {0};
    bc.cbSize = sizeof(bc);
    bc.lpfnWndProc = bar_proc;
    bc.hInstance = hInst;
    bc.lpszClassName = XH_BAR_CLASS;
    bc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassExW(&bc);

    g_app.hwndBar = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
        XH_BAR_CLASS, L"xhisperBar", WS_POPUP,
        0, 0, BAR_W, BAR_H, NULL, NULL, hInst, NULL);
    if (g_app.hwndBar) {
        SetLayeredWindowAttributes(g_app.hwndBar, 0, 235, LWA_ALPHA);
    }

    /* tray */
    memset(&g_nid, 0, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_app.hwndMain;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_XH_TRAY;
    g_nid.hIcon = g_iconIdle;
    wcscpy_s(g_nid.szTip, ARRAYSIZE(g_nid.szTip), L"xhisper - idle");
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    ui_apply_hotkey();
    ui_apply_bar();
    return 1;
}

void ui_shutdown(void)
{
    if (g_kbHook) { UnhookWindowsHookEx(g_kbHook); g_kbHook = NULL; }
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    if (g_iconIdle) DestroyIcon(g_iconIdle);
    if (g_iconRec)  DestroyIcon(g_iconRec);
    if (g_iconBusy) DestroyIcon(g_iconBusy);
    if (g_font) DeleteObject(g_font);
}
