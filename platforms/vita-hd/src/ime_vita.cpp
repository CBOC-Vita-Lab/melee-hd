// SPDX-License-Identifier: Unlicense
// Melee HD: the Vita system keyboard (sceImeDialog) for the Online Hub's text entry (name, room name, lobby chat, codes).
//
// sceImeDialog is a common dialog: it is created and polled on the thread that presents (Core 1 BE when MELEE_VGX_THREADS != 0),
// while the game thread (Core 0) opens/polls it through hd_ime_open / hd_ime_poll. Cross-thread handoff uses atomic acquire/release
// on g_state and g_visible. AppUtil + CommonDialog config is guarded by a shared once/mutex helper (hd_vita_common_dialog_ensure_init)
// also used by vlink_vita_radio.cpp so neither thread races or double-initializes them.
#include <psp2/apputil.h>
#include <psp2/common_dialog.h>
#include <psp2/ime_dialog.h>
#include <psp2/kernel/error.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/system_param.h>
#include <psp2/sysmodule.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" {
#include "vita_log.h"
}

extern "C" {
int sceImeDialogInit(const SceImeDialogParam*) __attribute__((weak));
SceCommonDialogStatus sceImeDialogGetStatus(void) __attribute__((weak));
int sceImeDialogGetResult(SceImeDialogResult*) __attribute__((weak));
int sceImeDialogAbort(void) __attribute__((weak));
int sceImeDialogTerm(void) __attribute__((weak));
void melee_vita_pad_rearm_sampling(void) __attribute__((weak));
}

namespace {

constexpr unsigned kMaxChars = 100;
enum State : int { kIdle = 0, kRequested, kRunning, kAccepted, kCancelled, kFailed };
std::atomic<int> g_state{kIdle};
std::atomic<bool> g_visible{false};
std::atomic<bool> g_abort{false};
// Spinlock instead of std::mutex: hd_vita_common_dialog_ensure_init runs on sceKernelCreateThread (Core 1 renderer) without a pthread_t TLS block.
volatile int g_initLock = 0;
struct InitGuard {
    InitGuard() { while (__atomic_test_and_set(&g_initLock, __ATOMIC_ACQUIRE)) sceKernelDelayThread(50); }
    ~InitGuard() { __atomic_clear(&g_initLock, __ATOMIC_RELEASE); }
};
std::atomic<int> g_cdInitState{0};  // 0 = untried, 1 = ready, -1 = failed
int g_cdAppRc = 0x7FFFFFFF;
int g_cdCfgRc = 0x7FFFFFFF;
int g_cdLang = -1;
int g_cdEnter = -1;
bool g_latin = true;
unsigned g_maxChars = 12;
SceWChar16 g_title[48], g_initial[kMaxChars + 1], g_buffer[kMaxChars + 1];
char g_result[4 * kMaxChars + 1];
char g_user[32];

bool AppUtilRcOk(int rc) {
    const uint32_t u = static_cast<uint32_t>(rc);
    return rc >= 0 || u == static_cast<uint32_t>(SCE_APPUTIL_ERROR_BUSY);
}

bool CommonDialogRcOk(int rc) {
    const uint32_t u = static_cast<uint32_t>(rc);
    return rc >= 0 || u == static_cast<uint32_t>(SCE_COMMON_DIALOG_ERROR_BUSY);
}

void ToUtf16(const char* in, SceWChar16* out, size_t cap) {
    size_t n = 0;
    for (size_t i = 0; in && in[i] && n + 1 < cap;) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        if (c < 0x80) { out[n++] = c; ++i; }
        else if ((c & 0xE0) == 0xC0 && in[i + 1]) { out[n++] = SceWChar16(((c & 0x1F) << 6) | (in[i + 1] & 0x3F)); i += 2; }
        else if ((c & 0xF0) == 0xE0 && in[i + 1] && in[i + 2]) { out[n++] = SceWChar16(((c & 0x0F) << 12) | ((in[i + 1] & 0x3F) << 6) | (in[i + 2] & 0x3F)); i += 3; }
        else ++i;
    }
    out[n] = 0;
}
void ToUtf8(const SceWChar16* in, char* out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 4 < cap; ++i) {
        uint32_t c = in[i];
        if (c >= 0xD800 && c < 0xDC00 && in[i + 1] >= 0xDC00 && in[i + 1] < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (in[i + 1] - 0xDC00); ++i; }
        else if (c >= 0xD800 && c < 0xE000) { continue; }
        if (c < 0x80) out[o++] = char(c);
        else if (c < 0x800) { out[o++] = char(0xC0 | (c >> 6)); out[o++] = char(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out[o++] = char(0xE0 | (c >> 12)); out[o++] = char(0x80 | ((c >> 6) & 0x3F)); out[o++] = char(0x80 | (c & 0x3F)); }
        else { out[o++] = char(0xF0 | (c >> 18)); out[o++] = char(0x80 | ((c >> 12) & 0x3F)); out[o++] = char(0x80 | ((c >> 6) & 0x3F)); out[o++] = char(0x80 | (c & 0x3F)); }
    }
    out[o] = 0;
}

}  // namespace

