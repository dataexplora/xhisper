#include "config.h"
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <wchar.h>

/* ---- default files written on first run ---- */
static const char *DEFAULT_XHISPERRC =
    "# xhisper for Windows configuration\r\n"
    "# Edit and save; changes are picked up automatically (hot reload).\r\n"
    "# Format is 'key : value'. Lines starting with # are ignored.\r\n"
    "\r\n"
    "# Transcription backend: elevenlabs | groq\r\n"
    "transcribe-backend : elevenlabs\r\n"
    "\r\n"
    "# ElevenLabs Scribe language (ISO-639-3, e.g. eng, ell). Empty = auto-detect.\r\n"
    "elevenlabs-language-code :\r\n"
    "\r\n"
    "# Split recordings longer than this many seconds into parallel API calls (0 = off).\r\n"
    "elevenlabs-chunk-threshold : 60\r\n"
    "\r\n"
    "# Give up on a transcription request after this many seconds.\r\n"
    "transcribe-timeout : 120\r\n"
    "\r\n"
    "# Peak level (dBFS) below which a recording is treated as silence.\r\n"
    "silence-threshold : -50\r\n"
    "\r\n"
    "# Capture device name substring to prefer (empty = system default input).\r\n"
    "recording-target :\r\n"
    "\r\n"
    "# Push-to-talk key (a single dedicated key, consumed while xhisper runs):\r\n"
    "#   rightctrl | leftctrl | rightalt | leftalt | rightshift | leftshift\r\n"
    "# Hold it to record (release = stop + transcribe). Quick-tap then tap again\r\n"
    "# within double-tap-ms for continuous/latched mode (tap once more to stop).\r\n"
    "ptt-key : rightctrl\r\n"
    "\r\n"
    "# Tap window (ms) for detecting a double-tap / latch.\r\n"
    "double-tap-ms : 500\r\n"
    "\r\n"
    "# Typing method: paste (clipboard Ctrl+V, recommended - reliable for any\r\n"
    "# language) | unicode (per-character SendInput; needed for terminals that\r\n"
    "# don't accept Ctrl+V, but can garble fast non-Latin text).\r\n"
    "typing-mode : paste\r\n"
    "\r\n"
    "# Delay in ms between injected characters (unicode mode only). 0 = fastest.\r\n"
    "type-char-delay : 0\r\n"
    "\r\n"
    "# Extra delay in ms before typing the result (lets focus settle).\r\n"
    "post-transcribe-delay : 0\r\n"
    "\r\n"
    "# Show the floating status bar: 1 | 0\r\n"
    "show-bar : 1\r\n";

static const char *DEFAULT_ENV =
    "# xhisper secrets - keep this file private.\r\n"
    "# Get a key at https://elevenlabs.io  (Profile -> API Keys)\r\n"
    "ELEVENLABS_API_KEY=\r\n"
    "# Optional secondary key. If the active key's request fails, xhisper retries\r\n"
    "# with the other key and that one becomes the active key until it fails too.\r\n"
    "ELEVENLABS_API_KEY_2=\r\n"
    "# Optional, only if transcribe-backend is groq:\r\n"
    "GROQ_API_KEY=\r\n";

void config_defaults(Config *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    wcscpy_s(cfg->backend, 32, L"elevenlabs");
    cfg->elevenlabs_language[0] = 0;
    cfg->chunk_threshold = 60;
    cfg->transcribe_timeout = 120;
    cfg->silence_threshold_db = -50.0;
    cfg->recording_target[0] = 0;
    cfg->ptt_vk = VK_RCONTROL;
    cfg->double_tap_ms = 500;
    cfg->typing_paste = 1;   /* clipboard paste is the reliable default */
    cfg->type_char_delay_ms = 0;
    cfg->post_transcribe_delay_ms = 0;
    cfg->show_bar = 1;
    cfg->elevenlabs_key[0] = 0;
    cfg->groq_key[0] = 0;
}

/* Read a whole file as raw bytes (NUL-terminated). Caller frees. NULL on error. */
static char *read_file_bytes(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart > (16 * 1024 * 1024)) { CloseHandle(h); return NULL; }
    DWORD n = (DWORD)sz.QuadPart;
    char *buf = (char *)malloc(n + 1);
    if (!buf) { CloseHandle(h); return NULL; }
    DWORD got = 0, off = 0;
    while (off < n && ReadFile(h, buf + off, n - off, &got, NULL) && got) off += got;
    buf[off] = 0;
    CloseHandle(h);
    /* strip UTF-8 BOM if present */
    if (off >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB &&
        (unsigned char)buf[2] == 0xBF) {
        memmove(buf, buf + 3, off - 3 + 1);
    }
    return buf;
}

