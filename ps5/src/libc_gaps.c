/*
 * PS5_GTALCS - libc functions the console's modules don't export and the platform layer (SDK pin
 * 611893fc) doesn't give yet. Bound by tools/link-title.sh with --defsym and kept local, as the
 * platform layer's ps5_ names are, so the title exports nothing under libc's names. They belong
 * in PS5_PayloadSDK's platform layer; this file goes once the pin has them.
 *
 * Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
 */
#include <errno.h>
#include <limits.h>
#include <unistd.h>

/* libc++'s std::filesystem asks for path limits (OpenAL Soft uses std::filesystem). The console's
 * file systems are FreeBSD's: these are its limits.h values, not a query of the kernel. */
long lcs_pathconf(const char *path, int name) {
    if (!path) {
        errno = EFAULT;
        return -1;
    }
    switch (name) {
    case _PC_NAME_MAX: return NAME_MAX;
    case _PC_PATH_MAX: return PATH_MAX;
    default: errno = EINVAL; return -1;
    }
}

/* Mesa's C++ code reads _mesa_glapi_tls_Context, a thread_local defined in C, through the weak
 * C++ thread_local init hook _ZTH23_mesa_glapi_tls_Context. Nothing defines it (the C variable
 * has no dynamic initialiser), so it would stay a weak import no module exports, which the native
 * tool refuses. Bound here to nothing to do, which is what its absence means. */
void lcs_tls_init_none(void) {}
