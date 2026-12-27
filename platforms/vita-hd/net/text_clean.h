/* Text that arrives from the online service or another console (names, chat, room titles, sentences) is shown by the game: only printable ASCII is kept.
 * A tab or line break becomes a space, every other byte (controls, DEL, bytes above 0x7E) is left out. Used by hdsvc.cpp and np_signal_http.cpp. */
#ifndef MLH_TEXT_CLEAN_H
#define MLH_TEXT_CLEAN_H

#include <stddef.h>

/* At most `len` bytes of src go into dst[cap], which always ends with a 0. Returns the length of the result. dst may be src. */
static inline size_t mlh_text_clean(char* dst, size_t cap, const char* src, size_t len) {
    size_t n = 0;
    if (!dst || !cap) return 0;
    for (size_t i = 0; src && i < len && src[i] && n + 1 < cap; i++) {
        unsigned char c = (unsigned char) src[i];
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
        if (c >= 0x20 && c <= 0x7E) dst[n++] = (char) c;
    }
    dst[n] = 0;
    return n;
}

#endif
