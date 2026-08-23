#include "transcribe.h"
#include "audio.h"
#include "typing.h"
#include "ui.h"
#include <winhttp.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#define BOUNDARY "----xhisperFormBoundary8f2ac1"

typedef struct { const char *name; const char *value; } FormField;

/* ---------- dynamic byte buffer ---------- */
typedef struct { BYTE *p; size_t len, cap; } Buf;
static void buf_add(Buf *b, const void *data, size_t n)
{
    if (b->len + n > b->cap) {
        size_t nc = b->cap ? b->cap : 4096;
        while (nc < b->len + n) nc *= 2;
        BYTE *np = (BYTE *)realloc(b->p, nc);
        if (!np) return;
        b->p = np; b->cap = nc;
    }
    memcpy(b->p + b->len, data, n);
    b->len += n;
}
static void buf_str(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }

/* ---------- WAV builder (PCM16 mono) ---------- */
static BYTE *build_wav(const int16_t *pcm, size_t count, int rate, size_t *outLen)
{
    size_t dataBytes = count * sizeof(int16_t);
    size_t total = 44 + dataBytes;
    BYTE *w = (BYTE *)malloc(total);
    if (!w) return NULL;
    uint32_t br = (uint32_t)(rate * 2);        /* byte rate: rate*channels*bytespersample */
    memcpy(w, "RIFF", 4);
    uint32_t riffSz = (uint32_t)(total - 8);   memcpy(w + 4, &riffSz, 4);
    memcpy(w + 8, "WAVE", 4);
    memcpy(w + 12, "fmt ", 4);
    uint32_t fmtSz = 16;                        memcpy(w + 16, &fmtSz, 4);
    uint16_t audioFmt = 1, ch = 1, bps = 16, align = 2;
    memcpy(w + 20, &audioFmt, 2);
    memcpy(w + 22, &ch, 2);
    uint32_t sr = (uint32_t)rate;              memcpy(w + 24, &sr, 4);
    memcpy(w + 28, &br, 4);
    memcpy(w + 32, &align, 2);
    memcpy(w + 34, &bps, 2);
    memcpy(w + 36, "data", 4);
    uint32_t dsz = (uint32_t)dataBytes;        memcpy(w + 40, &dsz, 4);
    if (dataBytes) memcpy(w + 44, pcm, dataBytes);
    *outLen = total;
    return w;
}

/* ---------- minimal JSON string extraction for "text" ---------- */
static void utf8_from_cp(unsigned cp, Buf *out)
{
    char t[4];
    if (cp < 0x80) { t[0]=(char)cp; buf_add(out,t,1); }
    else if (cp < 0x800) { t[0]=(char)(0xC0|(cp>>6)); t[1]=(char)(0x80|(cp&0x3F)); buf_add(out,t,2); }
    else if (cp < 0x10000) { t[0]=(char)(0xE0|(cp>>12)); t[1]=(char)(0x80|((cp>>6)&0x3F)); t[2]=(char)(0x80|(cp&0x3F)); buf_add(out,t,3); }
    else { t[0]=(char)(0xF0|(cp>>18)); t[1]=(char)(0x80|((cp>>12)&0x3F)); t[2]=(char)(0x80|((cp>>6)&0x3F)); t[3]=(char)(0x80|(cp&0x3F)); buf_add(out,t,4); }
}

static char *json_extract_text(const char *json)
{
    if (!json) return NULL;
    const char *p = json;
    /* find "text" key (first occurrence) */
    const char *key = NULL;
    while ((p = strstr(p, "\"text\"")) != NULL) { key = p; p += 6; break; }
    if (!key) return NULL;
    p = key + 6;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return NULL;
    p++;
    Buf out = {0};
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            switch (*p) {
                case 'n': buf_str(&out, "\n"); break;
                case 't': buf_str(&out, "\t"); break;
                case 'r': break;
                case 'b': break;
                case 'f': break;
                case '/': buf_str(&out, "/"); break;
                case '\\': buf_str(&out, "\\"); break;
                case '"': buf_str(&out, "\""); break;
                case 'u': {
                    unsigned cp = 0;
                    for (int i = 0; i < 4 && p[1]; i++) {
                        p++;
                        char c = *p; cp <<= 4;
                        if (c>='0'&&c<='9') cp |= (unsigned)(c-'0');
                        else if (c>='a'&&c<='f') cp |= (unsigned)(c-'a'+10);
                        else if (c>='A'&&c<='F') cp |= (unsigned)(c-'A'+10);
                    }
                    if (cp >= 0xD800 && cp <= 0xDBFF && p[1]=='\\' && p[2]=='u') {
                        unsigned lo = 0; p += 2;
                        for (int i = 0; i < 4 && p[1]; i++) {
                            p++; char c=*p; lo<<=4;
                            if (c>='0'&&c<='9') lo|=(unsigned)(c-'0');
                            else if (c>='a'&&c<='f') lo|=(unsigned)(c-'a'+10);
                            else if (c>='A'&&c<='F') lo|=(unsigned)(c-'A'+10);
                        }
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    utf8_from_cp(cp, &out);
                    break;
                }
                default: if (*p) { char c=*p; buf_add(&out,&c,1); } break;
            }
            if (*p) p++;
        } else {
            char c = *p; buf_add(&out, &c, 1); p++;
        }
    }
    char z = 0; buf_add(&out, &z, 1);
    return (char *)out.p;
}

