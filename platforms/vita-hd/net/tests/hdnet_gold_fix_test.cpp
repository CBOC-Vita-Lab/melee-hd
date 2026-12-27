/* Host unit test for Gold Master fixes (Blockers 1-3 & Polish 1, 5):
 *   1. save_acct()/load_acct(): creates missing nested parent dirs, writes atomically via vita_safe_replace.h,
 *      and recovers from .bak and .tmp sidecars; K_ME failures transition oc_profile()->state to OC_ERROR.
 *   2. VLink::Default().Stop() + Start(): clears m->lost after simulated sleep/resume, adopts new m->vip across
 *      rooms/backends, stops via VlinkTx::close(), hdnet_hub_stop(), and NpNetAttach() (InstallAndStart).
 *   3. ~~AFTER queueing & 409 use_p2p retry: queues while room state is "started", retries after 409 use_p2p until
 *      room returns to open/ready, clears on 200 OK / hdsvc_game_begin() / clear_room(), and hdnet_hub_end_game()
 *      ends lockstep while clearing match_active.
 *   4. R_WELCOME bounds validation: rejects out-of-bounds player/spectator E.me slots cleanly.
 *
 * usage: hdnet_gold_fix_test <fake_server_base_url> <tmp_dir>
 *   (if fake_server_base_url is "-", only the self-contained embedded-server tests run) */
#define friend friend_
#include "../contract/online_client.h"
#undef friend
#include "../hdsvc.h"
#include "../hdnet.h"
#include "../hdnet_internal.h"
#include "../hdnet_hub.h"
#include "../hdnet_rules.h"
#include "../hdnet_tx.h"
#include "../vlink/vlink.h"
#include "../vlink/online/np_http.h"
#include "../vlink/online/np_online_api.h"
#include "../vlink/online/np_peer.h"
#include "../vlink/online/np_turn.h"

extern "C" bool pc_lan_connect_direct(const char* ip, uint16_t port);

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

static int g_fails = 0;
#define CHECK(c, ...)                                                                        \
    do {                                                                                     \
        if (!(c)) {                                                                          \
            g_fails++;                                                                       \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                      \
            printf(__VA_ARGS__);                                                             \
            printf("\n");                                                                    \
        } else {                                                                             \
            printf("ok   ");                                                                 \
            printf(__VA_ARGS__);                                                             \
            printf("\n");                                                                    \
        }                                                                                    \
    } while (0)

