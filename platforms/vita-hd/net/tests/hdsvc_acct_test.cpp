/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The online account file (online.dat) on a card that does not always answer: the account, whose token exists nowhere else, must never be replaced by an
 * empty or new one because one open or read failed.  Includes the client itself to look at its state; nothing is sent (the address is a closed local port). */
#include "../hdsvc.cpp"
#include <sys/stat.h>
#include <unistd.h>

static std::string g_dir; static int g_refuse = 0, g_fail = 0;   /* g_refuse: bit 0 online.dat, 1 .bak, 2 .tmp */
extern "C" int melee_vita_test_read_fail(const char* p) {
    std::string s(p); auto ends = [&](const char* e) { size_t n = strlen(e); return s.size() >= n && s.compare(s.size() - n, n, e) == 0; };
    return (ends("online.dat") && (g_refuse & 1)) || (ends(".bak") && (g_refuse & 2)) || (ends(".tmp") && (g_refuse & 4));
}
extern "C" void pc_log_line(const char*, ...) {}
#define CHECK(c, w) do { if (!(c)) { ++g_fail; printf("FAIL line %d: %s\n", __LINE__, w); } } while (0)
static const std::string T1(43, 'a'), T2(43, 'b');
static std::string js(const std::string& t, const char* n) { return "{\"token\":\"" + t + "\",\"name\":\"" + n + "\",\"code\":\"ABCD-EFGH\",\"base\":\"http://127.0.0.1:1\",\"region\":2}"; }
static std::string rd(const char* n) { std::string s; if (FILE* f = fopen((g_dir + "/" + n).c_str(), "rb")) { char b[4096]; size_t k; while ((k = fread(b, 1, sizeof b, f)) > 0) s.append(b, k); fclose(f); } return s; }
static void wr(const char* n, const std::string& s) { FILE* f = fopen((g_dir + "/" + n).c_str(), "wb"); fwrite(s.data(), 1, s.size(), f); fclose(f); }
static void fresh() { g_refuse = 0; for (const char* n : { "online.dat", "online.dat.bak", "online.dat.tmp" }) unlink((g_dir + "/" + n).c_str()); }
static void start() { hdsvc_configure("http://127.0.0.1:1", "1.0.0", "0123456789abcdef", g_dir.c_str()); }

int main() {
    char t[] = "/tmp/acctXXXXXX"; g_dir = std::string(mkdtemp(t)) + "/online";   /* the folder does not exist yet: a first start */
    start(); CHECK(!g_acctUnread && !oc_account()->registered, "first start: no account, and known to be so");
    oc_set_input_delay(3); CHECK(!rd("online.dat").empty(), "first start: options are saved");

    fresh(); wr("online.dat", js(T1, "Kept")); start();
    CHECK(oc_account()->registered && g_token == T1, "a good file loads");

    for (int bak = 0; bak < 2; ++bak) {   /* the reported fault: one refused read */
        fresh(); wr("online.dat", js(T1, "Kept")); if (bak) wr("online.dat.bak", js(T2, "Old"));
        const std::string before = rd("online.dat");
        g_refuse = 1; start();
        CHECK(g_acctUnread && !oc_account()->registered, "refused read: not known, and no older copy taken");
        oc_set_input_delay(5); oc_set_ping_hud(true); hdsvc_set_region(1); oc_set_relay_only(true); hdsvc_shutdown();
        CHECK(rd("online.dat") == before, "refused read: nothing written over the account");
        oc_register("NewName"); CHECK(oc_op() == OC_ERROR && !strcmp(oc_error(), kAcctUnread), "refused read: no new account is made");
        g_acctNext = 0; oc_tick(); CHECK(g_acctUnread, "still refused: still waiting");
        g_refuse = 0; g_acctNext = 0; oc_tick();
        CHECK(!g_acctUnread && oc_account()->registered && g_token == T1, "the card answers again: the same account");
        CHECK(rd("online.dat") == before, "and its file is as it was");
    }
    fresh(); wr("online.dat", "{\"tok"); wr("online.dat.bak", js(T2, "Old")); g_refuse = 2; start();
    CHECK(g_acctUnread && rd("online.dat") == "{\"tok", "damaged file, refused .bak: wait");
    g_refuse = 0; g_acctNext = 0; oc_tick(); CHECK(!g_acctUnread && g_token == T2, "then the .bak is used");
    { Json d; std::string s = rd("online.dat"); CHECK(d.Parse(s.data(), s.size()) && d.GetStr(d.Root(), "token") == T2, "and repaired into online.dat"); }
    fresh(); wr("online.dat.bak", js(T2, "Old")); start(); CHECK(!g_acctUnread && g_token == T2, "save cut short: .bak");
    fresh(); wr("online.dat", ""); start(); CHECK(!g_acctUnread && !oc_account()->registered, "empty file, no copies: no account");
    printf(g_fail ? "%d FAILED\n" : "hdsvc_acct_test: all passed\n", g_fail);
    return g_fail != 0;
}
