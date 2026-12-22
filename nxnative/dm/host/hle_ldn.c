// Local play over a LAN (DM_LAN=1): nifm and nn::ldn as Atmosphère's ldn_mitm makes them, so the game plays "local wireless" with Switches that run ldn_mitm, and with other ports.
// Offline (the default) nifm reports no network and ldn fails to initialize: the game takes its offline branch, as before.
#include "hle.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

void dm_guest_sleep_ns(int64_t ns);   // hle_thread.c
// DM_LAN_TRACE=1 (as hle_socket.c): one line per nifm / ldn query with its result
static int ldn_trace(void) { static int t = -1; if (t < 0) { const char *e = getenv("DM_LAN_TRACE"); t = e && *e == '1'; } return t; }
#define LT(...) do { if (ldn_trace()) LOG("[lan] " __VA_ARGS__); } while (0)

// Local play over the LAN only for a game whose profile sets DM_LAN=1 (as main): without it no Multiplayer tab and no nifm / ldn change. The pause menu's Local Play
// toggle opens it (it starts held; front_android.c turns it on at start unless settings.txt has lan=0 from an earlier run)
int dm_lan_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_LAN"); on = e && *e == '1'; if (on) LOG("[lan] local play over the LAN is on (DM_LAN=1; Local Play in the pause menu)"); } return on; }
// The pause menu's Multiplayer tab holds local play while Local Play is off (front_android.c): no new scan, network or connection, and turning it off ends the one in
// progress (lan_end, below): a station leaves its room, a host closes its room, and port 11452 is closed until Local Play is on again
static _Atomic int g_lan_held = 1;
static _Atomic int g_lan_used;   // Local Play was on at some time in this run
static void lan_end(void), lan_reopen(void);
void dm_lan_hold(int held) {
    if (!held && dm_lan_on()) atomic_store(&g_lan_used, 1);
    if (dm_lan_on() && atomic_exchange(&g_lan_held, held != 0) != (held != 0)) {
        LOG("[lan] local play %s from the pause menu", held ? "held" : "resumed");
        if (held) lan_end(); else lan_reopen();
    }
}
int dm_lan_held(void) { return atomic_load(&g_lan_held); }
// The game's sockets are the host's once Local Play was turned on in this run, and stay so (a socket the game holds is not cut when Local Play goes off); before
// that they are offline, as in a game without local play
int dm_lan_live(void) { return dm_lan_on() && atomic_load(&g_lan_used); }
static int lan_open(void) { return dm_lan_on() && !atomic_load(&g_lan_held); }
// Local Play on: nifm's local network, parental controls' free communication and play history follow it (hle_misc.c, hle_friends.c, hle_offline.c), so with Local Play
// off the game sees the same offline answers as without DM_LAN on main
int dm_lan_active(void) { return lan_open(); }

// The device's own IPv4 address and subnet mask (network byte order) on the LAN: Wi-Fi (wlan*, Darwin en0) first, else the first other interface that is up, not loopback and
// can broadcast. 0 when there is none
int dm_lan_addr(uint32_t *ip, uint32_t *mask) {
    struct ifaddrs *l, *best = NULL; *ip = *mask = 0;
    if (getifaddrs(&l)) return 0;
    for (struct ifaddrs *i = l; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP) || i->ifa_flags & IFF_LOOPBACK || !i->ifa_netmask) continue;
        int wifi = !strncmp(i->ifa_name, "wlan", 4) || !strcmp(i->ifa_name, "en0");
        if (wifi) { best = i; break; }
        if (!best && i->ifa_flags & IFF_BROADCAST) best = i;
    }
    if (best) { *ip = ((struct sockaddr_in *)best->ifa_addr)->sin_addr.s_addr; *mask = ((struct sockaddr_in *)best->ifa_netmask)->sin_addr.s_addr; }
    freeifaddrs(l);
    return *ip != 0;
}

// ---------- nifm: offline, or with the LAN on, a local network mode request is granted (the LAN is the local network) ----------
// An internet request stays refused in both modes: online play is out of scope, and ldn needs only the local mode. IP queries give the device's LAN address with the LAN on
static _Atomic int g_nifm_local, g_nifm_req;
static int nifm_up(void) { return dm_lan_active() && g_nifm_local && g_nifm_req; }
HLE_FORCE("_ZN2nn4nifm10InitializeEv", "connects to the nifm network management service; creates no session", Result, h_nifm_Initialize, void) { return RES_OK; }
HLE_FORCE("_ZN2nn4nifm19SetLocalNetworkModeEb", "local network mode: remembered (granted with the LAN on)", void, h_nifm_LocalMode, unsigned on) {
    g_nifm_local = on & 1; if (dm_lan_active()) LOG("[lan] nifm local network mode %s", g_nifm_local ? "on" : "off");
}
HLE_FORCE("_ZN2nn4nifm20SubmitNetworkRequestEv", "network request: granted for the local network mode with the LAN on, else not submitted", void, h_nifm_Submit, void) { g_nifm_req = 1; }
HLE_FORCE("_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv", "network request: granted for the local network mode with the LAN on, else not submitted (returns at once)", void, h_nifm_SubmitWait, void) {
    g_nifm_req = 1; if (dm_lan_active()) LOG("[lan] nifm request (%s): %s", g_nifm_local ? "local" : "internet", nifm_up() ? "granted" : "refused");
}
HLE_FORCE("_ZN2nn4nifm20CancelNetworkRequestEv", "network request cancelled", void, h_nifm_Cancel, void) { g_nifm_req = 0; }
HLE_FORCE("_ZN2nn4nifm22IsNetworkRequestOnHoldEv", "the request is never on hold", int, h_nifm_OnHold, void) { return 0; }
HLE_FORCE("_ZN2nn4nifm18IsNetworkAvailableEv", "network available: only a granted local network request with the LAN on", int, h_nifm_Available, void) { static int last = -1; if (last != nifm_up()) LT("nifm IsNetworkAvailable -> %d", nifm_up()); last = nifm_up(); return nifm_up(); }
HLE_FORCE("_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", "reports failure, shows no system network screen", Result, h_nifm_HandleErr, void) { return nifm_up() ? RES_OK : RES_FAIL; }
static Result nifm_ipcfg(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d, uint32_t *e) {
    uint32_t *p[5] = {a, b, c, d, e}; for (int i = 0; i < 5; i++) if (p[i]) *p[i] = 0;
    uint32_t ip, mask; if (!dm_lan_active() || !dm_lan_addr(&ip, &mask)) return RES_FAIL;
    LT("nifm IP configuration: %08x / %08x", ntohl(ip), ntohl(mask));
    if (a) *a = ip; if (b) *b = mask; if (c) *c = (ip & mask) | htonl(1);   // the gateway is not used by local play: the subnet's first address
    return RES_OK;
}
HLE_FORCE("_ZN2nn4nifm22GetCurrentIpConfigInfoEP7in_addrS2_S2_S2_S2_", "IP configuration: the LAN address with the LAN on, else none", Result, h_nifm_IpCfg,
          uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d, uint32_t *e) { return nifm_ipcfg(a, b, c, d, e); }
// SDK 10's functions of the same name take socket::InAddr / in_addr, exactly the other way round from the generation above (Super Mario 3D World + Bowser's Fury)
HLE_FORCE("_ZN2nn4nifm22GetCurrentIpConfigInfoEPNS_6socket6InAddrES3_S3_S3_S3_", "IP configuration: the LAN address with the LAN on, else none (SDK 10 overload)", Result, h_nifm_IpCfg10,
          uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d, uint32_t *e) { return nifm_ipcfg(a, b, c, d, e); }