extern "C" {

// Shared process-wide AppUtil + CommonDialog configuration, safe across Core 0 (IME / LAN) and Core 1 (NetCheck renderer).
int hd_vita_common_dialog_ensure_init(int* out_app_rc, int* out_cfg_rc, int* out_lang, int* out_enter) {
    int st = g_cdInitState.load(std::memory_order_acquire);
    if (st == 0) {
        InitGuard lock;
        st = g_cdInitState.load(std::memory_order_relaxed);
        if (st == 0) {
            SceAppUtilInitParam init{};
            SceAppUtilBootParam boot{};
            g_cdAppRc = sceAppUtilInit(&init, &boot);
            const bool appOk = AppUtilRcOk(g_cdAppRc);
            SceCommonDialogConfigParam config;
            sceCommonDialogConfigParamInit(&config);
            int lang = -1, enter = -1;
            if (appOk) {
                if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang) >= 0) config.language = static_cast<SceSystemParamLang>(lang);
                if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &enter) >= 0) config.enterButtonAssign = static_cast<SceSystemParamEnterButtonAssign>(enter);
                sceAppUtilSystemParamGetString(SCE_SYSTEM_PARAM_ID_USERNAME, reinterpret_cast<SceChar8*>(g_user), sizeof g_user);
                g_user[sizeof(g_user) - 1] = 0;
            }
            g_cdLang = lang;
            g_cdEnter = enter;
            g_cdCfgRc = sceCommonDialogSetConfigParam(&config);
            if (!CommonDialogRcOk(g_cdCfgRc)) {
                sceCommonDialogConfigParamInit(&config);
                const int second = sceCommonDialogSetConfigParam(&config);
                if (CommonDialogRcOk(second)) g_cdCfgRc = second;
            }
            st = (appOk && CommonDialogRcOk(g_cdCfgRc)) ? 1 : -1;
            g_cdInitState.store(st, std::memory_order_release);
            melee_vita_log_info("[ime] appUtil 0x%08X commonDialog 0x%08X imeLinked=%d -> %s",
                                static_cast<unsigned>(g_cdAppRc), static_cast<unsigned>(g_cdCfgRc),
                                sceImeDialogInit != nullptr, (st > 0 && sceImeDialogInit != nullptr) ? "ready" : "unavailable");
        }
    }
    if (out_app_rc) *out_app_rc = g_cdAppRc;
    if (out_cfg_rc) *out_cfg_rc = g_cdCfgRc;
    if (out_lang) *out_lang = g_cdLang;
    if (out_enter) *out_enter = g_cdEnter;
    return st > 0 ? 1 : 0;
}

// The Vita user name (the console's own account name), or "" when unknown.  Only ever a suggestion.
const char* hd_ime_username(void) {
    hd_vita_common_dialog_ensure_init(nullptr, nullptr, nullptr, nullptr);
    return g_user;
}

int hd_ime_available(void) {
    return (hd_vita_common_dialog_ensure_init(nullptr, nullptr, nullptr, nullptr) && sceImeDialogInit != nullptr) ? 1 : 0;
}

int hd_ime_visible(void) {
    return g_visible.load(std::memory_order_acquire) ? 1 : 0;
}

// kind: 0 = a name or code (Latin keyboard), 1 = free text (the system's languages).
int hd_ime_open(const char* title, const char* initial, int maxChars, int kind) {
    const int st = g_state.load(std::memory_order_acquire);
    if (st == kRequested || st == kRunning) return -1;
    if (!hd_ime_available()) return -1;
    g_maxChars = maxChars < 1 ? 1u : (maxChars > int(kMaxChars) ? kMaxChars : unsigned(maxChars));
    g_latin = kind == 0;
    ToUtf16(initial, g_initial, g_maxChars + 1);
    ToUtf16(title, g_title, sizeof g_title / sizeof g_title[0]);
    g_result[0] = 0;
    g_abort.store(false, std::memory_order_release);
    g_state.store(kRequested, std::memory_order_release);
    return 0;
}

void hd_ime_abort(void) {
    const int st = g_state.load(std::memory_order_acquire);
    if (st == kRequested || st == kRunning) {
        g_abort.store(true, std::memory_order_release);
    } else if (st == kAccepted || st == kCancelled || st == kFailed) {
        g_abort.store(false, std::memory_order_release);
        g_state.store(kIdle, std::memory_order_release);
    }
}

