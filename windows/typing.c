#include "typing.h"
#include <stdlib.h>
#include <string.h>

static void send_unicode_unit(WORD unit)
{
    INPUT in[2];
    memset(in, 0, sizeof(in));
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wScan = unit;
    in[0].ki.dwFlags = KEYEVENTF_UNICODE;
    in[1] = in[0];
    in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

static void send_vk(WORD vk)
{
    INPUT in[2];
    memset(in, 0, sizeof(in));
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = vk;
    in[1] = in[0];
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

static void type_unicode(const wchar_t *w, int delayMs)
{
    for (const wchar_t *p = w; *p; p++) {
        wchar_t c = *p;
        if (c == L'\r') continue;
        if (c == L'\n') { send_vk(VK_RETURN); }
        else            { send_unicode_unit((WORD)c); }
        if (delayMs > 0) Sleep(delayMs);
    }
}

static int paste_via_clipboard(const wchar_t *w)
{
    size_t chars = wcslen(w) + 1;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, chars * sizeof(wchar_t));
    if (!hg) return 0;
    void *dst = GlobalLock(hg);
    if (!dst) { GlobalFree(hg); return 0; }
    memcpy(dst, w, chars * sizeof(wchar_t));
    GlobalUnlock(hg);

    /* OpenClipboard can fail transiently if another app holds it; retry. */
    int opened = 0;
    for (int i = 0; i < 10; i++) {
        if (OpenClipboard(NULL)) { opened = 1; break; }
        Sleep(15);
    }
    if (!opened) { GlobalFree(hg); return 0; }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, hg)) { CloseClipboard(); GlobalFree(hg); return 0; }
    CloseClipboard(); /* clipboard owns hg now */

    Sleep(30); /* let the clipboard settle before pasting */

    /* Ctrl down, V down, V up, Ctrl up */
    INPUT in[4];
    memset(in, 0, sizeof(in));
    in[0].type = INPUT_KEYBOARD; in[0].ki.wVk = VK_CONTROL;
    in[1].type = INPUT_KEYBOARD; in[1].ki.wVk = 'V';
    in[2].type = INPUT_KEYBOARD; in[2].ki.wVk = 'V'; in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].type = INPUT_KEYBOARD; in[3].ki.wVk = VK_CONTROL; in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, in, sizeof(INPUT));
    return 1;
}

/* Force-release any modifier keys so injected text isn't turned into chords
 * (e.g. if the user is still holding a modifier when typing begins). */
static void release_modifiers(void)
{
    WORD keys[] = { VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU,
                    VK_LSHIFT, VK_RSHIFT, VK_LWIN, VK_RWIN };
    INPUT in[8];
    memset(in, 0, sizeof(in));
    for (int i = 0; i < 8; i++) {
        in[i].type = INPUT_KEYBOARD;
        in[i].ki.wVk = keys[i];
        in[i].ki.dwFlags = KEYEVENTF_KEYUP;
    }
    SendInput(8, in, sizeof(INPUT));
}

void typing_type_utf8(const char *utf8)
{
    if (!utf8 || !utf8[0]) return;
    wchar_t *w = utf8_to_wide(utf8);
    if (!w) return;

    release_modifiers();

    if (g_app.cfg.typing_paste) {
        if (!paste_via_clipboard(w))
            type_unicode(w, g_app.cfg.type_char_delay_ms);
    } else {
        type_unicode(w, g_app.cfg.type_char_delay_ms);
    }
    free(w);
}
