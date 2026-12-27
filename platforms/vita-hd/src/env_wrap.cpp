// SPDX-License-Identifier: Unlicense
// envcache (GXV_ENVCACHE, default 1 when linked with the wraps below; from Galaxy 3.1.2, vita/vgx-game/env_wrap.cpp and vgx/include/port/env_cache.h):
// getenv answered from a table while the environment is unchanged.  newlib's getenv walks the whole environ array with strncmp (several hundred GXV_*
// names after config.txt) and takes the environment lock; Galaxy measured about 2 us a call on the Cortex-A9.  The table is exact (env_cache.h has the
// argument): it keeps the library's answer under the environment's generation, which setenv / unsetenv / putenv bump after they return.
//
// These are LINK WRAPPERS: they take effect only when the link line has
//     -Wl,--wrap=getenv -Wl,--wrap=setenv -Wl,--wrap=unsetenv -Wl,--wrap=putenv
// (run-hd-wt.sh: HD_LDEXTRA, added to its default wraps).  Without those flags this file is dead code and getenv is the library's, unchanged.
// They catch every reference in the link (the game's, vgx's, vitaGL's), but not calls made inside the C library (tzset reading TZ).
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "port/env_cache.h"

extern "C" {
char* __real_getenv(const char* name);
int __real_setenv(const char* name, const char* value, int overwrite);
int __real_unsetenv(const char* name);
int __real_putenv(char* string);
}

namespace {
struct RealGetenv {
    const char* operator()(const char* name) const { return __real_getenv(name); }
};
}  // namespace

extern "C" char* __wrap_getenv(const char* name) { return const_cast<char*>(port::envcache::Lookup(name, RealGetenv{})); }
extern "C" int __wrap_setenv(const char* name, const char* value, int overwrite) {
    const int r = __real_setenv(name, value, overwrite);
    port::envcache::NoteChange();
    return r;
}
extern "C" int __wrap_unsetenv(const char* name) {
    const int r = __real_unsetenv(name);
    port::envcache::NoteChange();
    return r;
}
extern "C" int __wrap_putenv(char* string) {
    const int r = __real_putenv(string);
    port::envcache::NoteChange();
    return r;
}

// The "envcache:" line for the platform log (called from melee_options_load once the config is in the environment).
extern "C" void melee_envcache_report(char* out, unsigned size) {
    const uint32_t gen = port::envcache::Generation();
    const bool on = port::envcache::Enabled(gen, RealGetenv{});
    std::snprintf(out, size, "envcache: GXV_ENVCACHE=%d (%s; generation %u, %u answers held)", on ? 1 : 0,
                  on ? "getenv answered from a table until the next setenv" : "getenv is the library's", gen, on ? port::envcache::LiveEntries() : 0u);
}