HLE_FORCE("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE", "IP address: the LAN address with the LAN on, else none", Result, h_nifm_GetIp, uint32_t *a) { return nifm_ipcfg(a, 0, 0, 0, 0); }
HLE_FORCE("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr", "IP address: the LAN address with the LAN on, else none (SDK 10 overload)", Result, h_nifm_GetIp10, uint32_t *a) {
    return nifm_ipcfg(a, 0, 0, 0, 0);
}

// ---------- ldn: the local-wireless network as ldn_mitm makes it on the LAN (github.com/spacemeowx2/ldn_mitm, lan_discovery.cpp / lan_protocol.cpp; Ryujinx's LdnMitm is the same) ----------
// Every player keeps a UDP socket on port 11452. A station scans by broadcasting an empty Scan packet to the subnet's broadcast address; each access point (the host of a network)
// answers with its NetworkInfo (ScanResp) and the station keeps the answers of one second. The station then connects over TCP to the host's port 11452 and sends its NodeInfo (Connect);
// the host gives it the next free node (1–7) and sends the whole NetworkInfo (SyncNetwork) to every station whenever a node joins or leaves or the advertise data changes. The game's own
// traffic (Pia) then goes over the LAN with the players' real addresses, which the NetworkInfo's nodes carry. Packets: a 12-byte header (magic 0x11451400, type, compressed flag,
// length, length before compression), then the body, its zero runs compressed (a 0 byte followed by the number of further zeros). Node addresses are in host byte order (as
// nn::ldn's Ipv4Address); a node's MAC address is 02:00 followed by that address's four bytes in memory order, the network's BSSID is its host's.
// The game calls nn::ldn (the SDK's client functions) and the host answers them here, so the structures are the SDK's (the same as the service's: NetworkInfo 0x480 bytes).
enum { LDN_PORT = 11452, LDN_NODES = 8, LDN_ADV_MAX = 384, LDN_SCAN_MAX = 16 };
enum { ST_NONE, ST_INIT, ST_AP, ST_AP_CREATED, ST_STA, ST_STA_CONNECTED, ST_ERROR };   // nn::ldn::State
enum { PK_SCAN, PK_SCAN_RESP, PK_CONNECT, PK_SYNC };
#define LDN_MAGIC 0x11451400u
#define R_LDN_STATE 0x40CBu                              // nn::ldn (module 203) description 32: the call is not valid in this state
#define R_MITM(d) (0xFDu | (uint32_t)(d) << 9)           // ldn_mitm's own results (module 253), returned where it returns them
#pragma pack(push, 1)
typedef struct { uint32_t magic; uint8_t type, compressed; uint16_t length, decompress_length; uint8_t reserved[2]; } lan_hdr;
#pragma pack(pop)
typedef struct { uint8_t raw[6]; } ldn_mac;
typedef struct { uint8_t length; char raw[33]; } ldn_ssid;
typedef struct { ldn_mac bssid; ldn_ssid ssid; int16_t channel; int8_t link_level; uint8_t network_type; uint32_t unk; } ldn_common;
typedef struct { uint32_t ipv4; ldn_mac mac; int8_t node_id, connected; char user_name[33]; uint8_t unk1; int16_t lc_version; uint8_t unk2[16]; } ldn_node;
typedef struct { uint8_t random[16]; uint16_t security_mode; uint8_t accept_policy, unk1[3], node_count_max, node_count; ldn_node nodes[LDN_NODES]; uint16_t unk2, adv_size;
                 uint8_t adv[LDN_ADV_MAX]; uint8_t unk3[148]; } ldn_ldn;
typedef struct { uint64_t lc_id; uint8_t unk1[2]; uint16_t scene_id; uint8_t unk2[4]; } ldn_intent;
typedef struct { uint64_t high, low; } ldn_session;
typedef struct { ldn_intent intent; ldn_session session; } ldn_netid;
typedef struct { ldn_netid id; ldn_common common; ldn_ldn ldn; } ldn_info;
typedef struct { uint16_t security_mode, passphrase_size; uint8_t passphrase[64]; } ldn_secconf;
typedef struct { char user_name[33]; uint8_t unk[15]; } ldn_userconf;
typedef struct { ldn_intent intent; uint16_t channel; uint8_t node_count_max, unk1; uint16_t lc_version; uint8_t unk2[10]; } ldn_netconf;
typedef struct { uint8_t random[16]; ldn_session session; } ldn_secparam;
typedef struct { ldn_netid id; uint32_t network_type; ldn_mac bssid; ldn_ssid ssid; uint8_t unk[16]; uint32_t flag; } ldn_filter;
_Static_assert(sizeof(lan_hdr) == 12 && sizeof(ldn_node) == 0x40 && sizeof(ldn_common) == 0x30 && sizeof(ldn_ldn) == 0x430, "ldn layouts");
_Static_assert(sizeof(ldn_info) == 0x480 && sizeof(ldn_filter) == 0x60 && sizeof(ldn_netconf) == 0x20 && sizeof(ldn_userconf) == 0x30 && sizeof(ldn_secconf) == 0x44, "ldn layouts");

// One TCP or UDP endpoint with its reassembly buffer (TCP delivers packets in pieces)
typedef struct { int fd; uint8_t buf[2048]; int n; } lan_sock;
typedef struct { lan_sock s; int status; } lan_station;   // status: 0 free, 1 accepted (waiting for its Connect), 2 connected
static pthread_mutex_t g_lmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_lthr; static _Atomic int g_lrun;
static _Atomic int g_state; static int g_reason, g_inited;
static void *g_ev;                                         // the game's state change event (AttachStateChangeEvent)
static lan_sock g_udp = {.fd = -1}, g_tcp = {.fd = -1};    // g_tcp: the host's listening socket, or a station's connection to its host
// the host's stations: node i + 1. A free one's fd is -1, not 0: stations_reset closes every slot, and a zero fd closed fd 0, which open() then handed to the game's next
// file (Pokémon Sword's Y-Comm: a font opened as fd 0 read as the null handle, its buffer stayed empty, SIGSEGV at main+0x1890804)
static lan_station g_sta[LDN_NODES - 1] = {[0 ... LDN_NODES - 2] = {.s = {.fd = -1}}};
static ldn_info g_info;                                    // the network: the host's own, a station's as last synced
// The networks found: each answer, or advertise data a host pushed, replaces its network's entry (same BSSID) and its time. A scan lists those heard from in the last
// LDN_SCAN_KEEP_MS, so a network that went away drops out after that
enum { LDN_SCAN_KEEP_MS = 2000 };
static ldn_info g_scan[LDN_SCAN_MAX]; static int64_t g_scan_ms[LDN_SCAN_MAX]; static int g_nscan;
static uint32_t g_ip, g_mask;                              // this device, network byte order
// An address on this device's subnet (network byte order), not this device, the subnet's own address nor its broadcast address. Only those are scanned, sent advertise
// data, connected to or given the game's broadcasts (dm_lan_peers): an answer from elsewhere, or a node list naming an address elsewhere, does not make this device send there
static int lan_local(uint32_t a) { return a && g_mask && a != g_ip && (a & g_mask) == (g_ip & g_mask) && (a & ~g_mask) && (a | g_mask) != 0xffffffffu; }
// Devices that scanned or answered lately (network byte order, on this subnet only). Wi-Fi delivers broadcasts late (at the access point's DTIM beacon) or drops them, so a scan
// also goes to each of these directly, and a host sends them its new advertise data as soon as the game sets it. One not heard from in LDN_PEER_KEEP_MS drops out; with the list
// full, a new one replaces the one heard from longest ago; Local Play off and ldn Finalize empty it
enum { LDN_PEER_KEEP_MS = 10000 };
static uint32_t g_peer[LDN_SCAN_MAX]; static int64_t g_peer_ms[LDN_SCAN_MAX]; static int g_npeer;
static int64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static void peer_add(uint32_t ip) {
    if (!lan_local(ip)) return;
    int p = 0, old = 0; while (p < g_npeer && g_peer[p] != ip) { if (g_peer_ms[p] < g_peer_ms[old]) old = p; p++; }
    if (p == g_npeer) { if (p < LDN_SCAN_MAX) g_npeer++; else p = old; }
    g_peer[p] = ip; g_peer_ms[p] = now_ms();
}
static void peer_expire(int64_t now) {
    int j = 0;
    for (int i = 0; i < g_npeer; i++) if (now - g_peer_ms[i] <= LDN_PEER_KEEP_MS) { g_peer[j] = g_peer[i]; g_peer_ms[j] = g_peer_ms[i]; j++; }
    g_npeer = j;
}
static void scan_expire(int64_t now) {
    int j = 0;
    for (int i = 0; i < g_nscan; i++) if (now - g_scan_ms[i] <= LDN_SCAN_KEEP_MS) { g_scan[j] = g_scan[i]; g_scan_ms[j] = g_scan_ms[i]; j++; }
    g_nscan = j;
}
static uint8_t g_last_conn[LDN_NODES];

