#define COBJMACROS
#include "audio.h"
#include "ui.h"
#include "transcribe.h"
/* GUIDs are instantiated in guids.c; referenced as extern here. */
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmreg.h>
#include <math.h>

/* Defined in guids.c (see note there about Core Audio GUIDs under C). */
extern const GUID XH_SUBTYPE_IEEE_FLOAT;
#include <stdlib.h>
#include <string.h>

#define OUT_RATE 16000

/* accumulation of mono float samples at the device rate */
static float  *g_mono = NULL;
static size_t  g_monoCount = 0, g_monoCap = 0;
static int     g_inRate = 48000;
static float   g_peak = 0.0f;

/* finalized 16 kHz mono int16 */
static int16_t *g_pcm = NULL;
static size_t   g_pcmCount = 0;

const int16_t *audio_pcm(void)      { return g_pcm; }
size_t         audio_pcm_count(void){ return g_pcmCount; }
int            audio_rate(void)     { return OUT_RATE; }

double audio_peak_dbfs(void)
{
    if (g_peak <= 0.0000001f) return -120.0;
    double db = 20.0 * log10((double)g_peak);
    if (db > 0) db = 0;
    return db;
}

static void mono_append(float v)
{
    if (g_monoCount >= g_monoCap) {
        size_t nc = g_monoCap ? g_monoCap * 2 : (1 << 18);
        float *nb = (float *)realloc(g_mono, nc * sizeof(float));
        if (!nb) return;
        g_mono = nb; g_monoCap = nc;
    }
    g_mono[g_monoCount++] = v;
    float a = v < 0 ? -v : v;
    if (a > g_peak) g_peak = a;
}

/* Convert one interleaved input frame to a mono float sample. */
static float frame_to_mono(const BYTE *p, WORD channels, WORD bits, int isFloat)
{
    double sum = 0.0;
    for (WORD c = 0; c < channels; c++) {
        double s = 0.0;
        if (isFloat && bits == 32) {
            s = ((const float *)p)[c];
        } else if (!isFloat && bits == 16) {
            s = ((const int16_t *)p)[c] / 32768.0;
        } else if (!isFloat && bits == 32) {
            s = ((const int32_t *)p)[c] / 2147483648.0;
        } else if (!isFloat && bits == 24) {
            const BYTE *q = p + c * 3;
            int32_t v = (q[0]) | (q[1] << 8) | (q[2] << 16);
            if (v & 0x800000) v |= ~0xFFFFFF;
            s = v / 8388608.0;
        }
        sum += s;
    }
    return (float)(sum / (channels ? channels : 1));
}

static int16_t clamp_i16(double v)
{
    if (v > 1.0) v = 1.0;
    if (v < -1.0) v = -1.0;
    return (int16_t)(v * 32767.0);
}

/* Resample the accumulated mono buffer to OUT_RATE int16.
 * Downsampling (the usual 48k/44.1k -> 16k case) uses window averaging, which
 * acts as an anti-aliasing low-pass filter - naive point/linear decimation
 * folds high frequencies back into the speech band and garbles recognition.
 * Upsampling (rare) falls back to linear interpolation. */