// 0 = still open, 1 = accepted (text in out), -1 = cancelled or failed.
int hd_ime_poll(char* out, int cap) {
    switch (g_state.load(std::memory_order_acquire)) {
    case kRequested:
    case kRunning: return 0;
    case kAccepted:
        if (out && cap > 0) {
            const int n = std::snprintf(out, size_t(cap), "%s", g_result);
            if (n >= cap) {
                const size_t end = size_t(cap - 1);
                size_t pos = end;
                while (pos > 0 && (static_cast<unsigned char>(out[pos - 1]) & 0xC0) == 0x80) --pos;
                if (pos == 0) {
                    out[0] = 0;
                } else {
                    const unsigned char lead = static_cast<unsigned char>(out[pos - 1]);
                    size_t need = 1;
                    if ((lead & 0xE0) == 0xC0) need = 2;
                    else if ((lead & 0xF0) == 0xE0) need = 3;
                    else if ((lead & 0xF8) == 0xF0) need = 4;
                    else if (lead >= 0x80) need = 5;
                    if ((pos - 1) + need > end) out[pos - 1] = 0;
                }
            }
        }
        g_state.store(kIdle, std::memory_order_release);
        return 1;
    case kCancelled:
    case kFailed:
        g_state.store(kIdle, std::memory_order_release);
        if (out && cap > 0) out[0] = 0;
        return -1;
    default: return -1;
    }
}

// Called by the present, on the thread that swaps, once per swap right before vglSwapBuffers.  Runs the dialog's state machine and returns
// GL_TRUE (1) while the dialog is on screen: that is the argument of vglSwapBuffers.
int hd_ime_swap_mode(void) {
    const int cur = g_state.load(std::memory_order_acquire);
    if (cur == kRequested) {
        if (g_abort.exchange(false, std::memory_order_acq_rel)) {
            g_visible.store(false, std::memory_order_release);
            g_state.store(kIdle, std::memory_order_release);
            return 0;
        }
        static std::atomic<bool> loaded{false};
        if (!loaded.exchange(true, std::memory_order_acq_rel)) {
            if (sceSysmoduleIsLoaded(SCE_SYSMODULE_IME) != SCE_SYSMODULE_LOADED) {
                const int mrc = sceSysmoduleLoadModule(SCE_SYSMODULE_IME);
                if (mrc < 0 && sceSysmoduleIsLoaded(SCE_SYSMODULE_IME) != SCE_SYSMODULE_LOADED) {
                    melee_vita_log_info("[ime] SCE_SYSMODULE_IME load failed 0x%08X", static_cast<unsigned>(mrc));
                }
            }
        }
        SceImeDialogParam p;
        sceImeDialogParamInit(&p);
        if (g_latin) {
            p.supportedLanguages = SCE_IME_LANGUAGE_ENGLISH;
            p.languagesForced = SCE_TRUE;
            p.type = SCE_IME_TYPE_BASIC_LATIN;
            p.option = SCE_IME_OPTION_NO_ASSISTANCE;
        } else {
            p.type = SCE_IME_TYPE_DEFAULT;
        }
        p.title = g_title;
        p.maxTextLength = g_maxChars;
        p.initialText = g_initial;
        p.inputTextBuffer = g_buffer;
        std::memset(g_buffer, 0, sizeof g_buffer);
        const int rc = sceImeDialogInit(&p);
        if (rc < 0) {
            melee_vita_log_info("[ime] sceImeDialogInit failed 0x%08X", static_cast<unsigned>(rc));
            g_abort.store(false, std::memory_order_release);
            g_visible.store(false, std::memory_order_release);
            g_state.store(kFailed, std::memory_order_release);
            return 0;
        }
        g_visible.store(true, std::memory_order_release);
        g_state.store(kRunning, std::memory_order_release);
        return 1;
    }
    if (cur != kRunning) return 0;
    if (g_abort.load(std::memory_order_acquire)) {
        if (sceImeDialogAbort == nullptr || sceImeDialogAbort() >= 0) {
            g_abort.store(false, std::memory_order_release);
        }
    }
    const SceCommonDialogStatus st = sceImeDialogGetStatus();
    if (st == SCE_COMMON_DIALOG_STATUS_RUNNING) return 1;
    if (st == SCE_COMMON_DIALOG_STATUS_FINISHED) {
        SceImeDialogResult r;
        std::memset(&r, 0, sizeof r);
        const int rrc = sceImeDialogGetResult(&r);
        const bool entered = rrc >= 0 && r.button == SCE_IME_DIALOG_BUTTON_ENTER;
        if (entered) { g_buffer[g_maxChars] = 0; ToUtf8(g_buffer, g_result, sizeof g_result); }
        sceImeDialogTerm();
        if (melee_vita_pad_rearm_sampling) melee_vita_pad_rearm_sampling();
        g_abort.store(false, std::memory_order_release);
        g_visible.store(false, std::memory_order_release);
        g_state.store(entered ? kAccepted : kCancelled, std::memory_order_release);
        return 0;   // dialog is terminated: do not call sceCommonDialogUpdate after Term()
    }
    // Status NONE or negative error: tear down if needed so dialog doesn't leak BUSY and input never locks permanently.
    if (st != SCE_COMMON_DIALOG_STATUS_NONE) sceImeDialogTerm();
    if (melee_vita_pad_rearm_sampling) melee_vita_pad_rearm_sampling();
    g_abort.store(false, std::memory_order_release);
    g_visible.store(false, std::memory_order_release);   // gone without a result
    g_state.store(kFailed, std::memory_order_release);
    return 0;
}

}  // extern "C"