static _Atomic int g_lan_ver;                              // counts changes of the state and the nodes: the pause menu's Multiplayer tab draws again when it moves

static void ev_signal(void) { if (g_ev) hle_signal_system_event(g_ev); }
static void set_state(int s) { if (g_state != s) { LOG("[lan] ldn state %d -> %d", (int)g_state, s); atomic_fetch_add(&g_lan_ver, 1); } g_state = s; ev_signal(); }
static void sock_close(lan_sock *s) { if (s->fd >= 0) close(s->fd); s->fd = -1; s->n = 0; }

// Zero-run compression as lan_protocol.cpp has it: fails (the body goes uncompressed) when the result is not smaller than the input
static int lan_compress(const uint8_t *in, int n, uint8_t *out, int cap) {
    int i = 0, o = 0;
    while (i < n && o < cap) {
        uint8_t c = in[i++];
        if (c) { out[o++] = c; continue; }
        int run = 0; while (i < n && !in[i] && run < 255) { run++; i++; }
        out[o++] = 0; if (o == cap) return -1;
        out[o++] = (uint8_t)run;
    }
    return i == n ? o : -1;
}
static int lan_decompress(const uint8_t *in, int n, uint8_t *out, int cap) {
    int i = 0, o = 0;
    while (i < n && o < cap) {
        uint8_t c = in[i++]; out[o++] = c;
        if (c) continue;
        if (i == n) return -1;
        for (int k = in[i++]; k > 0 && o < cap; k--) out[o++] = 0;
    }
    return i == n ? o : -1;
}
static int lan_send(lan_sock *s, int type, const void *body, int n, const struct sockaddr_in *to) {
    uint8_t pk[sizeof(lan_hdr) + sizeof(ldn_info)]; lan_hdr h = {LDN_MAGIC, (uint8_t)type, 0, (uint16_t)n, 0, {0}};
    if (s->fd < 0 || n > (int)sizeof(ldn_info)) return -1;
    int c = n ? lan_compress(body, n, pk + sizeof h, n) : -1;
    if (c >= 0) { h.compressed = 1; h.decompress_length = (uint16_t)n; h.length = (uint16_t)c; } else if (n) memcpy(pk + sizeof h, body, n);
    memcpy(pk, &h, sizeof h);
    int len = (int)sizeof h + h.length;
    return to ? (int)sendto(s->fd, pk, len, 0, (const void *)to, sizeof *to) : (int)send(s->fd, pk, len, MSG_NOSIGNAL);
}
// Read what is waiting; for each whole packet call fn(type, body, length, sender). Returns -1 when the connection closed or failed
typedef void (*lan_fn)(lan_sock *s, int type, const uint8_t *b, int n, const struct sockaddr_in *from);
static int lan_recv(lan_sock *s, int dgram, lan_fn fn) {
    struct sockaddr_in from; socklen_t fl = sizeof from; memset(&from, 0, sizeof from);
    ssize_t r = dgram ? recvfrom(s->fd, s->buf, sizeof s->buf, MSG_DONTWAIT, (void *)&from, &fl) : recv(s->fd, s->buf + s->n, sizeof s->buf - s->n, MSG_DONTWAIT);
    if (r == 0 && !dgram) return -1;
    if (r < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? 0 : -1;
    s->n = dgram ? (int)r : s->n + (int)r;
    while (s->n >= (int)sizeof(lan_hdr)) {
        lan_hdr h; memcpy(&h, s->buf, sizeof h);
        if (h.magic != LDN_MAGIC || sizeof h + h.length > sizeof s->buf) { s->n = 0; break; }   // not ours: dropped (lan_protocol.cpp does the same)
        int tot = (int)sizeof h + h.length; if (s->n < tot) break;
        uint8_t body[sizeof(ldn_info) + 64]; int bn = h.length;
        if (h.compressed) bn = lan_decompress(s->buf + sizeof h, h.length, body, sizeof body);
        else if (bn <= (int)sizeof body) memcpy(body, s->buf + sizeof h, bn); else bn = -1;
        if (bn >= 0 && (!h.compressed || bn == h.decompress_length)) fn(s, h.type, body, bn, &from);
        memmove(s->buf, s->buf + tot, s->n - tot); s->n -= tot;
        if (dgram) break;
    }
    if (dgram) s->n = 0;
    return 0;
}

// Trace: the advertise data as hex, only when it differs from the last dump with the same label, so a scan every second does not repeat it
static void adv_dump(const char *what, const char *who, const uint8_t *d, unsigned n) {
    static uint8_t last[2][LDN_ADV_MAX]; static unsigned last_n[2] = {~0u, ~0u};
    int slot = what[0] == 's'; if (n > LDN_ADV_MAX) n = LDN_ADV_MAX;
    if (last_n[slot] == n && !memcmp(last[slot], d, n)) return;
    memcpy(last[slot], d, n); last_n[slot] = n;
    char hex[LDN_ADV_MAX * 2 + 1]; for (unsigned i = 0; i < n; i++) sprintf(hex + i * 2, "%02x", d[i]); hex[n * 2] = 0;
    LOG("[lan] %s %s: advertise data %u bytes: %s", what, who, n, hex);
}
static void fake_mac(ldn_mac *m) { uint32_t ip = ntohl(g_ip); m->raw[0] = 2; m->raw[1] = 0; memcpy(m->raw + 2, &ip, 4); }
// The pause menu's User Name (dm_lan_set_name): when set, it is the name every player sees in place of the game's own
static char g_lan_name[33];
static ldn_node g_me;   // a station's node as it last sent it to the host, for a rename while joined
static void own_node(ldn_node *n, const ldn_userconf *u, int ver) {
    memset(n, 0, sizeof *n); n->ipv4 = ntohl(g_ip); fake_mac(&n->mac); n->connected = 1; n->lc_version = (int16_t)ver;
    if (g_lan_name[0]) memcpy(n->user_name, g_lan_name, 33); else { memcpy(n->user_name, u->user_name, 32); n->user_name[32] = 0; }
}
static void node_changes(void) {   // the event fires when a node joined or left (lan_discovery.cpp isNodeStateChanged)
    int ch = 0;
    for (int i = 0; i < LDN_NODES; i++) if ((uint8_t)g_info.ldn.nodes[i].connected != g_last_conn[i]) { g_last_conn[i] = g_info.ldn.nodes[i].connected; ch = 1; }
    if (ch) { LOG("[lan] ldn nodes: %d of %d connected", g_info.ldn.node_count, g_info.ldn.node_count_max); atomic_fetch_add(&g_lan_ver, 1); ev_signal(); }
}

// The other connected nodes' addresses (network byte order, this device left out) and this device's broadcast address, for hle_socket.c's broadcast-to-unicast send.
// Returns -1 when the lock is busy (the caller keeps what it had), else the count; 0 with no network up
// A local play network is up: a room hosted here or joined (hle_socket.c's counts line)
int dm_lan_net_up(void) { int s = g_state; return s == ST_AP_CREATED || s == ST_STA_CONNECTED; }
int dm_lan_peers(uint32_t *out, int max, uint32_t *bcast) {
    if (pthread_mutex_trylock(&g_lmu)) return -1;
    int k = 0;
    *bcast = g_ip | ~g_mask;
    if (g_state == ST_AP_CREATED || g_state == ST_STA_CONNECTED)
        for (int i = 0; i < LDN_NODES && k < max; i++) {
            const ldn_node *n = &g_info.ldn.nodes[i]; uint32_t a = htonl(n->ipv4);
            if (n->connected && lan_local(a)) out[k++] = a;
        }
    pthread_mutex_unlock(&g_lmu);
    return k;
}
// What the pause menu's Multiplayer tab shows: the ldn state (nn::ldn::State), the players connected and the most the network takes, this device's LAN address (network byte
// order, 0 with no Wi-Fi; looked up again every two seconds), each node's user name ("" for a free node) and LAN address (network byte order). Node 0 is the host.
// Returns a count that changes whenever any of these changes
int dm_lan_view(int *state, int *count, int *max, uint32_t *ip, char names[LDN_NODES][33], uint32_t ips[LDN_NODES]) {
    static uint32_t s_ip; static int s_ip_ver; static struct timespec s_last;
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    if (!s_last.tv_sec || now.tv_sec - s_last.tv_sec >= 2) {
        uint32_t a, m; dm_lan_addr(&a, &m); s_last = now; if (!s_last.tv_sec) s_last.tv_sec = 1;
        if (a != s_ip) { s_ip = a; s_ip_ver++; }
    }
    *ip = s_ip;
    pthread_mutex_lock(&g_lmu);
    *state = g_state;
    int on = g_state == ST_AP_CREATED || g_state == ST_STA_CONNECTED;
    *count = on ? g_info.ldn.node_count : 0; *max = on ? g_info.ldn.node_count_max : 0;
    for (int i = 0; i < LDN_NODES; i++) {
        const ldn_node *n = &g_info.ldn.nodes[i];
        if (on && n->connected) { memcpy(names[i], n->user_name, 32); names[i][32] = 0; if (!names[i][0]) strcpy(names[i], "Player"); ips[i] = htonl(n->ipv4); }
        else { names[i][0] = 0; ips[i] = 0; }
    }
    pthread_mutex_unlock(&g_lmu);
    return atomic_load(&g_lan_ver) + s_ip_ver * 31;
}
static void host_sync(void) {   // the host: node slots from the stations, then the NetworkInfo to every connected station
    int n = 0;
    for (int i = 0; i < LDN_NODES - 1; i++) { ldn_node *nd = &g_info.ldn.nodes[i + 1]; nd->node_id = (int8_t)(i + 1); nd->connected = g_sta[i].status == 2; n += nd->connected; }
    g_info.ldn.node_count = (uint8_t)(n + 1);
    for (int i = 0; i < LDN_NODES - 1; i++) if (g_sta[i].status == 2 && lan_send(&g_sta[i].s, PK_SYNC, &g_info, sizeof g_info, NULL) < 0) LOG("[RED] [lan] SyncNetwork to node %d failed", i + 1);
    node_changes();
}
// The pause menu's User Name: kept for the next network or connection, and sent now when there is one. The host puts it in node 0 and sends the NetworkInfo to every
// station; a joined station sends its node again (a second Connect), and the host passes it on. One small packet per rename: nothing is sent while the name stays
// A Switch user's nickname holds at most 10 characters, and the User Name keeps the same limit: the string is cut after its 10th character (UTF-8 code point)
void dm_lan_name_cut(char *s) { int n = 0; for (char *p = s; *p; p++) if ((*p & 0xC0) != 0x80 && ++n > 10) { *p = 0; break; } }
void dm_lan_set_name(const char *name) {
    pthread_mutex_lock(&g_lmu);
    memset(g_lan_name, 0, sizeof g_lan_name); if (name) strncpy(g_lan_name, name, 32); dm_lan_name_cut(g_lan_name);
    if (g_lan_name[0] && g_state == ST_AP_CREATED) { memcpy(g_info.ldn.nodes[0].user_name, g_lan_name, 33); atomic_fetch_add(&g_lan_ver, 1); host_sync(); }
    else if (g_lan_name[0] && g_state == ST_STA_CONNECTED && g_tcp.fd >= 0) {
        memcpy(g_me.user_name, g_lan_name, 33);
        if (lan_send(&g_tcp, PK_CONNECT, &g_me, sizeof g_me, NULL) < 0) LOG("[RED] [lan] the new name did not reach the host");
    }
    pthread_mutex_unlock(&g_lmu);
    LOG("[lan] user name '%s' from the pause menu", name ? name : "");
}
// The User Name for nn::account::GetNickname (hle_account.c): the game's own player name is the same name; "" when the player has not typed one
void dm_lan_get_name(char out[33]) { pthread_mutex_lock(&g_lmu); memcpy(out, g_lan_name, 33); pthread_mutex_unlock(&g_lmu); }
// The pause menu's Kick (the host only): the station's connection is closed, so its game sees the network lost, and the others get the NetworkInfo without it
int dm_lan_kick(int node) {
    int ok = 0;
    pthread_mutex_lock(&g_lmu);
    if (g_state == ST_AP_CREATED && node >= 1 && node < LDN_NODES && g_sta[node - 1].status == 2) {
        LOG("[lan] node %d kicked from the pause menu (%.32s)", node, g_info.ldn.nodes[node].user_name);
        sock_close(&g_sta[node - 1].s); g_sta[node - 1].status = 0; host_sync(); ok = 1;
    }
    pthread_mutex_unlock(&g_lmu);
    return ok;
}
static void on_udp(lan_sock *s, int type, const uint8_t *b, int n, const struct sockaddr_in *from) {
    // The scan broadcast comes back to the sender: a device never answers its own scan nor lists its own network, as a Switch never finds itself
    // (Pokémon Sword dereferenced null a few seconds after its scans returned its own network)
    if (from->sin_addr.s_addr == g_ip) return;
    if (!lan_local(from->sin_addr.s_addr)) return;   // a scan or an answer from outside this device's subnet is not taken (lan_local)
    if (type == PK_SCAN) {   // logged when the scanner or the outcome changes: a device that others do not find shows here whether their scans arrive and are answered
        static uint32_t s_from; static int s_out = -1;
        peer_add(from->sin_addr.s_addr);
        int out = g_state != ST_AP_CREATED ? 0 : lan_send(s, PK_SCAN_RESP, &g_info, sizeof g_info, from) < 0 ? -2 : 1;
        if (from->sin_addr.s_addr != s_from || out != s_out) {
            s_from = from->sin_addr.s_addr; s_out = out;
            LOG("[lan] scan from %s:%d: %s", inet_ntoa(from->sin_addr), ntohs(from->sin_port),
                out == 1 ? "answered" : out ? strerror(errno) : "not answered (no network created here)");
        }
    } else if (type == PK_SCAN_RESP && n == (int)sizeof(ldn_info)) {
        const ldn_info *in = (const void *)b; int k = 0;
        while (k < g_nscan && memcmp(&g_scan[k].common.bssid, &in->common.bssid, 6)) k++;
        if (k < LDN_SCAN_MAX) { g_scan[k] = *in; g_scan_ms[k] = now_ms(); if (k == g_nscan) g_nscan++; }
        peer_add(from->sin_addr.s_addr);
        if (ldn_trace()) adv_dump("scan answer from", inet_ntoa(from->sin_addr), in->ldn.adv, in->ldn.adv_size);
    }
}
static lan_station *g_cur_sta;
static void on_station(lan_sock *s, int type, const uint8_t *b, int n, const struct sockaddr_in *from) {
    (void)s; (void)from;
    if (type != PK_CONNECT || n != (int)sizeof(ldn_node)) { LOG("[RED] [lan] node packet type %d, %d bytes: not a Connect", type, n); return; }
    int id = (int)(g_cur_sta - g_sta) + 1; memcpy(&g_info.ldn.nodes[id], b, sizeof(ldn_node));
    struct in_addr a = {htonl(g_info.ldn.nodes[id].ipv4)};   // a second Connect from a joined node is a rename from its pause menu
    LOG("[lan] node %d %s: %s (%.32s)", id, g_cur_sta->status == 2 ? "renamed" : "joined", inet_ntoa(a), g_info.ldn.nodes[id].user_name);
    g_cur_sta->status = 2; atomic_fetch_add(&g_lan_ver, 1); host_sync();
}
static void on_host(lan_sock *s, int type, const uint8_t *b, int n, const struct sockaddr_in *from) {
    (void)s; (void)from;
    if (type != PK_SYNC || n != (int)sizeof(ldn_info)) { LOG("[RED] [lan] host packet type %d, %d bytes: not a SyncNetwork", type, n); return; }
    memcpy(&g_info, b, sizeof g_info); atomic_fetch_add(&g_lan_ver, 1);   // (a name may have changed)
    if (g_state == ST_STA) set_state(ST_STA_CONNECTED);
    node_changes();
}
static void *lan_worker(void *a) {   // ldn_mitm's worker: polls the UDP socket, the TCP socket and the stations
    (void)a; pthread_setname_np("ldn-lan");   // Darwin's form (one argument); dm/android/compat/include/darwin_compat.h maps it to the caller for the Android build
    while (g_lrun) {
        struct pollfd p[2 + LDN_NODES - 1]; int np = 0;
        pthread_mutex_lock(&g_lmu);
        p[np++] = (struct pollfd){g_udp.fd, POLLIN, 0}; p[np++] = (struct pollfd){g_tcp.fd, POLLIN, 0};
        for (int i = 0; i < LDN_NODES - 1; i++) p[np++] = (struct pollfd){g_sta[i].status ? g_sta[i].s.fd : -1, POLLIN, 0};
        pthread_mutex_unlock(&g_lmu);
        if (poll(p, np, 100) <= 0) continue;
        pthread_mutex_lock(&g_lmu);
        if (p[0].revents && g_udp.fd == p[0].fd) lan_recv(&g_udp, 1, on_udp);
        if (p[1].revents && g_tcp.fd == p[1].fd) {
            if (g_state == ST_AP_CREATED) {   // a station connects
                int c = accept(g_tcp.fd, NULL, NULL), k = 0;
                while (c >= 0 && k < LDN_NODES - 1 && g_sta[k].status) k++;
                if (c >= 0 && k < LDN_NODES - 1 && k < g_info.ldn.node_count_max - 1) { fcntl(c, F_SETFL, fcntl(c, F_GETFL) | O_NONBLOCK); g_sta[k].s = (lan_sock){.fd = c}; g_sta[k].status = 1; }
                else if (c >= 0) { LOG("[lan] a station was refused: the network is full"); close(c); }
            } else if (g_state == ST_STA || g_state == ST_STA_CONNECTED) {
                if (p[1].revents & (POLLERR | POLLHUP) || lan_recv(&g_tcp, 0, on_host) < 0) {   // the host left
                    LOG("[lan] the host closed the connection"); sock_close(&g_tcp);
                    if (g_state == ST_STA_CONNECTED) { g_reason = 6; set_state(ST_STA); }   // SignalLost
                }
            }
        }
        for (int i = 0; i < LDN_NODES - 1; i++) if (g_sta[i].status && p[2 + i].revents && g_sta[i].s.fd == p[2 + i].fd) {
            g_cur_sta = &g_sta[i];
            if (p[2 + i].revents & (POLLERR | POLLHUP) || lan_recv(&g_sta[i].s, 0, on_station) < 0) {
                LOG("[lan] node %d left", i + 1); sock_close(&g_sta[i].s); g_sta[i].status = 0; host_sync();
            }
        }
        pthread_mutex_unlock(&g_lmu);
    }
    return NULL;
}
static void stations_reset(void) { for (int i = 0; i < LDN_NODES - 1; i++) { sock_close(&g_sta[i].s); g_sta[i].status = 0; } }
static int lan_listen_on(int type) {   // a socket of this type bound to port 11452 on every address
    int fd = socket(AF_INET, type, 0), one = 1; if (fd < 0) return -1;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(LDN_PORT), .sin_addr.s_addr = htonl(INADDR_ANY)};
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    if (bind(fd, (void *)&a, sizeof a) || (type == SOCK_STREAM && listen(fd, 10))) {
        LOG("[RED] [lan] port %d (%s) cannot be bound: %s", LDN_PORT, type == SOCK_STREAM ? "TCP" : "UDP", strerror(errno)); close(fd); return -1;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    return fd;
}

#define LDN_WHY "local wireless: cut, or over the LAN as ldn_mitm with DM_LAN (hle_ldn.c)"
#define LOCKED(x) do { pthread_mutex_lock(&g_lmu); Result r_ = (x); pthread_mutex_unlock(&g_lmu); return r_; } while (0)
// With Local Play off, Initialize fails as on main without DM_LAN: the game takes its offline branch and nothing opens. A game that initialized while Local Play was on keeps
// ldn initialized when it goes off (lan_end closes the port, lan_reopen opens it again)
static Result ldn_init(void) {
    if (!lan_open()) return RES_FAIL;
    if (g_inited) return RES_OK;
    if (!dm_lan_addr(&g_ip, &g_mask)) { LOG("[RED] [lan] ldn: the device has no LAN address (Wi-Fi off?): local play is unavailable"); return RES_FAIL; }
    g_udp.fd = lan_listen_on(SOCK_DGRAM); if (g_udp.fd < 0) return RES_FAIL;
    memset(&g_info, 0, sizeof g_info); stations_reset(); g_reason = 0; g_nscan = 0; g_npeer = 0;
    g_lrun = 1; if (pthread_create(&g_lthr, NULL, lan_worker, NULL)) { g_lrun = 0; sock_close(&g_udp); return RES_FAIL; }
    g_inited = 1; struct in_addr a = {g_ip};
    LOG("[lan] ldn initialized on %s, port %d", inet_ntoa(a), LDN_PORT);
    set_state(ST_INIT); return RES_OK;
}
HLE_FORCE("_ZN2nn3ldn10InitializeEv", LDN_WHY, Result, h_ldn_Init, void) { LOCKED(ldn_init()); }
static void ldn_fini(void) {
    pthread_mutex_lock(&g_lmu); int run = g_inited; g_lrun = 0; pthread_mutex_unlock(&g_lmu);
    if (!run) return;
    pthread_join(g_lthr, NULL);
    pthread_mutex_lock(&g_lmu); sock_close(&g_udp); sock_close(&g_tcp); stations_reset(); g_nscan = g_npeer = 0; g_inited = 0; set_state(ST_NONE); pthread_mutex_unlock(&g_lmu);
}
HLE_FORCE("_ZN2nn3ldn8FinalizeEv", LDN_WHY, void, h_ldn_Fini, void) { ldn_fini(); }
// Local Play turned off (dm_lan_hold): the network in progress ends as if the radio went away. A station leaves its room and a host closes its room, so each game sees
// its network lost (SignalLost, as when the host leaves) and the other players see this one leave; the UDP socket closes too, so port 11452 is free and no scan is
// answered. ldn stays initialized for the game: its own calls fail while Local Play is off, and lan_reopen binds the UDP socket again when it goes on
static void lan_end(void) {
    pthread_mutex_lock(&g_lmu);
    if (g_inited) {
        int st = g_state;
        if (st == ST_STA_CONNECTED) LOG("[lan] Local Play off: this station left the room");
        else if (st == ST_AP_CREATED) LOG("[lan] Local Play off: the room hosted here closed");
        sock_close(&g_tcp); stations_reset(); sock_close(&g_udp); g_nscan = g_npeer = 0;
        if (st == ST_STA_CONNECTED) { g_reason = 6; set_state(ST_STA); }
        else if (st == ST_AP_CREATED) { g_reason = 6; set_state(ST_AP); }
    }
    pthread_mutex_unlock(&g_lmu);
}
static void lan_reopen(void) {
    pthread_mutex_lock(&g_lmu);
    if (g_inited && g_udp.fd < 0) {
        dm_lan_addr(&g_ip, &g_mask);   // (the Wi-Fi network may have changed while Local Play was off)
        g_udp.fd = lan_listen_on(SOCK_DGRAM);
        if (g_udp.fd >= 0) LOG("[lan] Local Play on: port %d open again", LDN_PORT);
    }
    pthread_mutex_unlock(&g_lmu);
}
// The system-side entry points (ldn:s) some games use in place of Initialize and Finalize (Super Smash Bros. Ultimate); the SDK's own call through an unopened service reads a null pointer
HLE_FORCE("_ZN2nn3ldn16InitializeSystemEv", LDN_WHY, Result, h_ldn_InitSys, void) { LOCKED(ldn_init()); }
HLE_FORCE("_ZN2nn3ldn14FinalizeSystemEv", LDN_WHY, void, h_ldn_FiniSys, void) { ldn_fini(); }
// Radio settings of the system service: nothing to set over a LAN, accepted (Super Smash Bros. Ultimate calls them right after Initialize)
HLE_FORCE("_ZN2nn3ldn16SetOperationModeENS0_13OperationModeE", LDN_WHY, Result, h_ldn_OpMode, int m) { LT("ldn SetOperationMode(%d)", m); return lan_open() ? RES_OK : RES_FAIL; }
HLE_FORCE("_ZN2nn3ldn32SetWirelessControllerRestrictionENS0_29WirelessControllerRestrictionE", LDN_WHY, Result, h_ldn_WcRestrict, int m) {
    LT("ldn SetWirelessControllerRestriction(%d)", m); return lan_open() ? RES_OK : RES_FAIL;
}
HLE_FORCE("_ZN2nn3ldn8GetStateEv", LDN_WHY, int, h_ldn_State, void) { static int last = -1; if (last != g_state) LT("ldn GetState -> %d", (int)g_state); last = g_state; return g_state; }
HLE_FORCE("_ZN2nn3ldn22AttachStateChangeEventEPNS_2os15SystemEventTypeE", "local wireless state event: bound, fires on state and node changes with DM_LAN", void, h_ldn_Attach, void *ev) {
    hle_rebind_system_event(ev, 1); g_ev = ev; LT("ldn AttachStateChangeEvent(%p)", ev);
}
static Result ldn_reopen(int to) {   // Open/CloseAccessPoint, Open/CloseStation: drop the network, go to the new state
    if (g_state == ST_NONE) return R_LDN_STATE;
    if (to == ST_AP || to == ST_STA) g_reason = 0;
    sock_close(&g_tcp); stations_reset(); set_state(to); return RES_OK;
}
HLE_FORCE("_ZN2nn3ldn15OpenAccessPointEv", LDN_WHY, Result, h_ldn_OpenAp, void) { LOCKED(ldn_reopen(ST_AP)); }
HLE_FORCE("_ZN2nn3ldn16CloseAccessPointEv", LDN_WHY, Result, h_ldn_CloseAp, void) { LOCKED(ldn_reopen(ST_INIT)); }
HLE_FORCE("_ZN2nn3ldn11OpenStationEv", LDN_WHY, Result, h_ldn_OpenSta, void) { LOCKED(ldn_reopen(ST_STA)); }
HLE_FORCE("_ZN2nn3ldn12CloseStationEv", LDN_WHY, Result, h_ldn_CloseSta, void) { LOCKED(ldn_reopen(ST_INIT)); }
static Result ldn_disc(void) { if (g_state != ST_STA && g_state != ST_STA_CONNECTED) return R_LDN_STATE; sock_close(&g_tcp); set_state(ST_STA); return RES_OK; }
HLE_FORCE("_ZN2nn3ldn10DisconnectEv", LDN_WHY, Result, h_ldn_Disc, void) { LOCKED(ldn_disc()); }
static Result ldn_destroy(void) { if (g_state != ST_AP && g_state != ST_AP_CREATED) return R_LDN_STATE; sock_close(&g_tcp); stations_reset(); set_state(ST_AP); return RES_OK; }
HLE_FORCE("_ZN2nn3ldn14DestroyNetworkEv", LDN_WHY, Result, h_ldn_Destroy, void) { LOCKED(ldn_destroy()); }

// Scan: broadcast and ask each known device, then list the networks found, filtered as lan_discovery.cpp scan() does. The scan packets go out at most once per
// LDN_SCAN_SEND_MS: a game that scans in a loop (Pokémon Sword and Shield's Wild Area) gets the networks heard from lately in between, without new packets
enum { LDN_SCAN_SEND_MS = 200 };
static Result ldn_scan(ldn_info *out, int *count, int max, const ldn_filter *f) {
    if (count) *count = 0;
    if (g_state == ST_NONE) return R_LDN_STATE;
    static int64_t sent_ms = -LDN_SCAN_SEND_MS;
    pthread_mutex_lock(&g_lmu); int64_t now = now_ms(); scan_expire(now); peer_expire(now); int cached = g_nscan, r = 0;
    if (!cached || now - sent_ms >= LDN_SCAN_SEND_MS) {
        sent_ms = now;
        struct sockaddr_in b = {.sin_family = AF_INET, .sin_port = htons(LDN_PORT), .sin_addr.s_addr = g_ip | ~g_mask};
        r = lan_send(&g_udp, PK_SCAN, NULL, 0, &b);
        for (int i = 0; i < g_npeer; i++) { struct sockaddr_in u = b; u.sin_addr.s_addr = g_peer[i]; lan_send(&g_udp, PK_SCAN, NULL, 0, &u); }
    }
    pthread_mutex_unlock(&g_lmu);
    if (r < 0) { LOG("[RED] [lan] scan broadcast failed: %s", strerror(errno)); return R_MITM(20); }
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    // Games that share state through advertise data (Pokémon Sword and Shield's Wild Area) scan in a loop, and every millisecond a scan waits delays the other players'
    // updates. With networks heard from lately, the scan returns them at once: this scan's answers refresh them for the next one, and hosts push new advertise data as it is set.
    // With none, it waits for answers: until 30 ms pass without a new one, or a whole second with none
    if (!cached) {
        int seen = 0, quiet = 0;
        for (int ms = 0; ms < 1000; ms += 10) {
            dm_guest_sleep_ns(10000000ll);
            pthread_mutex_lock(&g_lmu); int n = g_nscan; pthread_mutex_unlock(&g_lmu);
            if (n != seen) { seen = n; quiet = 0; } else quiet += 10;
            if (seen && quiet >= 30) break;
        }
    }
    pthread_mutex_lock(&g_lmu);
    int k = 0;
    for (int i = 0; i < g_nscan && k < max; i++) {
        const ldn_info *in = &g_scan[i]; int ok = 1;
        if (f->flag & 1) ok &= f->id.intent.lc_id == in->id.intent.lc_id;
        if (f->flag & 2) ok &= !memcmp(&f->id.session, &in->id.session, sizeof f->id.session);
        if (f->flag & 4) ok &= f->network_type == in->common.network_type;
        if (f->flag & 16) ok &= f->ssid.length == in->common.ssid.length && !memcmp(f->ssid.raw, in->common.ssid.raw, f->ssid.length);
        if (f->flag & 32) ok &= f->id.intent.scene_id == in->id.intent.scene_id;
        if (ok) out[k++] = *in;
    }
    struct timespec t1; clock_gettime(CLOCK_MONOTONIC, &t1);
    LOG("[lan] scan: %d network(s) answered, %d match (%ld ms)", g_nscan, k, (long)((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000));
    pthread_mutex_unlock(&g_lmu);
    if (count) *count = k;
    return RES_OK;
}
HLE_FORCE_BIG("_ZN2nn3ldn4ScanEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", LDN_WHY, Result, h_ldn_Scan, void *out, int *n, int max, const void *f, int ch) {
    (void)ch; if (!lan_open()) { if (n) *n = 0; return RES_FAIL; } return ldn_scan(out, n, max, f);
}
HLE_FORCE_BIG("_ZN2nn3ldn11ScanPrivateEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", LDN_WHY, Result, h_ldn_ScanP, void *out, int *n, int max, const void *f, int ch) {
    (void)ch; if (!lan_open()) { if (n) *n = 0; return RES_FAIL; } return ldn_scan(out, n, max, f);
}

// CreateNetwork: the TCP listener, then this device as node 0 (lan_discovery.cpp createNetwork); a private network keeps the session ID it is given
static Result ldn_create(const ldn_netconf *nc, const ldn_secconf *sc, const ldn_userconf *uc, const ldn_session *sid) {
    if (g_state != ST_AP) return R_LDN_STATE;
    sock_close(&g_tcp); g_tcp.fd = lan_listen_on(SOCK_STREAM); if (g_tcp.fd < 0) return R_MITM(7);
    uint16_t adv = g_info.ldn.adv_size; uint8_t advd[LDN_ADV_MAX]; memcpy(advd, g_info.ldn.adv, sizeof advd);   // SetAdvertiseData may come first
    memset(&g_info, 0, sizeof g_info); g_info.ldn.adv_size = adv; memcpy(g_info.ldn.adv, advd, sizeof advd);
    fake_mac(&g_info.common.bssid); g_info.common.link_level = 3; g_info.common.network_type = 2;
    g_info.common.ssid.length = 32; memcpy(g_info.common.ssid.raw, "12345678123456781234567812345678", 32);
    g_info.common.channel = nc->channel ? (int16_t)nc->channel : 6;
    for (int i = 0; i < LDN_NODES; i++) g_info.ldn.nodes[i].node_id = (int8_t)i;
    g_info.ldn.node_count_max = nc->node_count_max;
    // As the ldn service does (and Ryujinx's): security mode 0 (any) becomes Retail (1), and the security parameter gets 16 random bytes, from which the game's
    // session keys come (ldn_mitm leaves them zero)
    g_info.ldn.security_mode = sc->security_mode ? sc->security_mode : 1; arc4random_buf(g_info.ldn.random, sizeof g_info.ldn.random);
    LT("ldn CreateNetwork: security mode %d, passphrase %d bytes, channel %d, version %d, user '%.32s'", sc->security_mode, sc->passphrase_size, nc->channel, nc->lc_version, uc->user_name);
    if (sid) g_info.id.session = *sid; else arc4random_buf(&g_info.id.session, sizeof g_info.id.session);
    g_info.id.intent = nc->intent;
    own_node(&g_info.ldn.nodes[0], uc, nc->lc_version);
    memset(g_last_conn, 0, sizeof g_last_conn);
    set_state(ST_AP_CREATED); host_sync();
    LOG("[lan] network created: local communication ID %016llx scene %u, %d nodes at most", (unsigned long long)nc->intent.lc_id, nc->intent.scene_id, nc->node_count_max);
    return RES_OK;
}
HLE_FORCE_BIG("_ZN2nn3ldn13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE", LDN_WHY, Result, h_ldn_Create, const void *a, const void *b, const void *c) {
    if (!lan_open()) return RES_FAIL; LOCKED(ldn_create(a, b, c, NULL));
}
HLE_FORCE_BIG("_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE", LDN_WHY,
          Result, h_ldn_CreateP, const void *a, const void *b, const void *c, const void *d, int n, const void *e) {
    (void)n; (void)e; if (!lan_open()) return RES_FAIL; LOCKED(ldn_create(a, b, d, &((const ldn_secparam *)c)->session));
}
// Connect: TCP to node 0's address, our NodeInfo, then up to 3 seconds for the host's SyncNetwork (ldn_mitm waits one second and returns success either way)
static Result ldn_connect(const ldn_info *ni, const ldn_userconf *uc, int ver) {
    pthread_mutex_lock(&g_lmu);
    if (g_state != ST_STA) { pthread_mutex_unlock(&g_lmu); return R_LDN_STATE; }
    if (!ni->ldn.node_count) { pthread_mutex_unlock(&g_lmu); return R_MITM(30); }
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(LDN_PORT), .sin_addr.s_addr = htonl(ni->ldn.nodes[0].ipv4)};
    if (!lan_local(a.sin_addr.s_addr)) { pthread_mutex_unlock(&g_lmu); LOG("[RED] [lan] the host %s is not on this device's subnet: not connected", inet_ntoa(a.sin_addr)); return R_MITM(31); }
    sock_close(&g_tcp); g_reason = 0;
    pthread_mutex_unlock(&g_lmu);
    int fd = socket(AF_INET, SOCK_STREAM, 0); if (fd < 0) return R_MITM(6);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    int r = connect(fd, (void *)&a, sizeof a);
    if (r && errno == EINPROGRESS) { struct pollfd p = {fd, POLLOUT, 0}; int e = 0; socklen_t el = sizeof e; r = poll(&p, 1, 3000) == 1 && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el) && !e ? 0 : -1; }
    if (r) { LOG("[RED] [lan] connect to the host %s failed", inet_ntoa(a.sin_addr)); close(fd); return R_MITM(31); }
    pthread_mutex_lock(&g_lmu);
    own_node(&g_me, uc, ver);
    g_tcp = (lan_sock){.fd = fd}; memset(g_last_conn, 0, sizeof g_last_conn);
    r = lan_send(&g_tcp, PK_CONNECT, &g_me, sizeof g_me, NULL);
    pthread_mutex_unlock(&g_lmu);
    if (r < 0) { LOG("[RED] [lan] Connect packet to the host failed"); return R_MITM(32); }
    LOG("[lan] connecting to the host %s", inet_ntoa(a.sin_addr));
    for (int i = 0; i < 30 && g_state != ST_STA_CONNECTED; i++) dm_guest_sleep_ns(100000000ll);
    if (g_state != ST_STA_CONNECTED) LOG("[RED] [lan] no SyncNetwork from the host within 3 s");
    return RES_OK;
}
HLE_FORCE_BIG("_ZN2nn3ldn7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEiNS0_13ConnectOptionE", LDN_WHY, Result, h_ldn_Connect,
          const void *a, const void *b, const void *c, int v, int o) { (void)b; (void)o; return lan_open() ? ldn_connect(a, c, v) : RES_FAIL; }
