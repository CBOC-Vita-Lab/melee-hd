/* The vendored net stack logs its hardware facts through port_log_summary (weak in np_log.h): route them to the game's log (pc_log_line), which on the
 * Vita ends up in the log file next to the other platform lines. */
#include <stdarg.h>
#include <stdio.h>

extern "C" void pc_log_line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

extern "C" __attribute__((weak)) void port_log_summary(const char* fmt, ...) {
    char b[320];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    pc_log_line("[net] %s", b);
}