static void write_file_utf8(const wchar_t *path, const char *content)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    WriteFile(h, content, (DWORD)strlen(content), &wrote, NULL);
    CloseHandle(h);
}

static void trim(char *s)
{
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t len = strlen(s);
    while (len && (s[len-1]==' '||s[len-1]=='\t'||s[len-1]=='\r'||s[len-1]=='\n'))
        s[--len] = 0;
    /* strip surrounding double quotes */
    len = strlen(s);
    if (len >= 2 && s[0]=='"' && s[len-1]=='"') { memmove(s, s+1, len-2); s[len-2]=0; }
}

/* Map a ptt-key name to its side-specific virtual-key code. 0 = unknown. */
static UINT pttkey_to_vk(const char *k)
{
    if (_stricmp(k,"rightctrl")==0 || _stricmp(k,"rctrl")==0)   return VK_RCONTROL;
    if (_stricmp(k,"leftctrl")==0  || _stricmp(k,"lctrl")==0)   return VK_LCONTROL;
    if (_stricmp(k,"rightalt")==0  || _stricmp(k,"ralt")==0)    return VK_RMENU;
    if (_stricmp(k,"leftalt")==0   || _stricmp(k,"lalt")==0)    return VK_LMENU;
    if (_stricmp(k,"rightshift")==0|| _stricmp(k,"rshift")==0)  return VK_RSHIFT;
    if (_stricmp(k,"leftshift")==0 || _stricmp(k,"lshift")==0)  return VK_LSHIFT;
    return 0;
}

static void apply_kv(Config *cfg, const char *key, const char *val)
{
    if (_stricmp(key,"transcribe-backend")==0) {
        wchar_t *w = utf8_to_wide(val); if (w){ wcsncpy_s(cfg->backend,32,w,_TRUNCATE); free(w);} }
    else if (_stricmp(key,"elevenlabs-language-code")==0) {
        wchar_t *w = utf8_to_wide(val); if (w){ wcsncpy_s(cfg->elevenlabs_language,16,w,_TRUNCATE); free(w);} }
    else if (_stricmp(key,"elevenlabs-chunk-threshold")==0) cfg->chunk_threshold = atoi(val);
    else if (_stricmp(key,"transcribe-timeout")==0) cfg->transcribe_timeout = atoi(val);
    else if (_stricmp(key,"silence-threshold")==0) cfg->silence_threshold_db = atof(val);
    else if (_stricmp(key,"recording-target")==0) {
        wchar_t *w = utf8_to_wide(val); if (w){ wcsncpy_s(cfg->recording_target,128,w,_TRUNCATE); free(w);} }
    else if (_stricmp(key,"ptt-key")==0) { UINT v = pttkey_to_vk(val); if (v) cfg->ptt_vk = v; }
    else if (_stricmp(key,"double-tap-ms")==0) { int v = atoi(val); if (v > 0) cfg->double_tap_ms = v; }
    else if (_stricmp(key,"typing-mode")==0) cfg->typing_paste = (_stricmp(val,"paste")==0) ? 1 : 0;
    else if (_stricmp(key,"type-char-delay")==0) cfg->type_char_delay_ms = atoi(val);
    else if (_stricmp(key,"post-transcribe-delay")==0) cfg->post_transcribe_delay_ms = atoi(val);
    else if (_stricmp(key,"show-bar")==0)
        cfg->show_bar = (atoi(val)!=0 || _stricmp(val,"true")==0 || _stricmp(val,"yes")==0) ? 1 : 0;
}