// ConnectPrivate names the network by its session ID: a scan finds its host first (ldn_mitm does not implement it)
HLE_FORCE_BIG("_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE", LDN_WHY,
          Result, h_ldn_ConnectP, const void *a, const void *b, const void *c, const void *d, int v, int o) {
    (void)b; (void)o; if (!lan_open()) return RES_FAIL;
    static ldn_info found; static ldn_filter f; memset(&f, 0, sizeof f);
    f.id.intent = ((const ldn_netconf *)a)->intent; f.id.session = ((const ldn_secparam *)c)->session; f.flag = 1 | 2 | 32;
    int n = 0; Result r = ldn_scan(&found, &n, 1, &f);
    if (r || !n) { LOG("[RED] [lan] ConnectPrivate: the network was not found"); return r ? r : R_MITM(30); }
    return ldn_connect(&found, d, v);
}
// The overloads without a ConnectOption connect with none
HLE_FORCE_BIG("_ZN2nn3ldn7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEi", LDN_WHY, Result, h_ldn_Connect4,
          const void *a, const void *b, const void *c, int v) { return h_ldn_Connect(a, b, c, v, 0); }
HLE_FORCE_BIG("_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEi", LDN_WHY,
          Result, h_ldn_ConnectP5, const void *a, const void *b, const void *c, const void *d, int v) { return h_ldn_ConnectP(a, b, c, d, v, 0); }