static void finalize_resample(void)
{
    free(g_pcm); g_pcm = NULL; g_pcmCount = 0;
    if (g_monoCount == 0 || g_inRate <= 0) return;

    if (g_inRate == OUT_RATE) {
        g_pcm = (int16_t *)malloc(g_monoCount * sizeof(int16_t));
        if (!g_pcm) return;
        for (size_t i = 0; i < g_monoCount; i++) g_pcm[i] = clamp_i16(g_mono[i]);
        g_pcmCount = g_monoCount;
        return;
    }

    double step = (double)g_inRate / (double)OUT_RATE; /* input samples per output sample */
    size_t outN = (size_t)((double)g_monoCount / step) + 1;
    g_pcm = (int16_t *)malloc(outN * sizeof(int16_t));
    if (!g_pcm) return;
    size_t w = 0;

    if (step > 1.0) {
        /* Downsample: average each input window -> box low-pass + decimate. */
        for (size_t i = 0; i < outN; i++) {
            double startf = (double)i * step;
            double endf = startf + step;
            size_t s = (size_t)startf;
            size_t e = (size_t)(endf + 0.5);
            if (e <= s) e = s + 1;
            if (s >= g_monoCount) break;
            if (e > g_monoCount) e = g_monoCount;
            double sum = 0.0;
            for (size_t k = s; k < e; k++) sum += g_mono[k];
            g_pcm[w++] = clamp_i16(sum / (double)(e - s));
        }
    } else {
        /* Upsample: linear interpolation. */
        for (size_t i = 0; i < outN; i++) {
            double srcPos = (double)i * step;
            size_t i0 = (size_t)srcPos;
            if (i0 >= g_monoCount) break;
            size_t i1 = (i0 + 1 < g_monoCount) ? i0 + 1 : i0;
            double frac = srcPos - (double)i0;
            g_pcm[w++] = clamp_i16(g_mono[i0] * (1.0 - frac) + g_mono[i1] * frac);
        }
    }
    g_pcmCount = w;
}

/* Best-effort device pick honoring cfg.recording_target substring. */
static IMMDevice *pick_device(IMMDeviceEnumerator *pEnum)
{
    IMMDevice *pDev = NULL;
    if (g_app.cfg.recording_target[0]) {
        IMMDeviceCollection *coll = NULL;
        if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(pEnum, eCapture,
                DEVICE_STATE_ACTIVE, &coll))) {
            UINT count = 0; IMMDeviceCollection_GetCount(coll, &count);
            for (UINT i = 0; i < count; i++) {
                IMMDevice *d = NULL;
                if (FAILED(IMMDeviceCollection_Item(coll, i, &d))) continue;
                IPropertyStore *ps = NULL;
                if (SUCCEEDED(IMMDevice_OpenPropertyStore(d, STGM_READ, &ps))) {
                    PROPVARIANT pv; PropVariantInit(&pv);
                    if (SUCCEEDED(IPropertyStore_GetValue(ps, &PKEY_Device_FriendlyName, &pv))
                        && pv.vt == VT_LPWSTR && pv.pwszVal) {
                        if (wcsstr(pv.pwszVal, g_app.cfg.recording_target)) {
                            pDev = d; d = NULL;
                        }
                    }
                    PropVariantClear(&pv);
                    IPropertyStore_Release(ps);
                }
                if (d) IMMDevice_Release(d);
                if (pDev) break;
            }
            IMMDeviceCollection_Release(coll);
        }
    }
    if (!pDev)
        IMMDeviceEnumerator_GetDefaultAudioEndpoint(pEnum, eCapture, eConsole, &pDev);
    return pDev;
}

