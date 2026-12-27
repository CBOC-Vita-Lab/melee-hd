/* host stand-in for newlib's <sys/reent.h> (glibc has none): only what the platform layer names */
#pragma once
struct _reent { int _errno; };
struct _reent* __getreent(void);
