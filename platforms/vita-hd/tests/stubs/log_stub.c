/* Host tests: the Vita log is not linked; options.c and friends log through these no-ops. */
#include <stdarg.h>
void melee_vita_log_start(void) {}
void melee_vita_log_info(const char* format, ...) { (void) format; }
void melee_vita_log_boot(const char* format, ...) { (void) format; }
void melee_vita_log_warn(const char* format, ...) { (void) format; }
void melee_vita_log_err(const char* format, ...) { (void) format; }
void melee_vita_log_flush(void) {}
void melee_vita_log_stop(void) {}

/* options.c (melee_options_apply) calls the widescreen hook; the unit tests have no widescreen.c */
void pc_widescreen_set_mode(int mode) { (void) mode; }