static DWORD WINAPI audio_worker(LPVOID param)
{
    (void)param;
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    int comInit = SUCCEEDED(hr);

    g_monoCount = 0; g_peak = 0.0f;
    free(g_pcm); g_pcm = NULL; g_pcmCount = 0;

    IMMDeviceEnumerator *pEnum = NULL;
    IMMDevice *pDev = NULL;
    IAudioClient *pClient = NULL;
    IAudioCaptureClient *pCap = NULL;
    WAVEFORMATEX *pwfx = NULL;

    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                          &IID_IMMDeviceEnumerator, (void **)&pEnum);
    if (FAILED(hr)) { xh_log("audio: enumerator failed 0x%lx", hr); goto done; }

    pDev = pick_device(pEnum);
    if (!pDev) { xh_log("audio: no capture device"); goto done; }

    hr = IMMDevice_Activate(pDev, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&pClient);
    if (FAILED(hr)) { xh_log("audio: activate failed 0x%lx", hr); goto done; }

    hr = IAudioClient_GetMixFormat(pClient, &pwfx);
    if (FAILED(hr) || !pwfx) { xh_log("audio: mixformat failed 0x%lx", hr); goto done; }

    WORD channels = pwfx->nChannels;
    WORD bits = pwfx->wBitsPerSample;
    g_inRate = (int)pwfx->nSamplesPerSec;
    int isFloat = 0;
    if (pwfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) isFloat = 1;
    else if (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        WAVEFORMATEXTENSIBLE *ext = (WAVEFORMATEXTENSIBLE *)pwfx;
        if (IsEqualGUID(&ext->SubFormat, &XH_SUBTYPE_IEEE_FLOAT)) isFloat = 1;
    }
    WORD frameBytes = pwfx->nBlockAlign;

    REFERENCE_TIME hnsBuf = 10000000; /* 1s */
    hr = IAudioClient_Initialize(pClient, AUDCLNT_SHAREMODE_SHARED, 0,
                                 hnsBuf, 0, pwfx, NULL);
    if (FAILED(hr)) { xh_log("audio: init failed 0x%lx", hr); goto done; }

    hr = IAudioClient_GetService(pClient, &IID_IAudioCaptureClient, (void **)&pCap);
    if (FAILED(hr)) { xh_log("audio: getservice failed 0x%lx", hr); goto done; }

    hr = IAudioClient_Start(pClient);
    if (FAILED(hr)) { xh_log("audio: start failed 0x%lx", hr); goto done; }

    xh_log("audio: recording %d Hz %d ch %d bit float=%d", g_inRate, channels, bits, isFloat);

    DWORD lastLevel = GetTickCount();
    float meterPeak = 0.0f;

    while (!InterlockedCompareExchange(&g_app.audioStop, 0, 0)) {
        UINT32 packet = 0;
        hr = IAudioCaptureClient_GetNextPacketSize(pCap, &packet);
        if (FAILED(hr)) break;
        while (packet > 0) {
            BYTE *pData = NULL; UINT32 frames = 0; DWORD flags = 0;
            hr = IAudioCaptureClient_GetBuffer(pCap, &pData, &frames, &flags, NULL, NULL);
            if (FAILED(hr)) break;
            if (frames) {
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    for (UINT32 f = 0; f < frames; f++) mono_append(0.0f);
                } else {
                    for (UINT32 f = 0; f < frames; f++) {
                        float m = frame_to_mono(pData + (size_t)f * frameBytes, channels, bits, isFloat);
                        mono_append(m);
                        float a = m < 0 ? -m : m;
                        if (a > meterPeak) meterPeak = a;
                    }
                }
            }
            IAudioCaptureClient_ReleaseBuffer(pCap, frames);
            IAudioCaptureClient_GetNextPacketSize(pCap, &packet);
        }
        DWORD now = GetTickCount();
        if (now - lastLevel >= 60) {
            int lvl = (int)(sqrtf(meterPeak) * 100.0f);
            if (lvl > 100) lvl = 100;
            InterlockedExchange(&g_app.level, lvl);
            if (g_app.hwndMain) PostMessageW(g_app.hwndMain, WM_XH_LEVEL, (WPARAM)lvl, 0);
            meterPeak = 0.0f; lastLevel = now;
        }
        Sleep(8);
    }

    IAudioClient_Stop(pClient);

done:
    if (pCap) IAudioCaptureClient_Release(pCap);
    if (pwfx) CoTaskMemFree(pwfx);
    if (pClient) IAudioClient_Release(pClient);
    if (pDev) IMMDevice_Release(pDev);
    if (pEnum) IMMDeviceEnumerator_Release(pEnum);

    finalize_resample();
    free(g_mono); g_mono = NULL; g_monoCount = 0; g_monoCap = 0;

    if (comInit) CoUninitialize();

    /* Hand off: transcribe + type, then return to idle. */
    transcribe_and_type();
    app_set_state(ST_IDLE);
    InterlockedExchange(&g_app.level, 0);
    if (g_app.hwndMain) PostMessageW(g_app.hwndMain, WM_XH_LEVEL, 0, 0);
    return 0;
}

int audio_start(void)
{
    InterlockedExchange(&g_app.audioStop, 0);
    if (g_app.hAudioThread) { CloseHandle(g_app.hAudioThread); g_app.hAudioThread = NULL; }
    g_app.hAudioThread = CreateThread(NULL, 0, audio_worker, NULL, 0, NULL);
    return g_app.hAudioThread != NULL;
}

void audio_stop(void)
{
    InterlockedExchange(&g_app.audioStop, 1);
}
