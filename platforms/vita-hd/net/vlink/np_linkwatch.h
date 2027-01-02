// The Wi-Fi link watch's decision (vlink_vita.cpp, once a second): when is a lost Wi-Fi connection the end of the session?
//   * outside a match: two looks in a row that are not connected (as before).
//   * in a running match: only after kMatchGraceUs. Lockstep simply waits meanwhile and carries on when the Wi-Fi is back with the
//     same address; nothing on the wire differs. The limit stays below what the other console waits for a silent partner (online
//     25 s, PunchConfig::lostMs; Same Wi-Fi 30 s, HdnetConfig::reconnect_ms; 1.0 to 1.3 alike) and below the service's 20 s.
// No system calls: net/tests/linkwatch_test.cpp runs it on a computer.
#pragma once
#include <stdint.h>

namespace VlinkWatch {

const uint64_t kMatchGraceUs = 15000000ull;

struct WifiWatch {
    int strikes = 0;
    uint64_t downSince = 0;

    void Reset() { strikes = 0; downSince = 0; }
    // One look. true = declare the link lost now (the caller reports it once).
    bool Look(bool connected, bool inMatch, uint64_t nowUs) {
        if (connected) {
            Reset();
            return false;
        }
        if (!strikes) downSince = nowUs;
        if (strikes < 1000) ++strikes;
        return strikes >= 2 && (!inMatch || nowUs - downSince >= kMatchGraceUs);
    }
    // Milliseconds left of the grace, or -1 while the Wi-Fi is connected.
    int GraceLeftMs(uint64_t nowUs) const {
        if (!strikes) return -1;
        const uint64_t gone = nowUs - downSince;
        return gone >= kMatchGraceUs ? 0 : int((kMatchGraceUs - gone) / 1000u);
    }
};

// After the Wi-Fi came back during a match: did the socket survive it? Armed only then; a socket that hears the others and sends without
// errors is never touched. true = close and reopen it now (same local port, same keys and addresses: nothing new goes on the wire).
const uint64_t kDeafUs = 2000000ull, kRetryUs = 1000000ull, kSettleUs = 300000ull, kCheckUs = 30000000ull;

struct SocketCheck {
    bool armed = false;
    uint64_t since = 0, lastOpen = 0;
    unsigned errors = 0, heard = 0;

    // heardCount / errorCount: running totals of datagrams received from the others and of failed sends / receives
    void Arm(uint64_t nowUs, unsigned heardCount, unsigned errorCount) {
        armed = true;
        since = lastOpen = nowUs;
        heard = heardCount;
        errors = errorCount;
    }
    bool Step(uint64_t nowUs, unsigned heardCount, unsigned errorCount, bool open) {
        if (!armed) return false;
        const bool failed = errorCount != errors || !open;
        if (!failed && nowUs - since >= kSettleUs && heardCount != heard) armed = false;
        if (armed && open && nowUs - since >= kCheckUs) armed = false;
        if (!armed || nowUs - lastOpen < (failed ? kRetryUs : kDeafUs)) return false;
        if (!failed && heardCount != heard) return false;
        lastOpen = nowUs;
        errors = errorCount;
        heard = heardCount;
        return true;
    }
};

}  // namespace VlinkWatch
