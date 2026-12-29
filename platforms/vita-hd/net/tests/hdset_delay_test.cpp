/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Permanent regression test for HD Settings <-> Online Settings Input Delay persistence,
 * cold-start online.dat account preservation, cancel/flush semantics, unreadable-card safety,
 * simulated restart sync, and offline-only no-spurious-online.dat behavior.
 * Links hdset.c + options.c + hdsvc.cpp (included here to inspect g_inited / g_acct directly). */
#include "../hdsvc.cpp"

extern "C" {
#include "pc/hdset.h"
#include "../src/vita_options.h"
}

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <functional>

#ifndef TEST_HD_ROOT
#error "TEST_HD_ROOT must be defined to match options.c MELEE_HD_ROOT"
#endif

static std::string g_root = TEST_HD_ROOT;
static std::string g_online_dir = std::string(TEST_HD_ROOT) + "/online";
static int g_refuse = 0; /* bit 0: online.dat, bit 1: .bak, bit 2: .tmp */
static int g_fail = 0;
static int g_live_manual_delay = -1;

extern "C" int melee_vita_test_read_fail(const char* p) {
    std::string s(p);
    auto ends = [&](const char* e) {
        size_t n = strlen(e);
        return s.size() >= n && s.compare(s.size() - n, n, e) == 0;
    };
    return (ends("online.dat") && (g_refuse & 1)) ||
           (ends("online.dat.bak") && (g_refuse & 2)) ||
           (ends("online.dat.tmp") && (g_refuse & 4));
}
extern "C" void pc_log_line(const char*, ...) {}
extern "C" bool hdset_rumble_capable(void) { return false; }
extern "C" void pc_net_set_manual_delay(int frames) { g_live_manual_delay = frames; }

#define CHECK(c, w) do { if (!(c)) { ++g_fail; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, w); } } while (0)

static const std::string kToken(43, 'k');
static const char* kBase = "http://127.0.0.1:1";

static std::string synth_acct(int delay) {
    return "{\"token\":\"" + kToken + "\",\"name\":\"SynthP1\",\"code\":\"SYN#123\","
           "\"base\":\"" + std::string(kBase) + "\",\"region\":4,\"relay\":true,"
           "\"delay\":" + std::to_string(delay) + ",\"hud\":true,\"rep\":true}";
}

static bool file_exists(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

static std::string rd_file(const std::string& p) {
    std::string s;
    if (FILE* f = fopen(p.c_str(), "rb")) {
        char b[4096];
        size_t k;
        while ((k = fread(b, 1, sizeof b, f)) > 0) s.append(b, k);
        fclose(f);
    }
    return s;
}

static void wr_file(const std::string& p, const std::string& s) {
    FILE* f = fopen(p.c_str(), "wb");
    if (f) {
        fwrite(s.data(), 1, s.size(), f);
        fclose(f);
    }
}

static void clean_dir() {
    mkdir(g_root.c_str(), 0755);
    mkdir(g_online_dir.c_str(), 0755);
    for (const char* f : { "settings.bin", "settings.bin.bak", "settings.bin.tmp", "config.txt" }) {
        unlink((g_root + "/" + f).c_str());
    }
    for (const char* f : { "online.dat", "online.dat.bak", "online.dat.tmp", "online.dat.lost" }) {
        unlink((g_online_dir + "/" + f).c_str());
    }
}

static void check_synth_identity(const std::string& raw, int expect_delay) {
    Json d;
    CHECK(d.Parse(raw.data(), raw.size()), "online.dat parses as valid JSON");
    if (!d.Parse(raw.data(), raw.size())) return;
    int r = d.Root();
    CHECK(d.GetStr(r, "token") == kToken, "retained token");
    CHECK(d.GetStr(r, "name") == "SynthP1", "retained name");
    CHECK(d.GetStr(r, "code") == "SYN#123", "retained code");
    CHECK(d.GetStr(r, "base") == kBase, "retained base");
    CHECK(int(d.GetNum(r, "region", 0)) == 4, "retained region");
    CHECK(d.GetBool(r, "relay", false), "retained relay");
    CHECK(int(d.GetNum(r, "delay", -1)) == expect_delay, "delay matches expected");
    CHECK(d.GetBool(r, "hud", false), "retained hud");
    CHECK(d.GetBool(r, "rep", false), "retained rep");
}

static bool run_in_child(const char* name, const std::function<void()>& fn) {
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        g_fail = 0;
        g_refuse = 0;
        g_live_manual_delay = -1;
        fn();
        fflush(NULL);
        _exit(g_fail == 0 ? 0 : 1);
    }
    if (pid < 0) {
        fprintf(stderr, "FAIL: fork failed for %s\n", name);
        return false;
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "FAIL: case '%s' failed (status=%d)\n", name, status);
        return false;
    }
    return true;
}

