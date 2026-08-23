#ifndef XHISPER_TYPING_H
#define XHISPER_TYPING_H

#include "common.h"

/* Type UTF-8 text at the current cursor (foreground window). Uses SendInput
 * Unicode by default, or clipboard Ctrl+V when cfg.typing_paste is set. */
void typing_type_utf8(const char *utf8);

#endif