static long now_ms() {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

template <class F>
static bool until(int timeout_ms, F pred) {
    long t0 = now_ms();
    while (now_ms() - t0 < timeout_ms) {
        oc_tick();
        if (pred()) return true;
        usleep(5000);
    }
    return false;
}

static bool file_exists(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

/* ======================================================================== */
/* Tiny embedded HTTP server for deterministic ~~AFTER / 409 / K_ME tests   */
/* ======================================================================== */
struct MockHttp {
    int srv = -1;
    uint16_t port = 0;
    std::atomic<bool> stop{false};
    std::thread th;

    std::mutex mu;
    std::string room_state = "started";
    std::string match_id = "M101";
    int room_version = 1;
    int my_slot = 0;
    std::string my_role = "host";
    bool force_409_once = false;
    bool fail_me = false;
    bool me_401 = false;
    bool me_401_malformed = false;   /* a 401 that is NOT "the account is gone" (error.reason malformed_token) */
    bool delete_401 = false;
    bool status_503 = false;
    bool rooms_public_seen = false;
    int room_watch_403_mode = 0; /* 0 = normal, 1 = generic HTML WAF 403, 2 = JSON 403 kicked */
    int create_in_match_left = 0;
    int queue_in_match_left = 0;
    int leave_old999_count = 0;
    int leave_old888_count = 0;
    int create_attempts = 0;
    int queue_attempts = 0;
    int friends_held_count = 0;
    bool bad_path_seen = false;
    int chat_409_count = 0;
    int chat_200_count = 0;
    struct ChatEntry { int slot; std::string text; };
    std::vector<ChatEntry> extra_chat;
    std::vector<std::string> chat_accepted;
    std::string opp_after_line;

    bool start() {
        srv = socket(AF_INET, SOCK_STREAM, 0);
        if (srv < 0) return false;
        int one = 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = 0;
        if (bind(srv, (sockaddr*)&a, sizeof a) < 0) return false;
        socklen_t al = sizeof a;
        if (getsockname(srv, (sockaddr*)&a, &al) < 0) return false;
        port = ntohs(a.sin_port);
        if (listen(srv, 16) < 0) return false;
        th = std::thread([this] { run(); });
        return true;
    }

    void shutdown() {
        stop = true;
        if (srv >= 0) {
            ::shutdown(srv, SHUT_RDWR);
            ::close(srv);
            srv = -1;
        }
        if (th.joinable()) th.join();
    }

    std::string base_url() const {
        char b[64];
        snprintf(b, sizeof b, "http://127.0.0.1:%u", (unsigned)port);
        return b;
    }

    std::string build_room_json_locked() const {
        /* Emit REAL rooms.js chat format {seq, slot, text, ms} (NO name field!) so B25 / SEC-NET #10 are tested accurately. */
        std::string chat_arr = "[";
        bool first = true;
        int seq = 1;
        for (const auto& s : chat_accepted) {
            if (!first) chat_arr += ",";
            first = false;
            char pre[64];
            snprintf(pre, sizeof pre, "{\"seq\":%d,\"slot\":%d,\"text\":\"", seq++, my_slot);
            chat_arr += pre + s + "\",\"ms\":1000}";
        }
        if (!opp_after_line.empty()) {
            if (!first) chat_arr += ",";
            first = false;
            char pre[64];
            snprintf(pre, sizeof pre, "{\"seq\":%d,\"slot\":1,\"text\":\"", seq++);
            chat_arr += pre + opp_after_line + "\",\"ms\":1001}";
        }
        for (const auto& ec : extra_chat) {
            if (!first) chat_arr += ",";
            first = false;
            char pre[64];
            snprintf(pre, sizeof pre, "{\"seq\":%d,\"slot\":%d,\"text\":\"", seq++, ec.slot);
            chat_arr += pre + ec.text + "\",\"ms\":1002}";
        }
        chat_arr += "]";
        char buf[1536];
        snprintf(buf, sizeof buf,
                 "{\"code\":\"R40901\",\"name\":\"Test Room\",\"state\":\"%s\",\"mode\":\"1v1\","
                 "\"visibility\":\"code\",\"rotation\":\"none\",\"maxPlayers\":2,\"maxSpectators\":0,"
                 "\"ruleset\":\"competitive\",\"badges\":[\"ucf\"],\"version\":%d,\"role\":\"%s\","
                 "\"slot\":%d,\"hostSlot\":0,\"matchId\":\"%s\",\"nextWaitSec\":0,\"nextPollMs\":100,"
                 "\"members\":[{\"slot\":0,\"name\":\"Alice\",\"code\":\"ALICE#111\",\"host\":true,\"role\":\"player\"},"
                 "{\"slot\":1,\"name\":\"Bob\",\"code\":\"BOB#222\",\"host\":false,\"role\":\"player\"}],"
                 "\"peers\":[],\"chat\":%s}",
                 room_state.c_str(), room_version, my_role.c_str(), my_slot, match_id.c_str(), chat_arr.c_str());
        return buf;
    }

    void handle_client(int fd) {
        struct timeval tv{2, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        std::string req;
        char buf[2048];
        size_t hdr_end = std::string::npos;
        size_t content_len = 0;
        while (req.size() < 65536) {
            ssize_t n = recv(fd, buf, sizeof buf, 0);
            if (n <= 0) break;
            req.append(buf, (size_t)n);
            if (hdr_end == std::string::npos) {
                hdr_end = req.find("\r\n\r\n");
                if (hdr_end != std::string::npos) {
                    size_t cl = req.find("Content-Length:");
                    if (cl == std::string::npos) cl = req.find("content-length:");
                    if (cl != std::string::npos && cl < hdr_end) content_len = (size_t)atoi(req.c_str() + cl + 15);
                }
            }
            if (hdr_end != std::string::npos && req.size() >= hdr_end + 4 + content_len) break;
        }
        if (hdr_end == std::string::npos) { ::close(fd); return; }
        size_t sp1 = req.find(' ');
        size_t sp2 = sp1 == std::string::npos ? std::string::npos : req.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) { ::close(fd); return; }
        std::string method = req.substr(0, sp1);
        std::string full_path = req.substr(sp1 + 1, sp2 - sp1 - 1);
        std::string path = full_path;
        std::string query;
        size_t qpos = full_path.find('?');
        if (qpos != std::string::npos) { path = full_path.substr(0, qpos); query = full_path.substr(qpos + 1); }
        std::string body = req.substr(hdr_end + 4, content_len);

        int status = 200;
        std::string resp_body = "{}";
        {
            std::lock_guard<std::mutex> lk(mu);
            if (path.find("..") != std::string::npos || path.find("/admin") != std::string::npos) bad_path_seen = true;
            if (path == "/v1/info") {
                resp_body = "{\"serverMs\":1790000000000,\"features\":{\"turn\":true},\"ranked\":{\"tiers\":[],\"season\":{\"index\":1}},\"stages\":{\"starter\":[31,32],\"counterpick\":[2]}}";
            } else if (path == "/v1/status") {
                if (status_503) {
                    status = 503;
                    resp_body = "{\"error\":{\"code\":\"over_budget\",\"message\":\"busy\",\"retryAfterSec\":15}}";
                } else {
                    resp_body = "{\"maintenance\":false,\"online\":5,\"inMatch\":2,\"searching\":{\"ranked\":1,\"unranked\":1,\"ffa\":0},\"rooms\":{\"public\":1,\"open\":1}}";
                }
            } else if (path == "/v1/rooms/public") {
                rooms_public_seen = true;
                resp_body = "{\"total\":0,\"rooms\":[]}";
            } else if (path == "/v1/me") {
                if (me_401_malformed) {
                    status = 401;
                    resp_body = "{\"error\":{\"code\":\"unauthorized\",\"message\":\"missing or malformed token\",\"reason\":\"malformed_token\"}}";
                } else if (me_401) {
                    status = 401;
                    resp_body = "{\"error\":{\"code\":\"unauthorized\",\"message\":\"unknown token\",\"reason\":\"unknown_token\"}}";
                } else if (fail_me) {
                    status = 503;
                    resp_body = "{\"error\":{\"code\":\"busy\",\"message\":\"Service temporarily unavailable\"}}";
                } else {
                    resp_body = "{\"name\":\"Alice\",\"code\":\"ALICE#111\",\"region\":2,\"relayOnly\":false,\"serverMs\":1790000000000,\"ranked\":{\"placed\":false,\"placementsLeft\":5}}";
                }
            } else if (path == "/v1/account" && method == "DELETE") {
                if (delete_401) {
                    status = 401;
                    resp_body = "{\"error\":{\"code\":\"unauthorized\",\"message\":\"unknown token\",\"reason\":\"unknown_token\"}}";
                } else {
                    resp_body = "{\"ok\":true}";
                }
            } else if (path == "/v1/friends") {
                if (query.find("wait=") != std::string::npos) friends_held_count++;
                resp_body = "{\"rev\":\"rev1\",\"friends\":[],\"requestsReceived\":[],\"invites\":[],\"blocked\":[],\"nextWaitSec\":25,\"nextPollMs\":5000}";
            } else if (path == "/v1/friends/recent") {
                resp_body = "{\"players\":[]}";
            } else if (path == "/v1/rooms" && method == "POST") {
                create_attempts++;
                if (create_in_match_left > 0) {
                    create_in_match_left--;
                    status = 409;
                    resp_body = "{\"error\":{\"code\":\"in_match\",\"room\":\"OLD999\",\"message\":\"finish or leave your current match first\"}}";
                } else {
                    resp_body = build_room_json_locked();
                }
            } else if (path == "/v1/rooms/OLD999/leave" && method == "POST") {
                leave_old999_count++;
                resp_body = "{\"ok\":true}";
            } else if (path == "/v1/rooms/OLD888/leave" && method == "POST") {
                leave_old888_count++;
                resp_body = "{\"ok\":true}";
            } else if (path == "/v1/queue" && method == "POST") {
                queue_attempts++;
                if (queue_in_match_left > 0) {
                    queue_in_match_left--;
                    status = 409;
                    resp_body = "{\"error\":{\"code\":\"in_match\",\"room\":\"OLD888\",\"message\":\"finish or leave your current match first\"}}";
                } else {
                    resp_body = "{\"status\":\"queued\",\"waitedMs\":0,\"live\":{\"searching\":1},\"nextWaitSec\":0,\"nextPollMs\":-999}";
                }
            } else if (path == "/v1/queue" && method == "GET") {
                resp_body = "{\"status\":\"queued\",\"waitedMs\":1000,\"live\":{\"searching\":1},\"nextWaitSec\":0,\"nextPollMs\":1e18}";
            } else if (path == "/v1/queue" && method == "DELETE") {
                resp_body = "{\"ok\":true}";
            } else if (path == "/v1/rooms/join" && method == "POST") {
                resp_body = build_room_json_locked();
            } else if (path == "/v1/rooms/R40901" && method == "GET") {
                if (room_watch_403_mode == 1) {
                    status = 403;
                    resp_body = "<html><body>Cloudflare Access Denied</body></html>";
                } else if (room_watch_403_mode == 2) {
                    status = 403;
                    resp_body = "{\"error\":{\"code\":\"kicked\",\"message\":\"You were kicked\"}}";
                } else {
                    int req_v = -1;
                    size_t vp = query.find("v=");
                    if (vp != std::string::npos) req_v = atoi(query.c_str() + vp + 2);
                    if (req_v == room_version) {
                        resp_body = "{\"changed\":false,\"nextWaitSec\":0,\"nextPollMs\":100}";
                    } else {
                        resp_body = build_room_json_locked();
                    }
                }
            } else if (path == "/v1/rooms/R40901/chat" && method == "POST") {
                if (room_state == "started" || force_409_once) {
                    if (force_409_once) {
                        force_409_once = false;
                        room_state = "started";
                    }
                    chat_409_count++;
                    status = 409;
                    resp_body = "{\"error\":{\"code\":\"use_p2p\",\"message\":\"send chat over the peer connection during a match\"}}";
                } else {
                    chat_200_count++;
                    size_t tp = body.find("\"text\":\"");
                    if (tp != std::string::npos) {
                        size_t te = body.find('"', tp + 8);
                        if (te != std::string::npos) chat_accepted.push_back(body.substr(tp + 8, te - (tp + 8)));
                    }
                    room_version++;
                    resp_body = "{\"ok\":true}";
                }
            } else if (path == "/v1/rooms/R40901/leave" && method == "POST") {
                resp_body = "{\"ok\":true}";
            } else {
                status = 404;
                resp_body = "{\"error\":{\"code\":\"not_found\",\"message\":\"not found\"}}";
            }
        }
        char hdr[256];
        int hn = snprintf(hdr, sizeof hdr,
                          "HTTP/1.1 %d OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                          status, resp_body.size());
        std::string full(hdr, (size_t)hn);
        full += resp_body;
        (void)send(fd, full.data(), full.size(), 0);
        ::close(fd);
    }

    void run() {
        while (!stop) {
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(srv, &fds);
            struct timeval tv{0, 50000};
            int r = select(srv + 1, &fds, nullptr, nullptr, &tv);
            if (r <= 0) continue;
            int fd = accept(srv, nullptr, nullptr);
            if (fd < 0) continue;
            handle_client(fd);
        }
    }
};

/* ======================================================================== */
/* Test 2: VLink::Default().Stop() + Start() + sleep/resume + VIP switch    */
/* ======================================================================== */
struct MockBackendState {
    uint32_t vip = 0;
    int close_calls = 0;
    int send_calls = 0;
    uint32_t last_hdr_src_vip = 0;
};

static uint32_t mock_vip(void* ctx) { return ((MockBackendState*)ctx)->vip; }
static int mock_send(void* ctx, const VLink::PeerAddr*, bool, const void* data, size_t len) {
    MockBackendState* s = (MockBackendState*)ctx;
    s->send_calls++;
    if (len >= 16) {
        const uint8_t* b = (const uint8_t*)data;
        s->last_hdr_src_vip = (uint32_t(b[12]) << 24) | (uint32_t(b[13]) << 16) | (uint32_t(b[14]) << 8) | uint32_t(b[15]);
    }
    return (int)len;
}
static int mock_recv(void*, VLink::PeerAddr*, void*, size_t) { return 0; }
static void mock_close(void* ctx) { ((MockBackendState*)ctx)->close_calls++; }

static void test_vlink_lifecycle() {
    printf("=== Test 2: VLink::Default().Stop() + sleep/resume + VIP switch ===\n");
    MockBackendState s1{0x0A000011u, 0, 0, 0};
    MockBackendState s2{0x0A000022u, 0, 0, 0};
    VLink::Backend b1{"mock1", &s1, mock_vip, mock_send, mock_recv, mock_close, 1400};
    VLink::Backend b2{"mock2", &s2, mock_vip, mock_send, mock_recv, mock_close, 1400};

    VLink::Link& L = VLink::Default();
    L.Stop();
    L.SetBackend(&b1);

    HdTx* tx = hdnet_tx_vlink_create();
    CHECK(tx->open(38101), "VlinkTx::open() starts VLink on mock1");
    CHECK(L.IsUp() && !L.IsLost() && L.LocalVip() == 0x0A000011u, "VLink up with VIP 10.0.0.17");

    HdnetAddr dst = {0x0A000099u, 38101};
    const char* ping = "hello";
    CHECK(tx->send(dst, ping, 5) == 5 && s1.send_calls == 1 && s1.last_hdr_src_vip == 0x0A000011u,
          "packet sent over mock1 with src VIP 10.0.0.17");

    /* Simulate PS Vita sleep/resume: NpLanLinkLost sets m->lost = true */
    L.SetLost(true, "simulated sleep/resume");
    CHECK(L.IsLost(), "SetLost(true) marks VLink lost");
    int before_lost_sends = s1.send_calls;
    CHECK(tx->send(dst, ping, 5) == 0 && s1.send_calls == before_lost_sends,
          "sends are refused while VLink is lost");

    /* B11: VlinkTx::recv() must report link loss (< 0) immediately while VLink is lost */
    HdnetAddr rx_from{};
    uint8_t rx_buf[64];
    CHECK(tx->recv(&rx_from, rx_buf, sizeof rx_buf) < 0,
          "B11: VlinkTx::recv() returns < 0 while VLink is lost");

    /* VlinkTx::close() must call VLink::Default().Stop()! */
    tx->close();
    CHECK(!L.IsUp() && s1.close_calls == 1, "VlinkTx::close() stopped VLink and invoked backend close");

    /* Switch to mock2 with a DIFFERENT VIP (new room slot or mode switch Online <-> Wi-Fi <-> Nearby) */
    L.SetBackend(&b2);
    CHECK(tx->open(38101), "VlinkTx::open() restarts VLink on mock2");
    CHECK(L.IsUp() && !L.IsLost(), "Start() cleared m->lost after sleep/resume");
    CHECK(L.LocalVip() == 0x0A000022u, "Start() adopted new VIP 10.0.0.34 (not stale 10.0.0.17)");
    CHECK(tx->send(dst, ping, 5) == 5 && s2.send_calls == 1 && s2.last_hdr_src_vip == 0x0A000022u,
          "packet delivered over mock2 with new src VIP 10.0.0.34");
    tx->close();
    CHECK(!L.IsUp() && s2.close_calls == 1, "second VlinkTx::close() stopped VLink cleanly");
    delete tx;

    /* Test hdnet_hub_stop() stopping VLink even if VlinkTx::open() never ran */
    L.SetBackend(&b1);
    CHECK(L.Start() && L.IsUp(), "manual VLink::Start() up");
    hdnet_hub_stop();
    CHECK(!L.IsUp(), "hdnet_hub_stop() called VLink::Default().Stop() even without VlinkTx");

    /* Test vlink_online.cpp InstallAndStart() calling VLink::Default().Stop() before SetBackend(&kOnline) */
    L.SetBackend(&b1);
    CHECK(L.Start() && L.IsUp(), "VLink up on mock1 before NpNetAttach");
    L.SetLost(true, "stale lost flag");
    NpNetConfigureService("http://127.0.0.1:1", "tok", "0.1.0", "0123456789abcdef");
    (void)NpNetAttach("ABC123", 0, "Alice");
    CHECK(!L.IsUp(), "NpNetAttach (InstallAndStart) called VLink::Default().Stop() before SetBackend(&kOnline)");
    CHECK(L.GetBackend() && strcmp(L.GetBackend()->name, "online") == 0, "VLink backend switched to online");
    NpNetLeave();
    L.SetBackend(nullptr);
}

/* ======================================================================== */
/* Test 4: R_WELCOME bounds validation (Polish 5)                           */
/* ======================================================================== */
static void wr16_le(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32_le(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void test_r_welcome_bounds() {
    printf("=== Test 4: R_WELCOME out-of-bounds E.me guard (Polish 5) ===\n");
    int host_sock = socket(AF_INET, SOCK_DGRAM, 0);
    CHECK(host_sock >= 0, "host UDP socket created");
    sockaddr_in ha{};
    ha.sin_family = AF_INET;
    ha.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ha.sin_port = 0;
    CHECK(bind(host_sock, (sockaddr*)&ha, sizeof ha) == 0, "host UDP socket bound");
    socklen_t hl = sizeof ha;
    getsockname(host_sock, (sockaddr*)&ha, &hl);
    uint16_t hport = ntohs(ha.sin_port);

    HdnetConfig cfg{};
    cfg.fingerprint = 0x12345678u;
    cfg.name = "Guest";
    cfg.transport = HDNET_TX_UDP;
    cfg.port = 0;
    cfg.no_auth = 1;
    cfg.max_players = 4;
    cfg.max_spectators = 2;
    CHECK(hdnet_init(&cfg, nullptr) == 0, "hdnet_init UDP client");
    HdnetAddr haddr = {0x7F000001u, hport};
    CHECK(hdnet_join(&haddr, 0) == 0 && hdnet_state() == HDNET_JOINING, "hdnet_join enters HDNET_JOINING");

    /* Wait for client's P_JOIN to learn its ephemeral port */
    struct timeval tv{0, 200000};
    setsockopt(host_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    uint8_t rx[256];
    sockaddr_in cli{};
    socklen_t cl = sizeof cli;
    ssize_t rn = -1;
    for (int i = 0; i < 20 && rn <= 0; i++) {
        hdnet_poll();
        rn = recvfrom(host_sock, rx, sizeof rx, 0, (sockaddr*)&cli, &cl);
        if (rn <= 0) usleep(10000);
    }
    CHECK(rn > 28, "received P_JOIN from client (%zd bytes)", rn);

    auto send_welcome = [&](uint16_t seq, uint8_t bad_slot) {
        uint8_t pkt[28 + 4 + 3 + HDNET_NAME_MAX];
        memset(pkt, 0, sizeof pkt);
        pkt[0] = 'M'; pkt[1] = 'H'; pkt[2] = HDNET_PROTO; pkt[3] = 2; /* P_REL */
        wr32_le(pkt + 4, 0x11223344u); /* non-zero session id */
        wr32_le(pkt + 8, 0x12345678u); /* fingerprint */
        pkt[12] = 0; /* sender slot 0 (host) */
        wr16_le(pkt + 28, seq);
        pkt[30] = 1; /* R_WELCOME */
        pkt[31] = (uint8_t)(3 + HDNET_NAME_MAX);
        pkt[32] = bad_slot;
        pkt[33] = 4; /* max_players */
        pkt[34] = 2; /* max_spec */
        snprintf((char*)(pkt + 35), HDNET_NAME_MAX, "Host");
        sendto(host_sock, pkt, sizeof pkt, 0, (sockaddr*)&cli, cl);
    };

    /* Send invalid player slot 4 (== MAXP), 127 (0x7f), and invalid spectator slot 0x80|2 (== MAXS) */
    send_welcome(1, 4);
    for (int i = 0; i < 5; i++) { hdnet_poll(); usleep(5000); }
    CHECK(hdnet_state() == HDNET_JOINING, "R_WELCOME with player slot 4 (>= MAXP) rejected");

    send_welcome(2, 0x7f);
    for (int i = 0; i < 5; i++) { hdnet_poll(); usleep(5000); }
    CHECK(hdnet_state() == HDNET_JOINING, "R_WELCOME with player slot 127 (>= MAXP) rejected");

    send_welcome(3, (uint8_t)(0x80 | HDNET_MAX_SPECTATORS));
    for (int i = 0; i < 5; i++) { hdnet_poll(); usleep(5000); }
    CHECK(hdnet_state() == HDNET_JOINING, "R_WELCOME with spectator slot >= MAXS rejected");

    /* Valid player slot 1 should still be accepted cleanly! */
    send_welcome(4, 1);
    for (int i = 0; i < 10 && hdnet_state() == HDNET_JOINING; i++) { hdnet_poll(); usleep(5000); }
    CHECK(hdnet_state() == HDNET_LOBBY && hdnet_my_slot() == 1, "valid R_WELCOME slot 1 accepted cleanly");

    /* Also verify hdnet_hub_end_game() cleanly shuts down hdnet and clears match_active */
    hdsvc_set_match_active(true);
    CHECK(hdsvc_match_active(), "match_active set before hdnet_hub_end_game");
    hdnet_hub_end_game();
    CHECK(!hdnet_lockstep() && !hdsvc_match_active(), "hdnet_hub_end_game() stops lockstep and clears match_active");

    hdnet_shutdown();
    ::close(host_sock);
}

/* ======================================================================== */
/* Test 1 & 3: Account persistence (.bak + mkdir), K_ME error, ~~AFTER 409  */
/* ======================================================================== */
static void test_hdsvc_persistence_and_after(const char* fake_base, const std::string& tmp_root) {
    printf("=== Test 1: Account persistence (nested mkdir + atomic write + .bak/.tmp recovery) ===\n");
    std::string nested = tmp_root + "/deep/missing/parent/online";
    std::string dat = nested + "/online.dat";
    std::string bak = dat + ".bak";
    std::string tmp = dat + ".tmp";

    if (fake_base && strcmp(fake_base, "-") != 0) {
        hdsvc_configure(fake_base, "0.1.0", "0123456789abcdef", nested.c_str());
        CHECK(!oc_account()->registered, "fresh nonexistent nested dir starts unregistered");
        oc_register("GoldFix");
        CHECK(until(8000, [] { return oc_op() != OC_LOADING; }) && oc_op() == OC_READY,
              "registered GoldFix against fake server");
        oc_set_input_delay(3);
        oc_set_ping_hud(true);
        CHECK(file_exists(dat), "save_acct() created nested parent dirs and wrote online.dat");

        std::string saved_code = oc_account()->code;
        std::string saved_name = oc_account()->name;

        /* Simulate crash leaving only .bak */
        CHECK(rename(dat.c_str(), bak.c_str()) == 0 && !file_exists(dat) && file_exists(bak),
              "simulated missing online.dat with .bak present");
        hdsvc_configure(fake_base, "0.1.0", "0123456789abcdef", nested.c_str());
        CHECK(file_exists(dat) && oc_account()->registered &&
              saved_code == oc_account()->code && saved_name == oc_account()->name &&
              oc_account()->input_delay == 3 && oc_account()->ping_hud,
              "load_acct() recovered account and settings from .bak (%s / %s)", oc_account()->name, oc_account()->code);

        /* Simulate crash leaving only .tmp */
        CHECK(rename(dat.c_str(), tmp.c_str()) == 0 && !file_exists(dat) && file_exists(tmp),
              "simulated missing online.dat with .tmp present");
        hdsvc_configure(fake_base, "0.1.0", "0123456789abcdef", nested.c_str());
        CHECK(file_exists(dat) && oc_account()->registered && saved_code == oc_account()->code,
              "load_acct() recovered account from .tmp");
        hdsvc_shutdown();
    }

    printf("=== Test 3: ~~AFTER queue & 409 use_p2p retry + K_ME OC_ERROR ===\n");
    MockHttp srv;
    CHECK(srv.start(), "embedded mock HTTP server started on port %u", (unsigned)srv.port);

    /* Write a valid 43-char bearer token into a new nested dir via load_acct recovery test too */
    std::string mock_dir = tmp_root + "/mock_nested/sub/online";
    std::string mock_dat = mock_dir + "/online.dat";
    std::string base = srv.base_url();
    hdsvc_configure(base.c_str(), "0.1.0", "0123456789abcdef", mock_dir.c_str());
    /* Trigger save_acct() to create the nested dir even without registration */
    oc_set_input_delay(2);
    CHECK(file_exists(mock_dat), "save_acct() creates nested dir for non-registered settings too");
    {
        /* Plant a 43-char token as .bak only, then reload to verify .bak recovery even in standalone mode */
        remove(mock_dat.c_str());
        std::string mock_bak = mock_dat + ".bak";
        FILE* f = fopen(mock_bak.c_str(), "wb");
        CHECK(f != nullptr, "wrote .bak seed");
        if (f) {
            fprintf(f, "{\"token\":\"1234567890123456789012345678901234567890123\",\"name\":\"Alice\",\"code\":\"ALICE#111\",\"base\":\"%s\",\"region\":2,\"relay\":0,\"delay\":4,\"hud\":1,\"rep\":0}",
                    base.c_str());
            fclose(f);
        }
        hdsvc_configure(base.c_str(), "0.1.0", "0123456789abcdef", mock_dir.c_str());
        CHECK(file_exists(mock_dat) && oc_account()->registered && strcmp(oc_account()->name, "Alice") == 0 && oc_account()->input_delay == 4,
              "standalone .bak recovery restored 43-char token and settings");
    }

    /* Polish 1: K_ME non-401 failure sets oc_profile()->state = OC_ERROR (never stuck in OC_LOADING!) */
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.fail_me = true;
    }
    oc_profile_request(nullptr);
    CHECK(until(3000, [] { return oc_profile()->state != OC_LOADING; }) && oc_profile()->state == OC_ERROR,
          "K_ME 503 sets oc_profile()->state == OC_ERROR (err='%s')", oc_error());
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.fail_me = false;
    }
    oc_profile_request(nullptr);
    CHECK(until(3000, [] { return oc_profile()->state == OC_READY; }) && strcmp(oc_profile()->name, "Alice") == 0,
          "K_ME retry recovers cleanly to OC_READY");

    /* Phase 3A: Join room in state "started", call oc_after_choose(OC_AFTER_REMATCH) -> queued until room flips to "ready" */
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.room_state = "started";
        srv.match_id = "M101";
        srv.room_version = 1;
        srv.chat_409_count = 0;
        srv.chat_200_count = 0;
        srv.chat_accepted.clear();
    }
    oc_room_join("R40901", false);
    CHECK(until(3000, [] { return oc_room()->state == OC_READY; }), "joined mock room R40901 in state=started");

    oc_after_choose(OC_AFTER_REMATCH);
    CHECK(oc_after()->mine == OC_AFTER_REMATCH, "oc_after()->mine set to REMATCH");
    /* Pump briefly while room is still started: must stay queued without surfacing OC_ERROR */
    until(250, [] { return false; });
    CHECK(oc_op() != OC_ERROR, "queued ~~AFTER while room=started does not set OC_ERROR");

    /* Now server finishes match and flips room to "ready" */
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.room_state = "ready";
        srv.room_version++;
    }
    CHECK(until(3000, [&] {
        std::lock_guard<std::mutex> lk(srv.mu);
        return srv.chat_200_count == 1 && srv.chat_accepted.size() == 1 && srv.chat_accepted[0] == "~~AFTER 1 M101";
    }), "queued ~~AFTER sent immediately once room returned to ready");

    /* Pump again to verify no duplicate sends after 200 OK */
    until(300, [] { return false; });
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        CHECK(srv.chat_200_count == 1, "no duplicate ~~AFTER sends after 200 OK (count=%d)", srv.chat_200_count);
    }

    /* Phase 3B: Room appears open locally, server answers 409 use_p2p on first POST /chat, then opens -> client retries! */
    hdsvc_game_begin();
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.room_state = "open";
        srv.match_id = "M102";
        srv.force_409_once = true;
        srv.chat_409_count = 0;
        srv.chat_200_count = 0;
        srv.chat_accepted.clear();
        srv.opp_after_line = "~~AFTER 2 M102";
        srv.room_version++;
    }
    CHECK(until(3000, [] { return strcmp(hdsvc_match_id(), "M102") == 0; }), "room view updated to M102");

    oc_after_choose(OC_AFTER_SWITCH);
    CHECK(until(3000, [&] {
        std::lock_guard<std::mutex> lk(srv.mu);
        return srv.chat_409_count >= 1;
    }), "initial ~~AFTER hit 409 use_p2p");
    CHECK(oc_op() != OC_ERROR, "409 use_p2p does not leave oc_op() in OC_ERROR");

    /* Flip room back to ready on server -> client must automatically retry and succeed! */
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.room_state = "ready";
        srv.room_version++;
    }
    CHECK(until(3000, [&] {
        std::lock_guard<std::mutex> lk(srv.mu);
        return srv.chat_200_count == 1 && srv.chat_accepted.size() == 1 && srv.chat_accepted[0] == "~~AFTER 2 M102";
    }), "~~AFTER retried after 409 use_p2p and delivered 200 OK once room opened");
    CHECK(until(3000, [] { return oc_after()->theirs == OC_AFTER_SWITCH; }),
          "opponent's ~~AFTER answer received cleanly (theirs=%d)", oc_after()->theirs);

    /* Phase 3C: hdsvc_game_begin() clears pending ~~AFTER */
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.room_state = "started";
        srv.match_id = "M103";
        srv.chat_200_count = 0;
        srv.chat_accepted.clear();
        srv.opp_after_line.clear();
        srv.room_version++;
    }
    CHECK(until(3000, [] { return strcmp(hdsvc_match_id(), "M103") == 0; }), "room view updated to M103 (started)");
    oc_after_choose(OC_AFTER_REMATCH);
    hdsvc_game_begin();
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.room_state = "open";
        srv.room_version++;
    }
    until(400, [] { return false; });
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        CHECK(srv.chat_200_count == 0, "hdsvc_game_begin() cleared pending ~~AFTER (sent=%d)", srv.chat_200_count);
    }

    /* === Test 5 (B25 + SEC-NET #10): Slot-mapped chat names, own/spec ~~AFTER ignored, non-host ~~START~~ ignored === */
    printf("=== Test 5 (B25 + SEC-NET #10): Chat sender slot mapping & control-line auth ===\n");
    hdsvc_game_begin();
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.room_state = "open";
        srv.match_id = "M200";
        srv.my_slot = 1;
        srv.my_role = "guest";
        srv.chat_accepted.clear();
        srv.opp_after_line.clear();
        srv.extra_chat.clear();
        srv.extra_chat.push_back({1, "~~AFTER 1 M200"});   /* own slot 1 -> MUST NOT set theirs! */
        srv.extra_chat.push_back({4, "~~AFTER 1 M200"});   /* spectator slot 4 -> MUST NOT set theirs! */
        srv.extra_chat.push_back({1, "~~START~~ 55"});     /* guest slot 1 != hostSlot 0 -> MUST NOT set starting! */
        srv.extra_chat.push_back({0, "gg wp"});            /* host slot 0 -> MUST map name="Alice", system=false! */
        srv.room_version++;
    }
    CHECK(until(3000, [] { return strcmp(hdsvc_match_id(), "M200") == 0 && oc_room()->chat_count == 1; }),
          "B25: room view updated with real slot-only chat line");
    CHECK(strcmp(oc_room()->chat[0].name, "Alice") == 0 && !oc_room()->chat[0].system && strcmp(oc_room()->chat[0].text, "gg wp") == 0,
          "B25: slot 0 chat mapped to member display name Alice (got '%s' sys=%d)", oc_room()->chat[0].name, (int)oc_room()->chat[0].system);
    CHECK(oc_after()->theirs == OC_AFTER_NONE,
          "B25/SEC-NET#10: own slot and spectator ~~AFTER ignored (theirs=%d)", oc_after()->theirs);
    CHECK(!oc_room()->starting,
          "B25/SEC-NET#10: non-host ~~START~~ ignored (starting=%d)", (int)oc_room()->starting);

    /* Now host (slot 0) sends ~~START~~ 77 and ~~AFTER 1 M200 -> BOTH accepted cleanly! */
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.extra_chat.push_back({0, "~~START~~ 77"});
        srv.extra_chat.push_back({0, "~~AFTER 1 M200"});
        srv.room_version++;
    }
    CHECK(until(3000, [] { return oc_room()->starting && oc_after()->theirs == OC_AFTER_REMATCH; }),
          "B25/SEC-NET#10: host ~~START~~ and opponent player ~~AFTER accepted");

    /* === Test 6 (B7): No competing held friends poll while room watch is active === */
    printf("=== Test 6 (B7): Non-competing friends poll while room/queue watch active ===\n");
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.friends_held_count = 0;
    }
    until(800, [] { return false; });
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        CHECK(srv.friends_held_count == 0, "B7: zero held friends polls while room watch active (got %d)", srv.friends_held_count);
    }

    /* === Test 7 (D50): Generic 403 WAF is transient; 403 kicked clears room === */
    printf("=== Test 7 (D50): Room watch 403 WAF transient vs explicit kicked ===\n");
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.room_watch_403_mode = 1; /* generic Cloudflare HTML 403 */
    }
    until(700, [] { return false; });
    CHECK(oc_room()->state == OC_READY, "D50: generic HTML 403 on room watch is transient (room stays OC_READY)");
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.room_watch_403_mode = 2; /* JSON 403 kicked */
    }
    CHECK(until(3500, [] { return oc_room()->state == OC_IDLE; }), "D50: explicit 403 code=kicked clears room");
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.room_watch_403_mode = 0;
        srv.my_slot = 0; srv.my_role = "host"; srv.extra_chat.clear();
    }

    /* === Test 8 (B20): Automatic leave + single retry on in_match (room create & queue) === */
    printf("=== Test 8 (B20): in_match recovery (room create + queue + single-retry cap) ===\n");
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.create_in_match_left = 1;
        srv.leave_old999_count = 0;
        srv.create_attempts = 0;
        srv.room_state = "open";
    }
    {
        OcRoomCreate c{}; c.visibility = OC_PUBLIC; c.mode = OC_MODE_1V1; c.max_players = 2;
        oc_room_create(&c);
    }
    CHECK(until(3000, [] { return oc_op() != OC_LOADING; }) && oc_op() == OC_READY && oc_room()->state == OC_READY,
          "B20: room create recovered from in_match via /leave + retry");
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        CHECK(srv.leave_old999_count == 1 && srv.create_attempts == 2,
              "B20: room create left OLD999 once and retried once (leaves=%d attempts=%d)", srv.leave_old999_count, srv.create_attempts);
    }
    oc_room_leave();
    until(500, [] { return oc_room()->state == OC_IDLE; });

    /* Queue in_match recovery + SEC-NET #16 bad nextPollMs clamping (-999 and 1e18) */
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.queue_in_match_left = 1;
        srv.leave_old888_count = 0;
        srv.queue_attempts = 0;
    }
    oc_queue_start(OC_Q_UNRANKED);
    CHECK(until(3000, [] { return oc_queue()->state == OC_READY; }),
          "B20: queue recovered from in_match via /leave + retry");
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        CHECK(srv.leave_old888_count == 1 && srv.queue_attempts == 2,
              "B20: queue left OLD888 once and retried once (leaves=%d attempts=%d)", srv.leave_old888_count, srv.queue_attempts);
    }
    oc_queue_cancel();
    until(200, [] { return false; });

    /* Persistent in_match stops after 1 retry (no infinite loop) */
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.queue_in_match_left = 99;
        srv.leave_old888_count = 0;
        srv.queue_attempts = 0;
    }
    oc_queue_start(OC_Q_UNRANKED);
    CHECK(until(3000, [] { return oc_queue()->state == OC_ERROR; }),
          "B20: persistent in_match fails cleanly after 1 retry");
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        CHECK(srv.leave_old888_count == 1 && srv.queue_attempts == 2,
              "B20: persistent in_match bounded to 1 leave + 2 attempts (leaves=%d attempts=%d)", srv.leave_old888_count, srv.queue_attempts);
        srv.queue_in_match_left = 0;
    }

    /* === Test 9 (C63): Shared g_busyUntil backoff on 503 with Retry-After === */
    printf("=== Test 9 (C63): Shared g_busyUntil backoff across hub watchers ===\n");
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.status_503 = true;
        srv.rooms_public_seen = false;
    }
    oc_status_request();
    CHECK(until(3000, [] { return oc_status()->state == OC_ERROR; }), "C63: status 503 received");
    hdsvc_rooms_poll(-1, 0, false);
    until(250, [] { return false; });
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        CHECK(!srv.rooms_public_seen, "C63: hdsvc_rooms_poll suppressed during g_busyUntil backoff window");
        srv.status_503 = false;
    }

    /* === Test 10 (SEC-NET #9): Path allowlist & CR/LF rejection in np_http_plain === */
    printf("=== Test 10 (SEC-NET #9): URL/header CR/LF rejection & path allowlist ===\n");
    {
        std::string err;
        std::vector<std::string> hdrs;
        int h1 = NpNet::HttpStart("GET", base + "/v1/info\r\nX-Injected: 1", "", hdrs, 2000, &err);
        CHECK(h1 == 0, "SEC-NET#9: np_http_plain rejects CR/LF in URL");
        hdrs.push_back("X-Bad: val\r\nInjected: 1");
        int h2 = NpNet::HttpStart("GET", base + "/v1/info", "", hdrs, 2000, &err);
        CHECK(h2 == 0, "SEC-NET#9: np_http_plain rejects CR/LF in header");
    }
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        srv.bad_path_seen = false;
    }
    oc_profile_request("../../admin");
    until(300, [] { return oc_profile()->state != OC_LOADING; });
    {
        std::lock_guard<std::mutex> lk(srv.mu);
        CHECK(!srv.bad_path_seen, "SEC-NET#9: code_path stripped traversal chars from profile request");
    }

    /* === Test 11 (C61 + D117): Corrupt online.dat -> .bak fallback; 401 -> .lost backup; 401 on delete -> success === */
    printf("=== Test 11 (C61 + D117): .bak parse fallback, 401 .lost backup, 401 delete success ===\n");
    hdsvc_shutdown();
    {
        /* D117: corrupt primary online.dat + valid online.dat.bak */
        std::string mock_bak = mock_dat + ".bak";
        FILE* f = fopen(mock_dat.c_str(), "wb");
        if (f) { fprintf(f, "{corrupt json!!!"); fclose(f); }
        f = fopen(mock_bak.c_str(), "wb");
        if (f) {
            fprintf(f, "{\"token\":\"1234567890123456789012345678901234567890123\",\"name\":\"Alice\",\"code\":\"ALICE#111\",\"base\":\"%s\",\"region\":2,\"relay\":false,\"delay\":5,\"hud\":true,\"rep\":false}",
                    base.c_str());
            fclose(f);
        }
        hdsvc_configure(base.c_str(), "0.1.0", "0123456789abcdef", mock_dir.c_str());
        CHECK(oc_account()->registered && strcmp(oc_account()->name, "Alice") == 0 && oc_account()->input_delay == 5,
              "D117: corrupt online.dat recovered cleanly from online.dat.bak");
    }
    {
        /* C61: 401 backs up online.dat to online.dat.lost and second 401 does NOT overwrite .lost */
        std::string mock_lost = mock_dat + ".lost";
        remove(mock_lost.c_str());
        /* a 401 that only says the token was malformed / missing (a proxy, a cut header) must NOT drop the account */
        {
            std::lock_guard<std::mutex> lk(srv.mu);
            srv.me_401_malformed = true;
        }
        oc_profile_request(nullptr);
        until(1500, [] { return oc_profile()->state != OC_LOADING; });
        CHECK(oc_account()->registered && !file_exists(mock_lost), "server contract: 401 reason malformed_token keeps the account (no .lost)");
        {
            std::lock_guard<std::mutex> lk(srv.mu);
            srv.me_401_malformed = false;
            srv.me_401 = true;
        }
        oc_profile_request(nullptr);
        CHECK(until(3000, [] { return !oc_account()->registered; }), "C61: 401 dropped account in memory");
        CHECK(file_exists(mock_lost), "C61: 401 backed up online.dat to online.dat.lost");
        auto read_file_str = [](const std::string& p) {
            std::string s;
            FILE* f = fopen(p.c_str(), "rb");
            if (!f) return s;
            char b[256]; size_t n;
            while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
            fclose(f);
            return s;
        };
        std::string lost_txt = read_file_str(mock_lost);
        CHECK(lost_txt.find("1234567890123456789012345678901234567890123") != std::string::npos,
              "C61: online.dat.lost preserves the 43-char token");
        /* Trigger a second 401 while already unregistered -> .lost MUST keep the token! */
        oc_profile_request(nullptr);
        until(200, [] { return false; });
        std::string lost_txt2 = read_file_str(mock_lost);
        CHECK(lost_txt2.find("1234567890123456789012345678901234567890123") != std::string::npos,
              "C61: second 401 does not clobber online.dat.lost");
        {
            std::lock_guard<std::mutex> lk(srv.mu);
            srv.me_401 = false;
        }
    }
    {
        /* C61: 401 on oc_delete_account() is treated as success (OC_READY) */
        FILE* f = fopen(mock_dat.c_str(), "wb");
        if (f) {
            fprintf(f, "{\"token\":\"1234567890123456789012345678901234567890123\",\"name\":\"Alice\",\"code\":\"ALICE#111\",\"base\":\"%s\",\"region\":2,\"relay\":false,\"delay\":0,\"hud\":false,\"rep\":false}",
                    base.c_str());
            fclose(f);
        }
        hdsvc_configure(base.c_str(), "0.1.0", "0123456789abcdef", mock_dir.c_str());
        CHECK(oc_account()->registered, "C61: reloaded account for delete-401 test");
        {
            std::lock_guard<std::mutex> lk(srv.mu);
            srv.delete_401 = true;
        }
        oc_delete_account();
        CHECK(until(3000, [] { return oc_op() != OC_LOADING; }) && oc_op() == OC_READY && !oc_account()->registered,
              "C61: 401 on oc_delete_account() treated as OC_READY success");
    }

    hdsvc_shutdown();
    srv.shutdown();
}