/* Parse a buffer of "key SEP value" lines in place. sep is ':' for rc, '=' for env. */
static void parse_lines(char *buf, char sep, Config *cfg, int is_env)
{
    char *save = NULL;
    for (char *line = strtok_s(buf, "\n", &save); line; line = strtok_s(NULL, "\n", &save)) {
        char work[1024];
        strncpy_s(work, sizeof(work), line, _TRUNCATE);
        trim(work);
        if (!work[0] || work[0] == '#') continue;
        char *eq = strchr(work, sep);
        if (!eq) continue;
        *eq = 0;
        char *key = work, *val = eq + 1;
        trim(key); trim(val);
        if (!key[0]) continue;
        if (is_env) {
            if (_stricmp(key,"ELEVENLABS_API_KEY")==0) strncpy_s(cfg->elevenlabs_key,256,val,_TRUNCATE);
            else if (_stricmp(key,"ELEVENLABS_API_KEY_2")==0 ||
                     _stricmp(key,"ELEVENLABS_API_KEY_SECONDARY")==0) strncpy_s(cfg->elevenlabs_key2,256,val,_TRUNCATE);
            else if (_stricmp(key,"GROQ_API_KEY")==0)  strncpy_s(cfg->groq_key,256,val,_TRUNCATE);
        } else {
            apply_kv(cfg, key, val);
        }
    }
}

void config_init_paths(void)
{
    App *a = &g_app;
    GetModuleFileNameW(NULL, a->exePath, MAX_PATH);

    wchar_t appdata[MAX_PATH];
    if (SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, appdata) != S_OK)
        wcscpy_s(appdata, MAX_PATH, L".");
    swprintf_s(a->cfgDir, MAX_PATH, L"%s\\xhisper", appdata);
    CreateDirectoryW(a->cfgDir, NULL);
    swprintf_s(a->cfgFile, MAX_PATH, L"%s\\xhisperrc", a->cfgDir);
    swprintf_s(a->envFile, MAX_PATH, L"%s\\env", a->cfgDir);

    /* Keep runtime files OUT of the watched config dir, otherwise writing the
     * log would re-trigger the config watcher in a feedback loop. */
    wchar_t tmp[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, tmp)) wcscpy_s(tmp, MAX_PATH, a->cfgDir);
    swprintf_s(a->tmpDir, MAX_PATH, L"%sxhisper", tmp);
    CreateDirectoryW(a->tmpDir, NULL);
    swprintf_s(a->wavPath, MAX_PATH, L"%s\\rec.wav", a->tmpDir);
    swprintf_s(a->lastTextFile, MAX_PATH, L"%s\\last.txt", a->tmpDir);
    swprintf_s(a->logFile, MAX_PATH, L"%s\\xhisper.log", a->tmpDir);
    /* keystate lives in cfgDir (durable across reboots); the watcher ignores it
     * because it only reacts to files named xhisperrc / env. */
    swprintf_s(a->keyStateFile, MAX_PATH, L"%s\\keystate", a->cfgDir);

    /* seed default config/env on first run */
    if (GetFileAttributesW(a->cfgFile) == INVALID_FILE_ATTRIBUTES)
        write_file_utf8(a->cfgFile, DEFAULT_XHISPERRC);
    if (GetFileAttributesW(a->envFile) == INVALID_FILE_ATTRIBUTES)
        write_file_utf8(a->envFile, DEFAULT_ENV);
}

void config_load(void)
{
    Config c;
    config_defaults(&c);

    char *rc = read_file_bytes(g_app.cfgFile);
    if (rc) { parse_lines(rc, ':', &c, 0); free(rc); }
    char *env = read_file_bytes(g_app.envFile);
    if (env) { parse_lines(env, '=', &c, 1); free(env); }

    /* also honor a real environment variable if the env file was empty */
    if (!c.elevenlabs_key[0]) {
        char buf[256];
        if (GetEnvironmentVariableA("ELEVENLABS_API_KEY", buf, sizeof(buf)))
            strncpy_s(c.elevenlabs_key, 256, buf, _TRUNCATE);
    }
    if (!c.elevenlabs_key2[0]) {
        char buf[256];
        if (GetEnvironmentVariableA("ELEVENLABS_API_KEY_2", buf, sizeof(buf)))
            strncpy_s(c.elevenlabs_key2, 256, buf, _TRUNCATE);
    }
    if (!c.groq_key[0]) {
        char buf[256];
        if (GetEnvironmentVariableA("GROQ_API_KEY", buf, sizeof(buf)))
            strncpy_s(c.groq_key, 256, buf, _TRUNCATE);
    }

    g_app.cfg = c;
    xh_log("config loaded: backend=%ls ptt_vk=0x%02X double_tap=%dms chunk=%d bar=%d key=%s key2=%s",
           c.backend, c.ptt_vk, c.double_tap_ms, c.chunk_threshold, c.show_bar,
           c.elevenlabs_key[0] ? "set" : "MISSING",
           c.elevenlabs_key2[0] ? "set" : "none");
}
