#include "ui.h"
#include "audio.h"
#include "config.h"
#include "system.h"
#include "transcribe.h"
#include <shellapi.h>
#include <windowsx.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

/* WhisperFlow-style pill (bottom center). Tiny & faint when idle, grows when
 * recording / transcribing. Bottom edge stays anchored; it expands upward. */
#define BAR_W 260
#define BAR_H 44
#define BAR_W_IDLE 90
#define BAR_H_IDLE 6

static NOTIFYICONDATAW g_nid;
static HICON g_iconIdle = NULL, g_iconRec = NULL, g_iconBusy = NULL;
static int   g_barEmpty = 0;      /* transient "no speech" flash */

/* WhisperFlow-style bar state: rolling waveform + spinner phase. */
#define WAVE_N 40
static int  g_wave[WAVE_N];
static int  g_animPhase = 0;
static RECT g_stopRect = {0,0,0,0};   /* clickable stop button (recording) */

static void wave_clear(void) { for (int i = 0; i < WAVE_N; i++) g_wave[i] = 0; }
static void wave_push(int lvl)
{
    memmove(g_wave, g_wave + 1, (WAVE_N - 1) * sizeof(int));
    g_wave[WAVE_N - 1] = lvl < 0 ? 0 : (lvl > 100 ? 100 : lvl);
}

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

/* ---------- WhisperFlow-style floating bar (bottom center) ---------- */
static int bar_active(void)
{
    int st = (int)InterlockedCompareExchange(&g_app.state, 0, 0);
    return st == ST_RECORDING || st == ST_TRANSCRIBING || g_barEmpty;
}