/* ======================================================================== */
/* Test 5: Pre-launch audit & SEC-NET hardening regressions                 */
/* ======================================================================== */
static void test_audit_and_security_fixes() {
    printf("=== Test 5: Audit (B4/B8/B11/B12/B16/D33/D36/D39) & SEC-NET (#1/#3/#4/#7/#15) ===\n");

    /* B4 + B8: hdnet_rules_enforce_net forces frozen_stadium=1 and unlock_all=1 unconditionally */
    {
        HdnetRules r;
        hdnet_rules_default(&r);
        CHECK(r.opt[0] == 1 && r.opt[1] == 1, "B4/B8: hdnet_rules_default enables frozen_stadium & unlock_all");
        r.ucf = 0; r.wide = 0; r.opt[0] = 0; r.opt[1] = 0;
        hdnet_rules_enforce_net(&r);
        CHECK(r.ucf == 0 && r.wide == 0 && r.opt[0] == 1 && r.opt[1] == 1,
              "B4/B8: hdnet_rules_enforce_net preserves ucf/wide and forces frozen_stadium=1 & unlock_all=1");
    }

    /* D36: pc_lan_connect_direct trims whitespace and rejects trailing garbage */
    {
        CHECK(pc_lan_connect_direct("  192.168.1.42  ", 0), "D36: pc_lan_connect_direct trims whitespace");
        CHECK(!pc_lan_connect_direct("192.168.1.42 garbage", 0), "D36: pc_lan_connect_direct rejects garbage");
        hdnet_hub_stop();
    }

    /* SEC-NET #7: hdnet_hub_result_json returns 0 when inactive or buffer too small */
    {
        HdnetMatchResult mr{};
        mr.result = 0; mr.winner = 0; mr.stage = 31; mr.frames = 1234; mr.checksum = 0xCAFEBABEu;
        for (int i = 0; i < 4; i++) { mr.placements[i] = i; mr.stocks[i] = 4 - i; mr.chars[i] = i; }
        char tiny[20];
        CHECK(hdnet_hub_result_json(&mr, tiny, sizeof tiny) == 0,
              "SEC-NET #7: hdnet_hub_result_json returns 0 on small buffer");
        CHECK(hdnet_report_json(tiny, sizeof tiny) == 0,
              "SEC-NET #7: hdnet_report_json returns 0 when inactive / small buffer");
    }

    /* SEC-NET #1: hdnet_app_recv guards null pointers / negative max cleanly (returns -1) */
    {
        uint8_t ty = 0;
        uint8_t pl[8];
        CHECK(hdnet_app_recv(nullptr, pl, 8) < 0 && hdnet_app_recv(&ty, nullptr, 8) < 0 &&
              hdnet_app_recv(&ty, pl, -1) < 0,
              "SEC-NET #1: hdnet_app_recv safely rejects null/negative args");
    }

    /* B12 + B16 + D33 + SEC-NET #1/#4: wire-level protocol tests against hdnet_core */
    {
        int host_sock = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in ha{};
        ha.sin_family = AF_INET;
        ha.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ha.sin_port = 0;
        CHECK(host_sock >= 0 && bind(host_sock, (sockaddr*)&ha, sizeof ha) == 0, "wire test host socket bound");
        socklen_t hl = sizeof ha;
        getsockname(host_sock, (sockaddr*)&ha, &hl);
        uint16_t hport = ntohs(ha.sin_port);

        HdnetConfig cfg{};
        cfg.fingerprint = 0x55667788u;
        cfg.name = "Guest";
        cfg.transport = HDNET_TX_UDP;
        cfg.port = 0;
        cfg.no_auth = 1;
        cfg.max_players = 4;
        cfg.max_spectators = 0;
        CHECK(hdnet_init(&cfg, nullptr) == 0, "hdnet_init for protocol security test");
        HdnetAddr haddr = {0x7F000001u, hport};
        CHECK(hdnet_join(&haddr, 0) == 0, "hdnet_join started");

        struct timeval tv{0, 200000};
        setsockopt(host_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        uint8_t rx[256];
        sockaddr_in cli{};
        socklen_t cl = sizeof cli;
        ssize_t rn = -1;
        for (int i = 0; i < 20 && rn <= 0; i++) {
            hdnet_poll();
            rn = recvfrom(host_sock, rx, sizeof rx, 0, (sockaddr*)&cli, &cl);
            if (rn <= 0) usleep(10000);
        }
        CHECK(rn > 28, "received P_JOIN for protocol security test");

        /* SEC-NET #4: R_WELCOME from non-host (slot=2) rejected; R_WELCOME with me=0 rejected */
        auto send_rel = [&](uint8_t sender_slot, uint16_t seq, uint8_t type, const uint8_t* pay, uint8_t len) {
            uint8_t pkt[28 + 4 + 255];
            memset(pkt, 0, sizeof pkt);
            pkt[0] = 'M'; pkt[1] = 'H'; pkt[2] = HDNET_PROTO; pkt[3] = 2; /* P_REL */
            wr32_le(pkt + 4, 0x22334455u);
            wr32_le(pkt + 8, 0x55667788u);
            pkt[12] = sender_slot;
            wr16_le(pkt + 28, seq);
            pkt[30] = type;
            pkt[31] = len;
            if (pay && len > 0) memcpy(pkt + 32, pay, len);
            sendto(host_sock, pkt, (size_t)(32 + len), 0, (sockaddr*)&cli, cl);
        };

        uint8_t wpay[3 + HDNET_NAME_MAX + 4];
        memset(wpay, 0, sizeof wpay);
        wpay[0] = 1; wpay[1] = 4; wpay[2] = 0;
        snprintf((char*)(wpay + 3), HDNET_NAME_MAX, "Host");
        /* B12: host sends ucf=0, wide=0, opt={0,0} -> guest must adopt ucf=0, wide=0 AND enforce opt={1,1}! */
        wpay[3 + HDNET_NAME_MAX + 0] = 0;
        wpay[3 + HDNET_NAME_MAX + 1] = 0;
        wpay[3 + HDNET_NAME_MAX + 2] = 0;
        wpay[3 + HDNET_NAME_MAX + 3] = 0;

        /* SEC-NET #7: while engine is up, hdnet_report_json returns 0 on mid-JSON truncation (cap=80) and >0 on 512 */
        {
            char trunc80[80], okbuf[512];
            CHECK(hdnet_report_json(trunc80, sizeof trunc80) == 0,
                  "SEC-NET #7: hdnet_report_json returns 0 on mid-JSON truncation (cap=80)");
            CHECK(hdnet_report_json(okbuf, sizeof okbuf) > 0 && okbuf[strlen(okbuf) - 1] == '}',
                  "SEC-NET #7: hdnet_report_json produces complete JSON on full buffer");
        }

        /* Non-host sender slot 2 must be ignored */
        send_rel(2, 1, 1 /* R_WELCOME */, wpay, (uint8_t)sizeof wpay);
        for (int i = 0; i < 4; i++) { hdnet_poll(); usleep(5000); }
        CHECK(hdnet_state() == HDNET_JOINING, "SEC-NET #4: R_WELCOME from non-host slot 2 rejected");

        /* Host sender slot 0 assigning me=0 (host's own slot) must be rejected (consumes seq 1) */
        wpay[0] = 0;
        send_rel(0, 1, 1 /* R_WELCOME */, wpay, (uint8_t)sizeof wpay);
        for (int i = 0; i < 4; i++) { hdnet_poll(); usleep(5000); }
        CHECK(hdnet_state() == HDNET_JOINING, "SEC-NET #4: R_WELCOME assigning player slot 0 rejected");

        /* Oversized R_APP (len=250 > RELMAX=200) must be dropped BEFORE rx_expect++ without overflow */
        {
            uint8_t big[250]; memset(big, 0xAB, sizeof big);
            send_rel(0, 2, 0x10 /* R_APP */, big, 250);
            for (int i = 0; i < 4; i++) { hdnet_poll(); usleep(5000); }
            uint8_t ty = 0, outb[8];
            CHECK(hdnet_app_recv(&ty, outb, sizeof outb) < 0, "SEC-NET #1: oversized R_APP (len=250 > RELMAX) dropped");
        }

        /* Valid R_WELCOME from slot 0 with seq=2, me=1 and B12 rules bytes */
        wpay[0] = 1;
        send_rel(0, 2, 1 /* R_WELCOME */, wpay, (uint8_t)sizeof wpay);
        for (int i = 0; i < 10 && hdnet_state() == HDNET_JOINING; i++) { hdnet_poll(); usleep(5000); }
        CHECK(hdnet_state() == HDNET_LOBBY && hdnet_my_slot() == 1, "valid R_WELCOME accepted");
        HdnetRules got_r{};
        CHECK(hdnet_core_get_session_rules(&got_r) == 1 && got_r.ucf == 0 && got_r.wide == 0 &&
              got_r.opt[0] == 1 && got_r.opt[1] == 1,
              "B12+B4+B8: R_WELCOME synced host rules (ucf=0,wide=0) and enforced frozen_stadium=1,unlock_all=1");

        /* Non-host R_KICK (slot=2, type=8) must be rejected! */
        uint8_t kpay[1] = {1};
        send_rel(2, 1, 8 /* R_KICK */, kpay, 1);
        for (int i = 0; i < 4; i++) { hdnet_poll(); usleep(5000); }
        CHECK(hdnet_state() == HDNET_LOBBY, "SEC-NET #4: R_KICK from non-host slot 2 ignored");

        /* Spectator R_BYE(DESYNC) from slot 0x80 (type=5) must be ignored! */
        uint8_t bpay[5];
        bpay[0] = HDNET_END_DESYNC; wr32_le(bpay + 1, 0);
        send_rel(0x80, 1, 5 /* R_BYE */, bpay, 5);
        for (int i = 0; i < 4; i++) { hdnet_poll(); usleep(5000); }
        CHECK(hdnet_state() == HDNET_LOBBY, "B16/SEC-NET #4: spectator R_BYE(DESYNC) ignored");

        /* Build valid 102-byte R_START payload: seed[4] + round[1] + roster[93] + rules[4] */
        uint8_t spay[5 + 93 + 4];
        memset(spay, 0, sizeof spay);
        wr32_le(spay, 0x11111111u);
        spay[4] = 1; /* round */
        spay[5] = 2; /* roster nplayers header (SEC-NET #12 recalculates from present bits) */
        /* Slot 0 entry at spay[6..28] (23 bytes: present + ip[4] + port[2] + name[16]) */
        spay[6] = 1; wr32_le(spay + 7, 0x7F000001u); wr16_le(spay + 11, hport); snprintf((char*)(spay + 13), 16, "Host");
        /* Slot 1 entry at spay[29..51] */
        spay[29] = 1; wr32_le(spay + 30, 0x7F000001u); wr16_le(spay + 34, 12345); snprintf((char*)(spay + 36), 16, "Guest");
        /* Trailing 4 rules bytes */
        spay[98] = 1; spay[99] = 1; spay[100] = 0; spay[101] = 0;

        /* Non-host R_START (slot=2, type=3) must be rejected! */
        send_rel(2, 2, 3 /* R_START */, spay, (uint8_t)sizeof spay);
        for (int i = 0; i < 4; i++) { hdnet_poll(); usleep(5000); }
        CHECK(hdnet_state() == HDNET_LOBBY, "SEC-NET #4: R_START from non-host slot 2 ignored");

        /* Valid host R_START (seq=3) -> HDNET_READY -> host R_BEGIN (seq=4) + hdnet_begin() -> HDNET_RUNNING */
        send_rel(0, 3, 3 /* R_START */, spay, (uint8_t)sizeof spay);
        for (int i = 0; i < 10 && hdnet_state() == HDNET_LOBBY; i++) { hdnet_poll(); usleep(5000); }
        CHECK(hdnet_state() == HDNET_READY, "valid host R_START transitions to HDNET_READY");
        uint8_t beg[1] = {1};
        send_rel(0, 4, 4 /* R_BEGIN */, beg, 1);
        CHECK(hdnet_begin() == 0 && hdnet_state() == HDNET_RUNNING, "host R_BEGIN + hdnet_begin transitions to HDNET_RUNNING");

        /* D33: host sends R_BYE(HDNET_END_LEFT, seq=5) with gone_after=10 while E.frame==0 -> must stay RUNNING! */
        bpay[0] = HDNET_END_LEFT; wr32_le(bpay + 1, 10);
        send_rel(0, 5, 5 /* R_BYE */, bpay, 5);
        for (int i = 0; i < 4; i++) { hdnet_poll(); usleep(5000); }
        CHECK(hdnet_state() == HDNET_RUNNING, "D33: R_BYE with gone_after=10 holds session in HDNET_RUNNING while E.frame < 10");

        /* Now verify B12 version-mismatch rejection text on P_REJECT(HDNET_END_INCOMPATIBLE) */
        hdnet_shutdown();
        CHECK(hdnet_init(&cfg, nullptr) == 0 && hdnet_join(&haddr, 0) == 0, "re-init for B12 P_REJECT test");
        rn = -1;
        for (int i = 0; i < 20 && rn <= 0; i++) {
            hdnet_poll();
            rn = recvfrom(host_sock, rx, sizeof rx, 0, (sockaddr*)&cli, &cl);
            if (rn <= 0) usleep(10000);
        }
        uint8_t rej[29];
        memset(rej, 0, sizeof rej);
        rej[0] = 'M'; rej[1] = 'H'; rej[2] = HDNET_PROTO; rej[3] = 8; /* P_REJECT */
        wr32_le(rej + 8, 0x55667788u);
        rej[28] = HDNET_END_INCOMPATIBLE;
        sendto(host_sock, rej, sizeof rej, 0, (sockaddr*)&cli, cl);
        for (int i = 0; i < 10 && hdnet_state() == HDNET_JOINING; i++) { hdnet_poll(); usleep(5000); }
        CHECK(hdnet_state() == HDNET_ENDED && hdnet_end_reason() == HDNET_END_INCOMPATIBLE &&
              strstr(hdnet_end_text(), "Version mismatch") != nullptr,
              "B12: P_REJECT(INCOMPATIBLE) reports clear version mismatch message ('%s')", hdnet_end_text());

        hdnet_shutdown();
        ::close(host_sock);
    }

    /* SEC-NET #3: Peer::OnPunch ignores punches from unknown addresses while CONNECTED & live */
    {
        struct FakeUdp : NpNet::Udp {
            int sends = 0;
            NpNet::Addr lastTo;
            uint8_t lastPkt[128]{};
            size_t lastLen = 0;
            bool Open(uint16_t) override { return true; }
            void Close() override {}
            bool IsOpen() const override { return true; }
            int SendTo(const NpNet::Addr& to, const void* data, size_t len) override {
                sends++; lastTo = to;
                lastLen = len < sizeof lastPkt ? len : sizeof lastPkt;
                memcpy(lastPkt, data, lastLen);
                return (int)len;
            }
            int RecvFrom(NpNet::Addr*, void*, size_t) override { return 0; }
            uint32_t LocalIp() override { return 0x0A000001u; }
            uint16_t LocalPort() override { return 50001; }
        };
        struct FakeClock { uint64_t t = 1000; uint8_t seed = 0x42; };
        auto fake_now = [](void* c) -> uint64_t { return ((FakeClock*)c)->t; };
        auto fake_rng = [](void* c, void* out, size_t n) -> bool {
            FakeClock* fc = (FakeClock*)c;
            uint8_t* b = (uint8_t*)out;
            for (size_t i = 0; i < n; i++) b[i] = (uint8_t)(fc->seed++ + i * 7);
            return true;
        };
        FakeUdp ua, ub;
        FakeClock ca, cb; cb.seed = 0x99;
        NpNet::Env ea, eb;
        ea.udp = &ua; ea.now = fake_now; ea.nowCtx = &ca; ea.random = fake_rng; ea.randomCtx = &ca;
        eb.udp = &ub; eb.now = fake_now; eb.nowCtx = &cb; eb.random = fake_rng; eb.randomCtx = &cb;
        NpNet::Addr addrA = NpNet::MakeAddr(10, 0, 0, 1, 50001);
        NpNet::Addr addrB = NpNet::MakeAddr(10, 0, 0, 2, 50002);
        NpNet::Addr attacker = NpNet::MakeAddr(10, 0, 0, 99, 59999);
        NpNet::PeerParams pa, pb;
        pa.mySlot = 0; pa.peerSlot = 1; pa.cookie = 0x13572468u;
        pb.mySlot = 1; pb.peerSlot = 0; pb.cookie = 0x13572468u;
        for (int i = 0; i < 32; i++) { pa.key[i] = (uint8_t)(i + 1); pb.key[i] = (uint8_t)(i + 1); }
        pa.cands[0] = NpNet::Candidate(addrB, NpNet::CAND_PUBLIC); pa.nCands = 1;
        pb.cands[0] = NpNet::Candidate(addrA, NpNet::CAND_PUBLIC); pb.nCands = 1;
        NpNet::Peer pA, pB;
        CHECK(pA.Begin(&ea, pa) && pB.Begin(&eb, pb), "SEC-NET #3: peers begun");
        for (int step = 0; step < 10 && (!pA.Established() || !pB.Established()); step++) {
            ca.t += 100; cb.t += 100;
            ua.lastLen = 0; pA.Tick();
            if (ua.lastLen > 0) pB.OnPacket(addrA, ua.lastPkt, ua.lastLen, false);
            ub.lastLen = 0; pB.Tick();
            if (ub.lastLen > 0) pA.OnPacket(addrB, ub.lastPkt, ub.lastLen, false);
        }
        CHECK(pA.Connected() && pB.Connected(), "SEC-NET #3: A and B connected");
        /* Forge an authentic-looking PUNCH from attacker address while A is CONNECTED and live */
        uint8_t punch_pkt[64];
        ub.lastLen = 0;
        pB.Restart();
        cb.t += 10; pB.Tick();
        CHECK(ub.lastLen > 0 && ub.lastLen <= sizeof punch_pkt, "captured fresh PUNCH from B");
        memcpy(punch_pkt, ub.lastPkt, ub.lastLen);
        int sends_before = ua.sends;
        NpNet::Addr path_before = pA.Path().addr;
        bool acc = pA.OnPacket(attacker, punch_pkt, ub.lastLen, false);
        CHECK(!acc && ua.sends == sends_before && pA.Path().addr == path_before,
              "SEC-NET #3: live CONNECTED Peer rejected PUNCH from unknown address without echoing (acc=%d sends=%d->%d)",
              (int)acc, sends_before, ua.sends);
    }

    /* SEC-NET #15: TurnClient::LongTermKey clamps oversized inputs cleanly without overflow */
    {
        std::string huge(400, 'A');
        uint8_t k1[16]{}, k2[16]{};
        NpNet::TurnClient::LongTermKey(k1, huge.c_str(), huge.c_str(), huge.c_str());
        NpNet::TurnClient::LongTermKey(k2, huge.c_str(), huge.c_str(), huge.c_str());
        CHECK(memcmp(k1, k2, 16) == 0, "SEC-NET #15: TurnClient::LongTermKey safe & deterministic on oversized strings");
    }
}

int main(int argc, char** argv) {
    const char* fake_base = argc > 1 ? argv[1] : "-";
    std::string tmp_root = argc > 2 ? argv[2] : "/tmp/hdnet_gold_fix_test";
    test_vlink_lifecycle();
    test_r_welcome_bounds();
    test_audit_and_security_fixes();
    test_hdsvc_persistence_and_after(fake_base, tmp_root);
    printf("hdnet_gold_fix_test: %d failure(s)\n", g_fails);
    return g_fails ? 1 : 0;
}
