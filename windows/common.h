/*
 * xhisper for Windows - shared declarations
 *
 * A single resident native process:
 *   - global hotkey toggles dictation (record -> transcribe -> type at cursor)
 *   - tray icon + always-on-top floating status bar reflect state
 *   - WASAPI capture, ElevenLabs Scribe (WinHTTP), SendInput Unicode typing
 *   - hot-reloadable config/env, per-user autostart, optional firewall rule
 */
#ifndef XHISPER_COMMON_H
#define XHISPER_COMMON_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

#define XH_APP_NAME     L"xhisper"
#define XH_WND_CLASS    L"xhisperMainWnd"
#define XH_BAR_CLASS    L"xhisperBarWnd"
#define XH_MUTEX_NAME   L"Local\\xhisper_singleton_mutex"
#define XH_AUTOSTART_VALUE L"xhisper"

/* Custom window messages (posted to the hidden main window). */
#define WM_XH_TRAY      (WM_APP + 1)
#define WM_XH_STATE     (WM_APP + 2)  /* wParam = AppStateEnum */
#define WM_XH_CONFIG    (WM_APP + 3)  /* config/env file changed on disk */
#define WM_XH_LEVEL     (WM_APP + 4)  /* wParam = peak level 0..100 */
#define WM_XH_RESULT    (WM_APP + 5)  /* lParam = heap UTF-8 transcription (owned) */
#define WM_XH_EMPTY     (WM_APP + 6)  /* transcription produced no speech; flash "no speech" */

#define XH_HOTKEY_TOGGLE 1
#define XH_TIMER_PENDING_STOP 1   /* SetTimer id for the double-tap wait window */

/* Tray menu command ids. */
#define IDM_TOGGLE      2001
#define IDM_RELOAD      2002
#define IDM_OPENCONFIG  2003
#define IDM_AUTOSTART   2004
#define IDM_FIREWALL    2005
#define IDM_SHOWBAR     2006
#define IDM_QUIT        2007
#define IDM_RETRY       2008   /* retry last recording */
#define IDM_COPYLAST    2009   /* copy last transcription */
#define IDM_OPENAUDIO   2010   /* open last recording */

/* floating-bar child button control ids */
#define IDC_BAR_RETRY   3001
#define IDC_BAR_COPY    3002
#define IDC_BAR_OPEN    3003

#define XH_TIMER_EMPTY  2      /* SetTimer id for clearing the "no speech" flash */
#define XH_TIMER_ANIM   3      /* drives waveform / spinner animation on the bar */

typedef enum {
    ST_IDLE = 0,
    ST_RECORDING,
    ST_TRANSCRIBING
} AppStateEnum;

typedef struct {
    wchar_t backend[32];            /* "elevenlabs" | "groq" */
    wchar_t elevenlabs_language[16];/* ISO-639-3, empty = auto */
    int     chunk_threshold;        /* seconds; 0 = disabled */
    int     transcribe_timeout;     /* seconds */
    double  silence_threshold_db;   /* peak dBFS below which = silence */
    wchar_t recording_target[128];  /* capture device name substring; empty=default */

    UINT    ptt_vk;                 /* dedicated PTT key virtual-key (e.g. VK_RCONTROL) */
    int     double_tap_ms;          /* tap window for double-tap / continuous mode */

    int     typing_paste;           /* 0 = SendInput Unicode, 1 = clipboard Ctrl+V */
    int     type_char_delay_ms;     /* inter-character delay when typing */
    int     post_transcribe_delay_ms;

    int     show_bar;               /* floating bar visible */

    char    elevenlabs_key[256];    /* secrets kept as UTF-8/ASCII */
    char    elevenlabs_key2[256];   /* optional secondary key for failover */
    char    groq_key[256];
} Config;

typedef struct {
    HINSTANCE hInst;
    HWND      hwndMain;
    HWND      hwndBar;
    HANDLE    hMutex;

    Config    cfg;
    volatile LONG state;            /* AppStateEnum */
    volatile LONG level;            /* 0..100 current audio peak */
    volatile LONG el_active;        /* which ElevenLabs key is current primary: 0 or 1 */

    HANDLE    hAudioThread;
    volatile LONG audioStop;

    HANDLE    hWatchThread;
    volatile LONG watchStop;

    wchar_t   cfgDir[MAX_PATH];
    wchar_t   cfgFile[MAX_PATH];
    wchar_t   envFile[MAX_PATH];
    wchar_t   tmpDir[MAX_PATH];
    wchar_t   wavPath[MAX_PATH];
    wchar_t   lastTextFile[MAX_PATH];
    wchar_t   logFile[MAX_PATH];
    wchar_t   keyStateFile[MAX_PATH]; /* persists el_active across restarts */
    wchar_t   exePath[MAX_PATH];
} App;

extern App g_app;

/* --- logging (system.c) --- */
void xh_log(const char *fmt, ...);

/* utf8 <-> wide helpers (system.c). Returned buffers are malloc'd; free with LocalFree-free? use free(). */
wchar_t *utf8_to_wide(const char *s);
char    *wide_to_utf8(const wchar_t *w);

#endif /* XHISPER_COMMON_H */
