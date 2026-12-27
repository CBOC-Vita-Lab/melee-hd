/* Hostile text from another console or the service (names with control bytes, format strings, high bytes) must reach the game's text as plain
 * characters only: (1) mlh_text_clean (service names and chat), (2) the name a joining console sends, through the real engine over UDP. */
#include "../hdnet.h"
#include "../text_clean.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static bool plain(const char* s, size_t cap) {
    size_t n = strnlen(s, cap);
    if (n == cap) return false;
    for (size_t i = 0; i < n; i++) if ((unsigned char) s[i] < 0x20 || (unsigned char) s[i] > 0x7E) return false;
    return true;
}

static void TestClean() {
    char in[256], out[16];
    for (int round = 0; round < 20000; round++) {
        unsigned x = 2166136261u ^ round;
        size_t len = (size_t) (round % sizeof in);
        for (size_t i = 0; i < len; i++) { x = x * 16777619u + 7; in[i] = (char) (x >> 11); }
        memset(out, 'z', sizeof out);
        size_t n = mlh_text_clean(out, sizeof out, in, len);
        CHECK(n < sizeof out && plain(out, sizeof out) && strlen(out) == n);
        if (fails) return;
    }
    CHECK(mlh_text_clean(out, sizeof out, "a\x01\x1f\x7f\xc3\xa9\nb", 8) == 3 && !strcmp(out, "a b"));
    CHECK(mlh_text_clean(out, 1, "abc", 3) == 0 && !out[0]);
}

static void TestJoinName() {
    const int sock = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(sock >= 0);
    static const char* const names[] = { "\x01\x1f\x0a\x10" "EVIL\x1f\x05", "%s%s%n%x", "\x81\x40\xff\xfe\x80", "AAAAAAAAAAAAAAAAAAAAAAAA", "" };
    for (const char* hostile : names) {
        HdnetConfig cfg{};
        cfg.fingerprint = 0x12345678u; cfg.name = "Host"; cfg.transport = HDNET_TX_UDP; cfg.port = 24691; cfg.no_auth = 1; cfg.max_players = 4;
        CHECK(hdnet_init(&cfg, nullptr) == 0);
        CHECK(hdnet_host() == 0);
        uint8_t p[28 + 1 + HDNET_NAME_MAX];
        memset(p, 0, sizeof p);
        p[0] = 'M'; p[1] = 'H'; p[2] = HDNET_PROTO; p[3] = 5 /* P_JOIN */;
        for (int i = 0; i < 4; i++) p[8 + i] = (uint8_t) (cfg.fingerprint >> (8 * i));
        p[12] = 0xFF;
        memcpy(p + 29, hostile, strnlen(hostile, HDNET_NAME_MAX)); /* no end mark when the name fills the field */
        sockaddr_in to{};
        to.sin_family = AF_INET; to.sin_addr.s_addr = htonl(INADDR_LOOPBACK); to.sin_port = htons(cfg.port);
        CHECK(sendto(sock, p, sizeof p, 0, (sockaddr*) &to, sizeof to) == (ssize_t) sizeof p);
        HdnetPeerInfo pi{};
        for (int i = 0; i < 100 && !(hdnet_peer_info(1, &pi) && pi.present); i++) { hdnet_poll(); usleep(2000); }
        CHECK(pi.present);
        CHECK(plain(pi.name, sizeof pi.name) && pi.name[0] && !strchr(pi.name, '%'));
        printf("  joined as \"%s\"\n", pi.name);
        hdnet_shutdown();
    }
    close(sock);
}

int main() {
    TestClean();
    TestJoinName();
    printf("hostile_text_test: %d failure(s)\n", fails);
    return fails ? 1 : 0;
}
