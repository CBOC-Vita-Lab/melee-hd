// The LAN lobby API (src/pc/net_lan.h) for the host test programs that link the OS layer without the game's netplay (melee_host32_selftest, the GX scene driver).
// The game executable gets the real ones from platforms/vita-hd/net/hdnet_hub.cpp (the lobby on hdnet).
#include <pc/net_lan.h>
bool pc_lan_discovery_unavailable(void) { return false; }
bool pc_lan_full(void) { return false; }
bool pc_lan_is_host(void) { return false; }
const char* pc_lan_local_name(void) { return ""; }
int pc_lan_peers(PcLanPeer* out, int max) { (void)out; (void)max; return 0; }
void pc_lan_poll(void) {}
uint32_t pc_lan_seed(void) { return 0; }
void pc_lan_start(void) {}
int32_t pc_lan_start_frame(void) { return 0; }
bool pc_lan_start_match(void) { return false; }
int pc_lan_state(const char** why) { if (why) *why = ""; return 0; }
void pc_lan_stop(void) {}
