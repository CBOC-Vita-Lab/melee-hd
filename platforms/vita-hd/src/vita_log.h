#pragma once

int melee_vita_log_start(void);
void melee_vita_log_boot(const char* format, ...);
void melee_vita_log_warn(const char* format, ...);
void melee_vita_log_err(const char* format, ...);
int melee_vita_debugger_wait(void);
void melee_vita_log_flush(void);
void melee_vita_log_stop(void);

#if defined(MELEE_VITA_RELEASE) && !defined(MELEE_VITA_RENDER_TRACE)
#ifndef MELEE_VITA_LOG_IMPL
static inline void melee_vita_log_info(const char* format, ...) { (void) format; }
#endif
#else
void melee_vita_log_info(const char* format, ...);
#endif
