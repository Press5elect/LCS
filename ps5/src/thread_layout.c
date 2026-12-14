/* Where the title's threads run: the game's main thread (the emulated CPU and its GL calls) on
 * core 0 with its second hardware thread left empty, the game's other threads off that core.
 * From Crux2's thread layout (ps5/frontend/ps5_thread_layout.cpp: the set at the size the console's
 * kernel keeps) and OGBox's (ps5/src/platform/ps5_priority.cpp: the guest CPU on processors 0-1,
 * not 0 alone, since 0.1.40; games "ran much faster" with nothing else on its core).
 * Crux2 by Press5elect; OGBox by Press5elect.
 * SPDX-FileCopyrightText: 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional term (GPL-3.0 section 7(b)): keep the attribution "Crux2 by Press5elect"; see NOTICE. */
#include "thread_layout.h"

#include <errno.h>
#include <stddef.h>
#include <sys/types.h>
#include <sys/param.h>
#include <sys/cpuset.h>

int lcs_pin_current(uint64_t mask)
{
   cpuset_t set;
   CPU_ZERO(&set);
   for (int c = 0; c < 64; c++)
      if ((mask >> c) & 1u)
         CPU_SET(c, &set);
   const size_t sizes[] = {8, 16, sizeof(set)};
   int error = ERANGE;
   for (unsigned i = 0; i < 3; i++) {
      error = cpuset_setaffinity(CPU_LEVEL_WHICH, CPU_WHICH_TID, -1, sizes[i], &set) == 0 ? 0 : errno;
      if (error != ERANGE)
         break;
   }
   return error;
}

void lcs_pin_other(void)
{
   (void)lcs_pin_current(LCS_OTHER_CPUS);
}