/* ---------- WinHTTP multipart POST ---------- */
/* okOut (optional): set to 1 if a 2xx response was received, else 0. Return
 * value is the extracted transcription text (may be NULL/empty). A NULL return
 * with *okOut==0 means the request itself failed (network / non-2xx). */
static char *http_post_multipart(const wchar_t *host, const wchar_t *path,
                                 const wchar_t *extraHeaders,
                                 FormField *fields, int nfields,
                                 const BYTE *wav, size_t wavLen, int timeoutSec,
                                 int *okOut)
{
    if (okOut) *okOut = 0;
    Buf body = {0};
    for (int i = 0; i < nfields; i++) {
        if (!fields[i].value || !fields[i].value[0]) continue;
        buf_str(&body, "--" BOUNDARY "\r\n");
        buf_str(&body, "Content-Disposition: form-data; name=\"");
        buf_str(&body, fields[i].name);
        buf_str(&body, "\"\r\n\r\n");
        buf_str(&body, fields[i].value);
        buf_str(&body, "\r\n");
    }
    buf_str(&body, "--" BOUNDARY "\r\n");
    buf_str(&body, "Content-Disposition: form-data; name=\"file\"; filename=\"rec.wav\"\r\n");
    buf_str(&body, "Content-Type: audio/wav\r\n\r\n");
    buf_add(&body, wav, wavLen);
    buf_str(&body, "\r\n--" BOUNDARY "--\r\n");

    char *result = NULL;
    HINTERNET hs = WinHttpOpen(L"xhisper/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hs) { free(body.p); return NULL; }
    DWORD ms = (DWORD)timeoutSec * 1000;
    WinHttpSetTimeouts(hs, ms, ms, ms, ms);
    HINTERNET hc = WinHttpConnect(hs, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hc) { WinHttpCloseHandle(hs); free(body.p); return NULL; }
    HINTERNET hr = WinHttpOpenRequest(hc, L"POST", path, NULL, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hr) { WinHttpCloseHandle(hc); WinHttpCloseHandle(hs); free(body.p); return NULL; }

    wchar_t ctype[128];
    swprintf_s(ctype, 128, L"Content-Type: multipart/form-data; boundary=%S", BOUNDARY);
    WinHttpAddRequestHeaders(hr, ctype, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
    if (extraHeaders && extraHeaders[0])
        WinHttpAddRequestHeaders(hr, extraHeaders, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);

    BOOL ok = WinHttpSendRequest(hr, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 body.p, (DWORD)body.len, (DWORD)body.len, 0);
    if (ok) ok = WinHttpReceiveResponse(hr, NULL);

    if (ok) {
        DWORD code = 0, sz = sizeof(code);
        WinHttpQueryHeaders(hr, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
        Buf resp = {0};
        DWORD avail = 0;
        do {
            avail = 0;
            if (!WinHttpQueryDataAvailable(hr, &avail)) break;
            if (!avail) break;
            char *tmp = (char *)malloc(avail);
            if (!tmp) break;
            DWORD got = 0;
            if (WinHttpReadData(hr, tmp, avail, &got) && got)
                buf_add(&resp, tmp, got);
            free(tmp);
        } while (avail > 0);
        char z = 0; buf_add(&resp, &z, 1);

        if (code >= 200 && code < 300) {
            if (okOut) *okOut = 1;
            result = json_extract_text((char *)resp.p);
        } else {
            xh_log("transcribe: HTTP %lu body=%.400s", code, resp.p ? (char*)resp.p : "");
        }
        free(resp.p);
    } else {
        xh_log("transcribe: send/recv failed err=%lu", GetLastError());
    }

    WinHttpCloseHandle(hr);
    WinHttpCloseHandle(hc);
    WinHttpCloseHandle(hs);
    free(body.p);
    return result;
}

/* Transcribe one PCM range via the configured backend using the given
 * ElevenLabs key (ignored for groq). *ok set to request success. Caller frees. */
static char *transcribe_pcm(const int16_t *pcm, size_t count, int rate,
                            const char *elKey, int *ok)
{
    if (ok) *ok = 0;
    size_t wavLen = 0;
    BYTE *wav = build_wav(pcm, count, rate, &wavLen);
    if (!wav) return NULL;

    char *text = NULL;
    if (_wcsicmp(g_app.cfg.backend, L"groq") == 0) {
        wchar_t hdr[512];
        swprintf_s(hdr, 512, L"Authorization: Bearer %S", g_app.cfg.groq_key);
        FormField f[1] = { { "model", "whisper-large-v3-turbo" } };
        text = http_post_multipart(L"api.groq.com", L"/openai/v1/audio/transcriptions",
                                   hdr, f, 1, wav, wavLen, g_app.cfg.transcribe_timeout, ok);
    } else {
        wchar_t hdr[512];
        swprintf_s(hdr, 512, L"xi-api-key: %S", elKey ? elKey : "");
        char lang[16] = {0};
        WideCharToMultiByte(CP_UTF8, 0, g_app.cfg.elevenlabs_language, -1, lang, sizeof(lang), NULL, NULL);
        FormField f[2] = { { "model_id", "scribe_v2" }, { "language_code", lang } };
        int nf = lang[0] ? 2 : 1;
        text = http_post_multipart(L"api.elevenlabs.io", L"/v1/speech-to-text",
                                   hdr, f, nf, wav, wavLen, g_app.cfg.transcribe_timeout, ok);
    }
    free(wav);
    return text;
}

/* ---------- parallel chunking ---------- */
typedef struct {
    const int16_t *pcm; size_t start, count; int rate;
    const char *elKey; char *text; int ok;
} ChunkJob;

static DWORD WINAPI chunk_thread(LPVOID param)
{
    ChunkJob *j = (ChunkJob *)param;
    j->text = transcribe_pcm(j->pcm + j->start, j->count, j->rate, j->elKey, &j->ok);
    return 0;
}

/* Transcribe the whole recording with one key. *ok = 1 if any request succeeded. */
static char *transcribe_full(const int16_t *pcm, size_t count, int rate,
                             const char *elKey, int *ok)
{
    if (ok) *ok = 0;
    int thr = g_app.cfg.chunk_threshold;
    size_t chunkSamples = (thr > 0) ? (size_t)thr * rate : 0;

    if (chunkSamples == 0 || count <= chunkSamples) {
        return transcribe_pcm(pcm, count, rate, elKey, ok);
    }

    size_t nchunks = (count + chunkSamples - 1) / chunkSamples;
    if (nchunks > 64) nchunks = 64; /* sanity cap */
    ChunkJob *jobs = (ChunkJob *)calloc(nchunks, sizeof(ChunkJob));
    HANDLE *threads = (HANDLE *)calloc(nchunks, sizeof(HANDLE));
    if (!jobs || !threads) { free(jobs); free(threads); return transcribe_pcm(pcm, count, rate, elKey, ok); }

    for (size_t i = 0; i < nchunks; i++) {
        size_t start = i * chunkSamples;
        size_t cnt = (start + chunkSamples <= count) ? chunkSamples : (count - start);
        jobs[i].pcm = pcm; jobs[i].start = start; jobs[i].count = cnt; jobs[i].rate = rate;
        jobs[i].elKey = elKey;
        threads[i] = CreateThread(NULL, 0, chunk_thread, &jobs[i], 0, NULL);
        if (!threads[i]) { chunk_thread(&jobs[i]); } /* fallback: run inline */
    }
    for (size_t i = 0; i < nchunks; i++)
        if (threads[i]) { WaitForSingleObject(threads[i], INFINITE); CloseHandle(threads[i]); }

    Buf out = {0};
    int anyOk = 0;
    for (size_t i = 0; i < nchunks; i++) {
        if (jobs[i].ok) anyOk = 1;
        if (jobs[i].text && jobs[i].text[0]) {
            if (out.len) buf_str(&out, " ");
            buf_str(&out, jobs[i].text);
        }
        free(jobs[i].text);
    }
    if (ok) *ok = anyOk;
    char z = 0; buf_add(&out, &z, 1);
    free(jobs); free(threads);
    xh_log("transcribe: %zu chunks combined", nchunks);
    return (char *)out.p;
}

static void save_last(const char *utf8)
{
    HANDLE h = CreateFileW(g_app.lastTextFile, GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    WriteFile(h, utf8, (DWORD)strlen(utf8), &wrote, NULL);
    CloseHandle(h);
}

/* ---------- ElevenLabs key failover ---------- */
void keystate_load(void)
{
    g_app.el_active = 0;
    HANDLE h = CreateFileW(g_app.keyStateFile, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    char c = 0; DWORD got = 0;
    if (ReadFile(h, &c, 1, &got, NULL) && got == 1 && c == '1')
        InterlockedExchange(&g_app.el_active, 1);
    CloseHandle(h);
}

static void keystate_save(int idx)
{
    HANDLE h = CreateFileW(g_app.keyStateFile, GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    char c = idx ? '1' : '0'; DWORD wrote = 0;
    WriteFile(h, &c, 1, &wrote, NULL);
    CloseHandle(h);
}

/* Run transcription with ElevenLabs key failover. If the active key's request
 * fails and a secondary key exists, flip the active key (persisted) and retry
 * once with the other; the other stays primary until it fails in turn. */
static char *transcribe_dispatch(const int16_t *pcm, size_t count, int rate)
{
    if (_wcsicmp(g_app.cfg.backend, L"groq") == 0) {
        int ok = 0;
        return transcribe_full(pcm, count, rate, NULL, &ok);
    }

    const char *keys[2] = { g_app.cfg.elevenlabs_key, g_app.cfg.elevenlabs_key2 };
    int active = (int)InterlockedCompareExchange(&g_app.el_active, 0, 0);
    if (active != 0 && active != 1) active = 0;
    /* If the active slot is empty but the other isn't, use the other. */
    if (!keys[active][0] && keys[1 - active][0]) active = 1 - active;

    int haveSecond = keys[1 - active][0] != 0;

    int ok = 0;
    char *text = transcribe_full(pcm, count, rate, keys[active], &ok);
    if (ok || !haveSecond) {
        if (!ok) xh_log("transcribe: key %d failed, no other key to try", active + 1);
        return text;
    }

    /* Active key failed and a secondary exists: switch and retry. */
    free(text);
    int other = 1 - active;
    InterlockedExchange(&g_app.el_active, other);
    keystate_save(other);
    xh_log("transcribe: key %d failed -> switched to key %d (now primary)", active + 1, other + 1);

    int ok2 = 0;
    char *text2 = transcribe_full(pcm, count, rate, keys[other], &ok2);
    if (!ok2) xh_log("transcribe: key %d also failed", other + 1);
    return text2;
}

static double pcm_peak_dbfs(const int16_t *pcm, size_t count)
{
    int mx = 0;
    for (size_t i = 0; i < count; i++) {
        int a = pcm[i] < 0 ? -pcm[i] : pcm[i];
        if (a > mx) mx = a;
    }
    if (mx <= 0) return -120.0;
    double db = 20.0 * log10((double)mx / 32768.0);
    return db > 0 ? 0 : db;
}

static int have_key(void)
{
    if (_wcsicmp(g_app.cfg.backend, L"groq") == 0) return g_app.cfg.groq_key[0] != 0;
    return g_app.cfg.elevenlabs_key[0] != 0 || g_app.cfg.elevenlabs_key2[0] != 0;
}

/* Core: transcribe the given PCM and paste it. applySilence gates on silence
 * (live path); retry passes 0 so an explicit retry always runs. */
static void process_pcm_and_type(const int16_t *pcm, size_t count, int rate, int applySilence)
{
    if (!pcm || count == 0) { xh_log("transcribe: empty recording"); ui_signal_empty(); return; }
    if (!have_key()) { xh_log("transcribe: no API key configured"); return; }

    double dbfs = pcm_peak_dbfs(pcm, count);
    if (applySilence && dbfs < g_app.cfg.silence_threshold_db) {
        xh_log("transcribe: silence (%.1f dBFS < %.1f), skipping", dbfs, g_app.cfg.silence_threshold_db);
        ui_signal_empty();
        return;
    }

    app_set_state(ST_TRANSCRIBING);
    xh_log("transcribe: %.1f s of audio (%.1f dBFS)", (double)count / (double)rate, dbfs);

    char *text = transcribe_dispatch(pcm, count, rate);
    char *s = text;
    if (s) {
        while (*s==' '||*s=='\t'||*s=='\n'||*s=='\r') s++;
        size_t l = strlen(s);
        while (l && (s[l-1]==' '||s[l-1]=='\t'||s[l-1]=='\n'||s[l-1]=='\r')) s[--l]=0;
    }
    if (!s || !s[0]) { free(text); xh_log("transcribe: no text"); ui_signal_empty(); return; }

    save_last(s);
    if (g_app.cfg.post_transcribe_delay_ms > 0) Sleep(g_app.cfg.post_transcribe_delay_ms);
    typing_type_utf8(s);
    xh_log("transcribe: typed %zu bytes", strlen(s));
    free(text);
}

/* Persist the finalized recording so "Retry last recording" can re-run it. */
static void save_last_wav(const int16_t *pcm, size_t count, int rate)
{
    size_t len = 0;
    BYTE *w = build_wav(pcm, count, rate, &len);
    if (!w) return;
    HANDLE h = CreateFileW(g_app.wavPath, GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0; WriteFile(h, w, (DWORD)len, &wrote, NULL); CloseHandle(h);
    }
    free(w);
}

/* Load our own 16-bit mono WAV back into PCM. */
static int load_last_wav(int16_t **outPcm, size_t *outCount, int *outRate)
{
    *outPcm = NULL; *outCount = 0; *outRate = 16000;
    HANDLE h = CreateFileW(g_app.wavPath, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE || sz < 44) { CloseHandle(h); return 0; }
    BYTE *buf = (BYTE *)malloc(sz);
    if (!buf) { CloseHandle(h); return 0; }
    DWORD got = 0, off = 0;
    while (off < sz && ReadFile(h, buf + off, sz - off, &got, NULL) && got) off += got;
    CloseHandle(h);
    if (memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) { free(buf); return 0; }
    uint32_t rate = 0, dataSz = 0;
    memcpy(&rate, buf + 24, 4);
    memcpy(&dataSz, buf + 40, 4);
    if ((size_t)44 + dataSz > sz) dataSz = sz - 44;
    size_t cnt = dataSz / sizeof(int16_t);
    int16_t *pcm = (int16_t *)malloc(cnt * sizeof(int16_t));
    if (!pcm) { free(buf); return 0; }
    memcpy(pcm, buf + 44, cnt * sizeof(int16_t));
    free(buf);
    *outPcm = pcm; *outCount = cnt; *outRate = rate ? (int)rate : 16000;
    return 1;
}

void transcribe_and_type(void)
{
    const int16_t *pcm = audio_pcm();
    size_t count = audio_pcm_count();
    int rate = audio_rate();
    if (pcm && count) save_last_wav(pcm, count, rate);
    process_pcm_and_type(pcm, count, rate, 1);
}

static DWORD WINAPI retry_worker(LPVOID param)
{
    (void)param;
    int16_t *pcm = NULL; size_t count = 0; int rate = 16000;
    if (load_last_wav(&pcm, &count, &rate))
        process_pcm_and_type(pcm, count, rate, 0); /* explicit retry: no silence gate */
    else
        xh_log("retry: no last recording");
    free(pcm);
    app_set_state(ST_IDLE);
    return 0;
}

void transcribe_retry_last(void)
{
    if ((int)InterlockedCompareExchange(&g_app.state, 0, 0) != ST_IDLE) {
        xh_log("retry: busy, ignored");
        return;
    }
    HANDLE t = CreateThread(NULL, 0, retry_worker, NULL, 0, NULL);
    if (t) CloseHandle(t);
}

/* Last transcription text (UTF-8). Caller frees. NULL if none. */
char *transcribe_read_last_text(void)
{
    HANDLE h = CreateFileW(g_app.lastTextFile, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    DWORD sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE || sz == 0) { CloseHandle(h); return NULL; }
    char *buf = (char *)malloc(sz + 1);
    if (!buf) { CloseHandle(h); return NULL; }
    DWORD got = 0, off = 0;
    while (off < sz && ReadFile(h, buf + off, sz - off, &got, NULL) && got) off += got;
    buf[off] = 0;
    CloseHandle(h);
    return buf;
}

/* Size of the last recording in KB, or -1 if none. */
int transcribe_last_wav_kb(void)
{
    HANDLE h = CreateFileW(g_app.wavPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    DWORD sz = GetFileSize(h, NULL);
    CloseHandle(h);
    if (sz == INVALID_FILE_SIZE) return -1;
    return (int)(sz / 1024);
}