static void bar_position(void)
{
    if (!g_app.hwndBar) return;
    RECT wa;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
        wa.left = 0; wa.top = 0;
        wa.right = GetSystemMetrics(SM_CXSCREEN);
        wa.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    int active = bar_active();
    int W = active ? BAR_W : BAR_W_IDLE;
    int H = active ? BAR_H : BAR_H_IDLE;
    int x = (wa.left + wa.right) / 2 - W / 2;
    int y = wa.bottom - 12 - H;   /* bottom-anchored: grows upward */
    SetWindowPos(g_app.hwndBar, HWND_TOPMOST, x, y, W, H,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    HRGN rgn = CreateRoundRectRgn(0, 0, W + 1, H + 1, H, H);
    SetWindowRgn(g_app.hwndBar, rgn, TRUE);
    /* barely visible when idle, solid when active */
    SetLayeredWindowAttributes(g_app.hwndBar, 0, active ? 240 : 90, LWA_ALPHA);
    InvalidateRect(g_app.hwndBar, NULL, FALSE);
}

static void fill_round(HDC dc, RECT *r, int rad, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    HPEN p = CreatePen(PS_SOLID, 1, c);
    HBRUSH ob = (HBRUSH)SelectObject(dc, b);
    HPEN op = (HPEN)SelectObject(dc, p);
    RoundRect(dc, r->left, r->top, r->right, r->bottom, rad, rad);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
}

static void bar_paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc; GetClientRect(hwnd, &rc);
    int w = rc.right, h = rc.bottom, mid = h / 2;

    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
    HBITMAP old = (HBITMAP)SelectObject(mem, bmp);

    /* pill background */
    HBRUSH bg = CreateSolidBrush(RGB(20, 20, 24));
    FillRect(mem, &rc, bg);
    DeleteObject(bg);

    int st = (int)InterlockedCompareExchange(&g_app.state, 0, 0);
    SetRectEmpty(&g_stopRect);

    if (st == ST_RECORDING) {
        /* red REC dot (pulsing) at left */
        int pulse = 180 + (int)(60 * ((g_animPhase % 20) < 10 ? 1 : 0));
        HBRUSH rb = CreateSolidBrush(RGB(pulse > 255 ? 255 : pulse, 60, 60));
        HBRUSH orb = (HBRUSH)SelectObject(mem, rb);
        HPEN np = (HPEN)SelectObject(mem, GetStockObject(NULL_PEN));
        Ellipse(mem, 16, mid - 5, 26, mid + 5);
        SelectObject(mem, np); SelectObject(mem, orb);
        DeleteObject(rb);

        /* waveform */
        int left = 36, right = w - 44;
        int n = WAVE_N, bw = (right - left) / n;
        if (bw < 2) bw = 2;
        for (int i = 0; i < n; i++) {
            int v = g_wave[i];
            int bh = 3 + v * (h - 16) / 100;
            int bx = left + i * bw;
            RECT br = { bx, mid - bh / 2, bx + bw - 2, mid + bh / 2 };
            HBRUSH wb = CreateSolidBrush(RGB(90, 200, 150));
            FillRect(mem, &br, wb);
            DeleteObject(wb);
        }

        /* stop button (rounded red square) at right */
        int sz = 20, sx = w - 16 - sz, sy = (h - sz) / 2;
        RECT sr = { sx, sy, sx + sz, sy + sz };
        fill_round(mem, &sr, 6, RGB(235, 70, 70));
        g_stopRect = sr;
    } else if (st == ST_TRANSCRIBING) {
        /* spinner: 8 dots around center, brightness rotating */
        int cx = w / 2, cy = mid, R = 10;
        for (int i = 0; i < 8; i++) {
            double ang = i * 6.2831853 / 8.0;
            int dx = cx + (int)(R * cos(ang));
            int dy = cy + (int)(R * sin(ang));
            int k = (i - g_animPhase) % 8; if (k < 0) k += 8;
            int b = 60 + (255 - 60) * (7 - k) / 7;
            HBRUSH db = CreateSolidBrush(RGB(b, b, b));
            HBRUSH odb = (HBRUSH)SelectObject(mem, db);
            HPEN np = (HPEN)SelectObject(mem, GetStockObject(NULL_PEN));
            Ellipse(mem, dx - 2, dy - 2, dx + 2, dy + 2);
            SelectObject(mem, np); SelectObject(mem, odb);
            DeleteObject(db);
        }
    } else if (g_barEmpty) {
        /* brief "no speech": flat dim dashes */
        HBRUSH db = CreateSolidBrush(RGB(120, 100, 60));
        for (int i = 0; i < 3; i++) {
            int cx = w / 2 - 14 + i * 14;
            RECT dr = { cx - 5, mid - 1, cx + 5, mid + 1 };
            FillRect(mem, &dr, db);
        }
        DeleteObject(db);
    }
    /* idle: nothing but the faint thin pill (drawn by the background fill). */

    BitBlt(dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

static void set_clipboard_wide(const wchar_t *w)
{
    size_t chars = wcslen(w) + 1;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, chars * sizeof(wchar_t));
    if (!hg) return;
    void *dst = GlobalLock(hg);
    if (!dst) { GlobalFree(hg); return; }
    memcpy(dst, w, chars * sizeof(wchar_t));
    GlobalUnlock(hg);
    if (!OpenClipboard(NULL)) { GlobalFree(hg); return; }
    EmptyClipboard();
    SetClipboardData(CF_UNICODETEXT, hg);
    CloseClipboard();
}

static void bar_copy_last(void)
{
    char *t = transcribe_read_last_text();
    if (!t || !t[0]) { free(t); return; }
    wchar_t *w = utf8_to_wide(t);
    free(t);
    if (w) { set_clipboard_wide(w); free(w); }
}

static void bar_open_audio(void)
{
    if (GetFileAttributesW(g_app.wavPath) != INVALID_FILE_ATTRIBUTES)
        ShellExecuteW(NULL, L"open", g_app.wavPath, NULL, NULL, SW_SHOWNORMAL);
}

static LRESULT CALLBACK bar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
        case WM_LBUTTONDOWN: {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (!IsRectEmpty(&g_stopRect) && PtInRect(&g_stopRect, pt))
                app_toggle(); /* click stop while recording -> stop + transcribe */
            return 0;
        }
        case WM_PAINT: bar_paint(hwnd); return 0;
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

void ui_signal_empty(void)
{
    if (g_app.hwndMain) PostMessageW(g_app.hwndMain, WM_XH_EMPTY, 0, 0);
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
    int hasLast = transcribe_last_wav_kb() >= 0;
    AppendMenuW(m, MF_STRING | (hasLast ? 0 : MF_GRAYED), IDM_RETRY, L"Retry last recording");
    AppendMenuW(m, MF_STRING | (hasLast ? 0 : MF_GRAYED), IDM_COPYLAST, L"Copy last transcription");
    AppendMenuW(m, MF_STRING | (hasLast ? 0 : MF_GRAYED), IDM_OPENAUDIO, L"Open last audio");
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
            else if (wp == XH_TIMER_EMPTY) {
                KillTimer(hwnd, XH_TIMER_EMPTY);
                g_barEmpty = 0;
                if (g_app.cfg.show_bar) bar_position(); /* shrink back to idle */
            } else if (wp == XH_TIMER_ANIM) {
                int st = (int)InterlockedCompareExchange(&g_app.state, 0, 0);
                if (st == ST_RECORDING)
                    wave_push((int)InterlockedCompareExchange(&g_app.level, 0, 0));
                else if (st == ST_TRANSCRIBING)
                    g_animPhase++;
                if (g_app.cfg.show_bar && g_app.hwndBar)
                    InvalidateRect(g_app.hwndBar, NULL, FALSE);
            }
            return 0;

        case WM_XH_STATE: {
            int st = (int)wp;
            if (st != ST_IDLE) g_barEmpty = 0; /* a new take supersedes "no speech" */
            if (st == ST_RECORDING) {
                wave_clear(); g_animPhase = 0;
                SetTimer(hwnd, XH_TIMER_ANIM, 50, NULL);
            } else if (st == ST_TRANSCRIBING) {
                g_animPhase = 0;
                SetTimer(hwnd, XH_TIMER_ANIM, 90, NULL);
            } else {
                KillTimer(hwnd, XH_TIMER_ANIM);
            }
            tray_update();
            if (g_app.cfg.show_bar) bar_position(); /* resize idle<->active */
            return 0;
        }

        case WM_XH_EMPTY:
            g_barEmpty = 1;
            if (g_app.cfg.show_bar) bar_position(); /* grow to show the flash */
            SetTimer(hwnd, XH_TIMER_EMPTY, 1500, NULL);
            return 0;

        case WM_XH_LEVEL:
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
                case IDM_RETRY: transcribe_retry_last(); break;
                case IDM_COPYLAST: bar_copy_last(); break;
                case IDM_OPENAUDIO: bar_open_audio(); break;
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
    wave_clear();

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
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        XH_BAR_CLASS, L"xhisperBar", WS_POPUP,
        0, 0, BAR_W, BAR_H, NULL, NULL, hInst, NULL);
    if (g_app.hwndBar)
        SetLayeredWindowAttributes(g_app.hwndBar, 0, 240, LWA_ALPHA);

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
}