int main() {
    setenv("MELEE_ONLINE_DIR", g_online_dir.c_str(), 1);
    setenv("HDSVC_URL", kBase, 1);

    const std::string online_path = g_online_dir + "/online.dat";
    const std::string settings_path = g_root + "/settings.bin";
    int overall_fail = 0;

    /* 1. Cold-start hdset_begin(); hdset_set(HDS_ONLINE_DELAY, 3); (no flush) -> online.dat untouched, g_inited == false */
    clean_dir();
    {
        const std::string orig = synth_acct(1);
        wr_file(online_path, orig);
        if (!run_in_child("case1_no_flush", [&]() {
            hdset_begin();
            CHECK(hdset_get(HDS_ONLINE_DELAY) == 1, "case1: initial delay loaded from online.dat (1)");
            hdset_set(HDS_ONLINE_DELAY, 3);
            CHECK(hdset_get(HDS_ONLINE_DELAY) == 3, "case1: edit copy updated to 3");
            CHECK(g_live_manual_delay == 3, "case1: live manual delay updated to 3");
            CHECK(!g_inited, "case1: g_inited == false (zero network)");
            CHECK(rd_file(online_path) == orig, "case1: online.dat untouched before flush");
            CHECK(!file_exists(settings_path), "case1: settings.bin untouched before flush");
        })) ++overall_fail;
    }

    /* 2. Cold-start hdset_begin(); hdset_set(HDS_ONLINE_DELAY, 3); hdset_cancel(); -> reverts live delay, online.dat & settings.bin untouched, g_inited == false */
    clean_dir();
    {
        const std::string orig = synth_acct(1);
        wr_file(online_path, orig);
        if (!run_in_child("case2_cancel", [&]() {
            hdset_begin();
            CHECK(hdset_get(HDS_ONLINE_DELAY) == 1, "case2: initial delay == 1");
            hdset_set(HDS_ONLINE_DELAY, 3);
            CHECK(g_live_manual_delay == 3, "case2: live delay temporarily 3");
            hdset_cancel();
            CHECK(g_live_manual_delay == 1, "case2: hdset_cancel reverted live delay back to 1");
            CHECK(melee_options_net_delay() == 1, "case2: live options net_delay reverted to 1");
            CHECK(!g_inited, "case2: g_inited == false");
            CHECK(rd_file(online_path) == orig, "case2: online.dat untouched after cancel");
            CHECK(!file_exists(settings_path), "case2: settings.bin untouched after cancel");
        })) ++overall_fail;
    }

    /* 3. Cold-start hdset_begin(); hdset_set(HDS_ONLINE_DELAY, 3); hdset_end(); -> synthetic online.dat retained, delay==3, settings.bin net_delay==3, g_inited == false */
    clean_dir();
    {
        wr_file(online_path, synth_acct(1));
        if (!run_in_child("case3_end_save", [&]() {
            hdset_begin();
            hdset_set(HDS_ONLINE_DELAY, 3);
            hdset_end();
            CHECK(!g_inited, "case3: g_inited == false");
            CHECK(melee_options_net_delay() == 3, "case3: live net_delay == 3");
            check_synth_identity(rd_file(online_path), 3);
            CHECK(file_exists(settings_path), "case3: settings.bin written");
        })) ++overall_fail;
        /* Verify settings.bin persisted net_delay == 3 in a fresh process */
        if (!run_in_child("case3_reload_settings", [&]() {
            melee_options_load();
            CHECK(melee_options_net_delay() == 3, "case3: reloaded settings.bin has net_delay == 3");
        })) ++overall_fail;
    }

    /* 4. Cold-start hdset_begin(); hdset_restore(HDS_ONLINE_DELAY); hdset_end(); -> synthetic online.dat retained, delay==0, g_inited == false */
    clean_dir();
    {
        wr_file(online_path, synth_acct(4));
        if (!run_in_child("case4_restore", [&]() {
            hdset_begin();
            CHECK(hdset_get(HDS_ONLINE_DELAY) == 4, "case4: initial delay == 4");
            hdset_restore(HDS_ONLINE_DELAY);
            CHECK(hdset_get(HDS_ONLINE_DELAY) == 0, "case4: restored delay == 0 in edit copy");
            CHECK(rd_file(online_path) == synth_acct(4), "case4: online.dat untouched before end()");
            hdset_end();
            CHECK(!g_inited, "case4: g_inited == false");
            CHECK(melee_options_net_delay() == 0, "case4: settings net_delay == 0");
            check_synth_identity(rd_file(online_path), 0);
        })) ++overall_fail;
    }

    /* 5. Cold-start unreadable online.dat + hdset_begin(); hdset_set(HDS_ONLINE_DELAY, 4); hdset_end(); -> online.dat bytes 100% unchanged */
    clean_dir();
    {
        const std::string orig = synth_acct(2);
        wr_file(online_path, orig);
        if (!run_in_child("case5_unreadable", [&]() {
            g_refuse = 1;
            hdset_begin();
            CHECK(hdset_get(HDS_ONLINE_DELAY) == 0, "case5: unreadable online.dat falls back to settings.bin (0)");
            hdset_set(HDS_ONLINE_DELAY, 4);
            hdset_end();
            CHECK(!g_inited, "case5: g_inited == false");
            CHECK(g_acctUnread, "case5: g_acctUnread latched");
            CHECK(rd_file(online_path) == orig, "case5: unreadable online.dat bytes 100% unchanged");
        })) ++overall_fail;
    }

    /* 6. Simulated restart (hdsvc_shutdown() + melee_options_load()) + menu synchronization */
    clean_dir();
    {
        wr_file(online_path, synth_acct(1));
        /* Part A: edit via oc_set_input_delay(5) -> shutdown -> fresh restart -> hdset_begin(); hdset_get == 5 */
        if (!run_in_child("case6a_oc_to_hdset", [&]() {
            oc_set_input_delay(5);
            CHECK(!g_inited, "case6a: zero network on offline oc_set_input_delay");
            CHECK(melee_options_net_delay() == 5, "case6a: settings.bin synced to 5");
            check_synth_identity(rd_file(online_path), 5);
            hdsvc_shutdown();
        })) ++overall_fail;
        if (!run_in_child("case6a_after_restart", [&]() {
            melee_options_load();
            CHECK(melee_options_net_delay() == 5, "case6a: restarted settings.bin net_delay == 5");
            hdset_begin();
            CHECK(hdset_get(HDS_ONLINE_DELAY) == 5, "case6a: hdset_get(HDS_ONLINE_DELAY) == 5 after restart");
            /* Part B: edit via hdset_set(2); hdset_end() -> shutdown -> verify oc_input_delay() == 2 and oc_account()->input_delay == 2 */
            hdset_set(HDS_ONLINE_DELAY, 2);
            hdset_end();
            CHECK(!g_inited, "case6b: still zero network before oc_account()");
            check_synth_identity(rd_file(online_path), 2);
            hdsvc_shutdown();
        })) ++overall_fail;
        if (!run_in_child("case6b_after_restart", [&]() {
            melee_options_load();
            CHECK(melee_options_net_delay() == 2, "case6b: restarted settings.bin net_delay == 2");
            CHECK(oc_input_delay() == 2, "case6b: oc_input_delay() == 2 offline");
            CHECK(!g_inited, "case6b: oc_input_delay() did not init network");
            CHECK(oc_account()->input_delay == 2, "case6b: oc_account()->input_delay == 2");
            CHECK(oc_account()->registered && std::string(oc_account()->name) == "SynthP1", "case6b: full account intact");
            hdsvc_shutdown();
        })) ++overall_fail;
    }

    /* 7. Offline-only (no online.dat on disk) + hdset_begin(); hdset_set(4); hdset_end(); -> no spurious online.dat, settings.bin has 4, later hdsvc_configure() loads 4 */
    clean_dir();
    {
        if (!run_in_child("case7_offline_only", [&]() {
            CHECK(!file_exists(online_path), "case7: no online.dat initially");
            hdset_begin();
            CHECK(hdset_get(HDS_ONLINE_DELAY) == 0, "case7: initial delay 0");
            hdset_set(HDS_ONLINE_DELAY, 4);
            hdset_end();
            CHECK(!g_inited, "case7: g_inited == false");
            CHECK(!file_exists(online_path), "case7: online.dat NOT spuriously created");
            CHECK(file_exists(settings_path), "case7: settings.bin created");
            CHECK(melee_options_net_delay() == 4, "case7: settings.bin net_delay == 4");
        })) ++overall_fail;
        if (!run_in_child("case7_later_online_init", [&]() {
            melee_options_load();
            CHECK(melee_options_net_delay() == 4, "case7: restarted settings.bin has 4");
            CHECK(!file_exists(online_path), "case7: still no online.dat before online init");
            hdsvc_configure(kBase, "1.2.0", "0123456789abcdef", g_online_dir.c_str());
            CHECK(g_acct.input_delay == 4, "case7: hdsvc_configure() seeded g_acct.input_delay == 4 from settings.bin");
            CHECK(oc_account()->input_delay == 4, "case7: oc_account()->input_delay == 4");
            hdsvc_shutdown();
        })) ++overall_fail;
    }

    printf(overall_fail ? "hdset_delay_test: %d CASE(S) FAILED\n" : "hdset_delay_test: all 7 cases passed\n", overall_fail);
    return overall_fail != 0;
}
