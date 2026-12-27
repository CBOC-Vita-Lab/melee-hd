// vgx_prewarm.h - the match-start prewarm (GXV_PREWARM) and the hitch report (MELEE_HITCH, test builds).
//
// GXV_PREWARM (default 3; read at each match, so it can be a MELEE_AB arm): after the first tick of a match the game draws its first picture a few times behind the covered screen
// (src/melee/gm/gmprewarm.c).  Those pictures go through the whole renderer - texture decodes and uploads, display-list builds and their promotion to static
// buffers, program links, the shader patcher, render targets - and are not shown.  This file keeps what the renderer has to know about it: whether the picture
// being finished is one of them (the platform tags it at its display copy and drops it at the present).
//
// MELEE_HITCH (test builds; console default 1, 0 = off): "[HITCH]" lines in the ordinary log.  One for every picture that came more than one refresh after the
// one before it, with what the game thread, the front end and the back end did for it; the timeline of the match start; totals at +10 s, every 30 s and at the
// match's end (first-use work of the match's own pictures and of the prewarm pictures apart).  Host harness: 0 by default, 2 = one "[HITCHCSV]" line a picture.
// Threads: the game thread, the front end and the back end each write their own record of a picture (found by the picture's number); the display queue's thread
// only posts "picture N came G refreshes after the last one".  Nothing is printed on any of them: the console's log is written to the memory card by the thread
// that prints, so the watchdog's thread (every 2 s) puts it into words (melee_hitch_poll).
#pragma once
#include <cstdint>

namespace vgx::prewarm {

struct BeCost {
    double ms = 0, progMs = 0, shaderMs = 0, texMs = 0, bufMs = 0, sceneMs = 0, presentMs = 0, beginMs = 0, objMs = 0, compilerMs = 0, waitMs = 0;
    unsigned progs = 0, shaders = 0, texs = 0, bufs = 0, objs = 0, frees = 0, draws = 0;
    uint32_t texKiB = 0, bufKiB = 0;
};

#if defined(PORT_LOGGING) && !PORT_LOGGING   // (the player build: no report)
inline bool ReportOn() { return false; }
inline void FePicture(uint64_t) {}
inline void BeBegin(uint64_t) {}
inline void BePicture(uint64_t, const BeCost&) {}
inline void BeSwapped() {}
inline void PanelTook(uint32_t) {}
#else
extern int g_report;   // -1 not read yet
bool ReportSlow();
inline bool ReportOn() { return g_report > 0 || (g_report < 0 && ReportSlow()); }
void FePictureSlow(uint64_t frame);
void BePictureSlow(uint64_t frame, const BeCost& c);
void BeSwappedSlow();
void PanelTookSlow(uint32_t vcount);
extern uint64_t g_beFrame;
inline void FePicture(uint64_t frame) { if (__builtin_expect(ReportOn(), 0)) FePictureSlow(frame); }             // front end: the picture is complete
inline void BeBegin(uint64_t frame) { g_beFrame = frame; }                                                       // back end: the picture's execution starts
inline void BePicture(uint64_t frame, const BeCost& c) { if (__builtin_expect(ReportOn(), 0)) BePictureSlow(frame, c); }   // back end: it ended
inline void BeSwapped() { if (__builtin_expect(ReportOn(), 0)) BeSwappedSlow(); }                                // back end: the picture went into the display queue
inline void PanelTook(uint32_t vcount) { if (__builtin_expect(g_report > 0, 0)) PanelTookSlow(vcount); }         // display queue thread: the panel takes the next picture
#endif

} // namespace vgx::prewarm

namespace vgx {
struct TexObj;
// (vgx_texcache.cpp) the first bind of a texture without a draw; front end's thread.  tlutLoadBytes: what the game's GXLoadTlut loads (32 bytes for every 16 entries begun)
void PrewarmTexture(const TexObj& o, const uint8_t* tlut, uint32_t tlutFmt, uint32_t tlutLoadBytes);
}

extern "C" {
int melee_prewarm_mode(void);              // GXV_PREWARM: 1 prewarm pictures + 2 match text + 4 effects and items (gmprewarm.c); default 3, 0 off
void melee_prewarm_hold(int on);           // game thread: the pictures finished from here on are prewarm pictures (drawn, not shown)
int melee_prewarm_holding(void);           // game thread (the display copy's tag)
// the report's game side (no-ops with MELEE_HITCH off)
void melee_hitch_mark(const char* what);   // a point of the match start's timeline (a string constant)
void melee_hitch_scene(int in_match);      // a scene's loop starts (1: a match) or ends (0)
void melee_hitch_game(int phase);          // 0: the picture's ticks begin, 1: its draw walk begins, 2: its draw walk ended, 3: one more tick
void melee_hitch_copy(void);               // the display copy is being written: the picture's number moves on
void melee_hitch_poll(void);               // the report's own thread (watchdog.c)
}
