/* melee_host: what the platform's option store (platforms/vita-hd/src/options.c) needs from the Vita build: a log sink and the two flag reads the
 * generated pc_* stubs make (a flag is read through the option store, like the console build's pc_stubs.c). */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "vita_options.h"

void melee_vita_log_info(const char* format, ...)
{
    va_list ap;
    va_start(ap, format);
    fputs("[hd] ", stderr);
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* (hd/launch: options.c and vgx_hdtex.cpp also log at the boot and warning levels) */
void melee_vita_log_boot(const char* format, ...)
{
    va_list ap;
    va_start(ap, format);
    fputs("[hd] ", stderr);
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void melee_vita_log_warn(const char* format, ...)
{
    va_list ap;
    va_start(ap, format);
    fputs("[hd] WARNING ", stderr);
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* (1.0: options.c reports unreadable settings at the error level, and stops the log before a deliberate exit) */
void melee_vita_log_err(const char* format, ...)
{
    va_list ap;
    va_start(ap, format);
    fputs("[hd] ERROR ", stderr);
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
    va_end(ap);
}

void melee_vita_log_stop(void) { fflush(stderr); }

int hdset_host_flag(int which)
{
    return which == 0 ? melee_options_unlock_all_enabled() : melee_options_frozen_stadium_enabled();
}

/* Button layout stand-in for the host harness (no Vita pad here): the console's own mapping rules (pad_mapping.h) in memory, starting at the
 * device's default (MELEE_HOST_PSTV=1: a PS TV pad), and scripted presses for the page's "listen" state
 * (MELEE_HOST_REMAP_PRESS=<physical index>[,<index>...] answers each listen in turn after 30 calls; the last one repeats). */
#include <stdbool.h>
#include <stdlib.h>
#include <pc/hdset.h>
#include "pad_mapping.h"

static uint8_t s_hmap[MELEE_VITA_BUTTON_COUNT];
static bool s_hmap_ok;
static int s_listen_calls;

static uint8_t* host_map(void)
{
    if (!s_hmap_ok) { melee_vita_pad_mapping_defaults_for_device(s_hmap, hdset_is_pstv()); s_hmap_ok = true; }
    return s_hmap;
}
int melee_vita_pad_get_mapping(int phys)
{
    const int a = phys >= 0 && phys < MELEE_VITA_BUTTON_COUNT ? host_map()[phys] : MELEE_VITA_ACTION_UNBOUND;
    return a == MELEE_VITA_ACTION_UNBOUND ? -1 : a;
}
bool melee_vita_pad_set_all_mapping(const uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    if (!melee_vita_pad_mapping_valid(mapping)) return false;
    memcpy(host_map(), mapping, MELEE_VITA_BUTTON_COUNT);
    return true;
}
int hdset_map_get(int action)
{
    int p;
    for (p = 0; p < MELEE_VITA_BUTTON_COUNT; p++)
        if (host_map()[p] == action) return p;
    return -1;
}
bool hdset_map_assign(int action, int phys) { return melee_vita_pad_mapping_assign(host_map(), phys, action); }
void hdset_map_unbind(int action)
{
    const int p = hdset_map_get(action);
    if (p >= 0) (void) melee_vita_pad_mapping_clear(host_map(), p);
}
void hdset_map_reset(void) { melee_vita_pad_mapping_defaults_for_device(host_map(), hdset_is_pstv()); }
const char* hdset_map_phys_name(int phys)
{
    static const char* const n[14] = { "CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L", "R", "SELECT", "START", "L2", "R2", "L3", "R3", "REAR LEFT", "REAR RIGHT" };
    if (hdset_is_pstv() && (phys == 4 || phys == 5)) return phys == 4 ? "L1" : "R1";
    return phys >= 0 && phys < 14 ? n[phys] : "?";
}
bool hdset_rumble_capable(void) { return getenv("MELEE_HOST_RUMBLE") != NULL; }
/* Pause-screen entry: the host has no physical SELECT, so the scripted Z (the default SELECT mapping's action) stands in. */
extern unsigned long long gm_GetButtonsTriggered(int port);
bool hdset_pause_select_triggered(void)
{
    int p;
    for (p = 0; p < 4; p++)
        if (gm_GetButtonsTriggered(p) & 0x10ULL) return true;
    return false;
}

int hdset_map_listen(void)
{
    static const char* next;
    const char* e = getenv("MELEE_HOST_REMAP_PRESS");
    int v;
    if (++s_listen_calls < 30 || !e) return -1;
    s_listen_calls = 0;
    if (!next) next = e;
    v = atoi(next);
    if (strchr(next, ',')) next = strchr(next, ',') + 1;
    return v;
}