static Result ldn_netinfo(ldn_info *o) { if (g_state != ST_AP_CREATED && g_state != ST_STA_CONNECTED) return R_LDN_STATE; *o = g_info; return RES_OK; }
HLE_FORCE("_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE", LDN_WHY, Result, h_ldn_NetInfo, void *o) {
    if (!lan_open()) return RES_FAIL;
    pthread_mutex_lock(&g_lmu); Result r = ldn_netinfo(o); pthread_mutex_unlock(&g_lmu); LT("ldn GetNetworkInfo -> %#x (state %d, %d nodes)", r, (int)g_state, g_info.ldn.node_count); return r;
}
// With the nodes' latest changes (NodeLatestUpdate, 16 bytes each): reported as none, the game reads the node list itself
HLE_FORCE("_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoEPNS0_16NodeLatestUpdateEi", LDN_WHY, Result, h_ldn_NetInfoU, void *o, void *u, int n) {
    if (u && n > 0) memset(u, 0, (size_t)n * 16);
    return h_ldn_NetInfo(o);
}
// The monitor (ldn:m) side reads the same state
HLE_FORCE("_ZN2nn3ldn17InitializeMonitorEv", LDN_WHY, Result, h_ldn_InitMon, void) { LT("ldn InitializeMonitor"); return RES_OK; }
HLE_FORCE("_ZN2nn3ldn15FinalizeMonitorEv", LDN_WHY, void, h_ldn_FiniMon, void) { }
HLE_FORCE("_ZN2nn3ldn18GetStateForMonitorEv", LDN_WHY, int, h_ldn_StateMon, void) { return g_state; }
HLE_FORCE("_ZN2nn3ldn24GetNetworkInfoForMonitorEPNS0_11NetworkInfoE", LDN_WHY, Result, h_ldn_NetInfoMon, void *o) { return h_ldn_NetInfo(o); }
HLE_FORCE("_ZN2nn3ldn14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE", "the device's LAN address and mask, host byte order (ldn_mitm's GetIpv4Address)", Result, h_ldn_Ip,
          uint32_t *a, uint32_t *m) {
    uint32_t ip = 0, mask = 0; Result r = lan_open() && dm_lan_addr(&ip, &mask) ? RES_OK : RES_FAIL;
    if (a) *a = ntohl(ip); if (m) *m = ntohl(mask); LT("ldn GetIpv4Address -> %#x (%08x / %08x)", r, ntohl(ip), ntohl(mask)); return r;
}
HLE_FORCE("_ZN2nn3ldn24GetIpv4AddressForMonitorEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE", LDN_WHY, Result, h_ldn_IpMon, uint32_t *a, uint32_t *m) { return h_ldn_Ip(a, m); }
static Result ldn_secprm(ldn_secparam *o) { if (g_state != ST_AP_CREATED && g_state != ST_STA_CONNECTED) return R_LDN_STATE; memcpy(o->random, g_info.ldn.random, 16); o->session = g_info.id.session; return RES_OK; }
HLE_FORCE("_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE", LDN_WHY, Result, h_ldn_SecPrm, void *o) {
    if (!lan_open()) return RES_FAIL;
    pthread_mutex_lock(&g_lmu); Result r = ldn_secprm(o); pthread_mutex_unlock(&g_lmu); LT("ldn GetSecurityParameter -> %#x", r); return r;
}
static Result ldn_netcfg(ldn_netconf *o) {
    if (g_state != ST_AP_CREATED && g_state != ST_STA_CONNECTED) return R_LDN_STATE;
    memset(o, 0, sizeof *o); o->intent = g_info.id.intent; o->channel = (uint16_t)g_info.common.channel; o->node_count_max = g_info.ldn.node_count_max;
    o->lc_version = (uint16_t)g_info.ldn.nodes[0].lc_version; return RES_OK;
}
HLE_FORCE("_ZN2nn3ldn16GetNetworkConfigEPNS0_13NetworkConfigE", LDN_WHY, Result, h_ldn_NetCfg, void *o) {
    if (!lan_open()) return RES_FAIL;
    pthread_mutex_lock(&g_lmu); Result r = ldn_netcfg(o); pthread_mutex_unlock(&g_lmu); LT("ldn GetNetworkConfig -> %#x", r); return r;
}
static Result ldn_adv(const void *d, uint64_t n) {
    if (n > LDN_ADV_MAX) return R_MITM(10);
    if (n && d) memcpy(g_info.ldn.adv, d, n);
    g_info.ldn.adv_size = (uint16_t)n;
    if (ldn_trace()) adv_dump("own", "network", g_info.ldn.adv, (unsigned)n);
    if (g_state == ST_AP_CREATED) {
        host_sync();
        // pushed to the devices that scan for it as an unrequested scan answer: they show it at their next scan, not one scan later
        peer_expire(now_ms());
        for (int i = 0; i < g_npeer; i++) {
            struct sockaddr_in u = {.sin_family = AF_INET, .sin_port = htons(LDN_PORT), .sin_addr.s_addr = g_peer[i]};
            lan_send(&g_udp, PK_SCAN_RESP, &g_info, sizeof g_info, &u);
        }
    }
    return RES_OK;
}
HLE_FORCE("_ZN2nn3ldn16SetAdvertiseDataEPKvm", LDN_WHY, Result, h_ldn_Adv, const void *d, uint64_t n) {
    if (!lan_open()) return RES_FAIL;
    pthread_mutex_lock(&g_lmu); Result r = ldn_adv(d, n); pthread_mutex_unlock(&g_lmu); LT("ldn SetAdvertiseData(%llu bytes) -> %#x", (unsigned long long)n, r); return r;
}
HLE_FORCE("_ZN2nn3ldn19GetDisconnectReasonEv", "why the last network ended (0 none)", int, h_ldn_DiscReason, void) { LT("ldn GetDisconnectReason -> %d", g_reason); return g_reason; }
// Accept filters and policies are not carried by ldn_mitm's protocol: accepted and ignored, as it does
HLE_FORCE("_ZN2nn3ldn20AddAcceptFilterEntryENS0_10MacAddressE", LDN_WHY, Result, h_ldn_Filter, uint64_t mac) { LT("ldn AddAcceptFilterEntry(%012llx)", (unsigned long long)(mac & 0xffffffffffffull)); return lan_open() ? RES_OK : RES_FAIL; }
HLE_FORCE("_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE", LDN_WHY, Result, h_ldn_Policy, int p) { LT("ldn SetStationAcceptPolicy(%d)", p); return lan_open() ? RES_OK : RES_FAIL; }
HLE_FORCE("_ZN2nn3ldn20AddAcceptFilterEntryERKNS0_8NodeInfoE", LDN_WHY, Result, h_ldn_FilterN, const void *n) { (void)n; LT("ldn AddAcceptFilterEntry(node)"); return lan_open() ? RES_OK : RES_FAIL; }
HLE_FORCE("_ZN2nn3ldn17ClearAcceptFilterEv", LDN_WHY, Result, h_ldn_FilterClr, void) { LT("ldn ClearAcceptFilter"); return lan_open() ? RES_OK : RES_FAIL; }
HLE_FORCE("_ZN2nn3ldn6RejectENS0_11Ipv4AddressE", LDN_WHY, Result, h_ldn_Reject, uint32_t a) { LT("ldn Reject(%08x)", a); return lan_open() ? RES_OK : RES_FAIL; }
