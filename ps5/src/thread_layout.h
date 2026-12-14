/* Where the title's threads run (after Crux2's and OGBox's thread layout).
 * SPDX-FileCopyrightText: 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional term (GPL-3.0 section 7(b)): keep the attribution "Crux2 by Press5elect"; see NOTICE. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The title has logical processors 0-12; 2n and 2n+1 are one core's two hardware threads. */
#define LCS_GAME_CPUS 0x3ull     /* core 0, both its threads: the game's main thread alone */
#define LCS_OTHER_CPUS 0x1FFCull /* every other processor the title has */
/* Keeps the calling thread to `mask`: 0, or the error. */
int lcs_pin_current(uint64_t mask);
/* For threads::g_start_hook: the calling thread to LCS_OTHER_CPUS. */
void lcs_pin_other(void);
#ifdef __cplusplus
}
#endif
