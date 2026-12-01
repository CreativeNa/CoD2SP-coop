// cod2net5.c - THE WORKING BRIDGE (session 1 final).
//
// External UDP sender -> this DLL -> cvar strings -> GSC getcvarfloat -> puppet.origin.
//
// Verified facts this code depends on (do not "fix" them without re-verifying):
//   * CoD2 cvar_t layout: +0 name, +4 hash, +8 string, +12 resetString, +16 latchedString.
//     Writing at +8 is what getcvarfloat sees. +4 is a hash - writing there does nothing.
//     Observed stride between cvars is 0x24 (36 bytes) in this build, not the 28 an earlier
//     note claimed; resolution is by name text, so the size does not matter to this code.
//   * There is no float cache: getcvarfloat parses the string on every call.
//   * cvars are created by the GSC hook at level start with padded values, so the string buffer
//     has room for a formatted number. The GSC must run before this DLL resolves them.
//
// Build (x86):
//   cl /nologo /MT /O2 /D_CRT_SECURE_NO_WARNINGS cod2net5.c /Fe:cod2net5.dll /LD ws2_32.lib
// Inject:
//   cod2ldr.exe cod2net5.dll           (after the level has started)
// Send:
//   python tools\send_live.py          (UDP 127.0.0.1:27100, ASCII "x y z")

#define WIN32_LEAN_AND_MEAN
#define _CRT_RAND_S                 /* rand_s: the session token (audit F1) */
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <math.h>
#include "coopapi.h"
#include "coop_text.h"
#include "secure.h"
#include "bridge_threads.h"          /* checks of data from the other PC (audit 2026-11-22), tested by tools/test_secure.c */
#include <tlhelp32.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

/* WSAECONNRESET on a UDP socket is not a real connection error: Windows reports it when an ICMP
   port-unreachable arrives for an earlier send. It made recvfrom() return -1 every few hundred ms
   after the partner closed the game (517 "recv err 10054" lines in one session). Disable it on the
   listening socket with SIO_UDP_CONNRESET; the link timeout below handles a lost peer. */
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

/* A peer that sent nothing for this long may be replaced, even when it had a session token. The
   old code required the same token forever, so a guest that restarted (new random token) could
   never reconnect to a host that was still running. */
#define PEER_TIMEOUT_MS 5000.0

#define PORT 27100

// Files live next to the game exe, not at a hard-coded path: the second PC has another install folder.
static char g_dir[MAX_PATH];
static void InitDir(void) {
    DWORD n = GetModuleFileNameA(NULL, g_dir, MAX_PATH);
    while (n > 0 && g_dir[n - 1] != '\\' && g_dir[n - 1] != '/') n--;
    g_dir[n] = 0;
}
/* Script channel (built-ins coop_publish_state / coop_peer_*): the local state the GSC publishes and the last state of the peer. */
static volatile float g_pub[4];            /* x y z yaw */
static volatile LONG  g_pubSeq, g_pubMs;   /* counter, GetTickCount of the last publish */
static volatile float g_peer[4];
static volatile LONG  g_helloMs;           /* GetTickCount of the last hello ("H 1") from a guest that has not started a mission yet */
static volatile LONG  g_mute;              /* debug: while the file coop_mute.txt exists, peer packets are not shown to the script (tests the disconnect path) */
/* Enemy kill events (script channel): the script reports each enemy death with its position, the peer kills the nearest enemy there. */
typedef struct { float p[3]; LONG id; char key[32]; } KillEv;
static char g_lastKillKey[32];                                             /* the key of the kill event popped last (coop_kill_key) */
static KillEv g_kIn[16]; static volatile LONG g_kInHead, g_kInTail;    /* received, waiting for the script */
static volatile LONG g_kSeq;                                           /* our outgoing ids */
static LONG g_kSeen[32]; static int g_kSeenN;                          /* ids already accepted (the sender sends each event twice) */
/* Stage 1 of the world synchronisation: a death that names the actor ("<key>#<n>", see SecWorldId in secure.h) instead of a position, so the
   partner kills THAT actor and not the nearest one. The host is the authority: the guest sends a claim, the host applies it to its own copy and
   answers with the authoritative death; the script only ever applies "this exact actor dies", never "somebody near this point". */
typedef struct { char wid[44]; LONG seq; } WorldEv;
static WorldEv g_wIn[16]; static volatile LONG g_wInHead, g_wInTail;   /* received deaths, waiting for the script (coop_world_pop) */
static volatile LONG g_wSeq;                                           /* our outgoing sequence numbers */
/* Resync: the guest's world is fresh after its own start, after F7 and after a reconnect, so everything it learned about deaths and health is
   gone. It asks ("WR"), the host answers with WD/WH for every actor it knows (coop_world_snapshot in the script). No new state format: the same
   two events, replayed as a snapshot. */
static volatile LONG g_wSnapDue = 0;                                   /* host: a "WR" arrived, the script has not answered it yet */
/* Stage 2 (coarse): where the host's actors stand. The engine refuses `.origin` on an AI ("cannot directly set the origin on AI. Use the
   teleport command instead."), and the game's own scripts move characters with `ent teleport(origin, angles)`; the guest does the same when
   its copy has drifted away from the host's point. */
typedef struct { char wid[44]; int p[3]; int yaw; } WorldPosEv;
static WorldPosEv g_posIn[32]; static volatile LONG g_posHead, g_posTail;
static volatile int g_lastPos[4];                                      /* x y z yaw of the entry popped last */
static LONG g_wSeen[32]; static int g_wSeenN;                          /* sequence numbers already accepted (each packet is sent 3 times) */
/* Stage 1, second half: health of the same actors. "WH" carries the host's authoritative health of one actor, "HD" a damage claim of the
   guest; both are keyed by the same world id, so a wound and a death always talk about the same character. */
typedef struct { char wid[44]; int val; LONG seq; } WorldNumEv;
static WorldNumEv g_hpIn[16]; static volatile LONG g_hpHead, g_hpTail;      /* WH, waiting for the script (coop_world_state_pop) */
static WorldNumEv g_hitIn[16]; static volatile LONG g_hitHead, g_hitTail;   /* HD, waiting for the script (coop_world_hit_pop) */
static LONG g_hitSeen[32]; static int g_hitSeenN;                           /* HD sequence numbers already applied */
/* Stage 5, enemy fire: the host reports damage its enemies deal to the guest's player; the frozen enemies on the guest never shoot by themselves, so without this channel the guest can be shot at only by the engine's own logic. */
static WorldNumEv g_phIn[16]; static volatile LONG g_phHead, g_phTail;      /* PH, waiting for the script (coop_player_hit_pop) */
static volatile LONG g_lastPhDmg = 0;


static volatile LONG g_hpSeq, g_hitSeq;                                     /* our outgoing sequence numbers for WH / HD */
static volatile int g_lastHpVal = 0, g_lastHitVal = 0;                      /* the value of the entry popped last */
/* mission flags of the peer ("F <name>"): a ring of names the script pops (coop_pop_flag) */
/* replay of the host's flags: the host remembers every flag/trigger key it sent since its latest checkpoint; a guest that loads that checkpoint with F7 asks ("Q") and gets them again,
   because the keys sent after the checkpoint died with the world the guest has just replaced */
#define HF_MAX 160
static char g_hostFlags[HF_MAX][40]; static volatile LONG g_hostFN = 0;
static volatile LONG g_replayIdx = -1; static volatile DWORD g_replayNext = 0;   /* host: next key to re-send, and when */
static volatile DWORD g_qAt[2] = {0, 0}; static DWORD g_f7Last = 0;               /* guest: when to ask the host to replay (twice) */
static char g_flagQ[16][40];
static volatile LONG g_flagHead = 0, g_flagTail = 0;
typedef struct { char name[40]; float o[3]; float v[3]; } GrenEv;                       /* a thrown grenade of the peer: weapon, start OFFSET from the thrower, velocity */
typedef struct { float o[3]; float a[3]; float t[3]; int fire; DWORD tick; } TankSt;     /* the peer's tank as last reported */
static TankSt g_tankIn;
typedef struct { char map[48]; int skill; DWORD tick; } RdyEv;                          /* the peer's "I am in this mission and ready" report */
static RdyEv g_rdyPeer;
static char g_rdyMap[48]; static volatile LONG g_rdySkill = 0, g_rdySet = 0, g_rdySetTick = 0;             /* this PC's own report (set by the mission script) */
static volatile LONG g_verBadMs = 0;                    /* GetTickCount of the last "V" report from a peer with ANOTHER version (0 = none) */
/* The version gate. A different build may use another world id format, so applying its world state would corrupt this
   PC's world (a kill on a neighbour, a body moved to the wrong actor) instead of failing visibly. While the mismatch is
   being reported, world packets are neither applied nor sent; the status line already says "VERSION MISMATCH". */
static int VerMismatch(void) { return g_verBadMs != 0; }   /* sticky: only a matching "V" report clears it (was a 10 s window, so a lost packet reopened the gate) */
static GrenEv g_gIn[8]; static GrenEv g_gLast; static volatile LONG g_gHead = 0, g_gTail = 0;
static volatile LONG g_tpPending = 0;                       /* F8 was pressed in the game window: the script teleports the local player to the partner */
static volatile LONG g_peerDeathFx = 0;                      /* 1 once when the partner's death is answered: the script fades the screen out for the survivor */
static volatile DWORD g_deathLoadAt = 0; static char g_deathLoadCmd[160];   /* the survivor's explicit loadgame, delayed so that the fade can play */
static char g_deathLoadMap[40];                          /* the mission that was running when that load was scheduled: it is dropped if the mission has changed meanwhile */
static volatile LONG g_deathEvt = 0, g_deathPending = 0;   /* the peer died (event type 5): this game loads its last save too (MissionFollow) */
static char g_hostMap[40];                                 /* guest: the mission the host announced ("M <name>"), g_hostMapMs = when it arrived */
static volatile LONG g_hostSkill = -1;                      /* guest: the difficulty (g_gameskill 0..3) the host announced with its mission, -1 = unknown */
static volatile LONG g_hostMapMs = 0, g_hostMapFresh = 0;                /* g_hostMapFresh: a new "M" arrived, the guest acts on it at the next 200 ms tick */
static char g_pendLevel[40];                               /* UDP "level <name>": the script changes the level (test automation, no Steam prompt) */
static volatile LONG  g_pubHealth = 100, g_peerHealth = 100;   /* 11th packet field: health of the sender (0..999) */
static volatile LONG  g_pubParent, g_peerParent;       /* 10th packet field: entity number of the vehicle the sender is linked to (0 = none) */
static volatile LONG  g_pubWeapon, g_peerWeapon;    /* 9th packet field: id of the weapon in the player's hands (table in the GSC; 0 = unknown) */
static volatile LONG  g_pubEvt, g_peerEvt;          /* 8th packet field: event counter * 8 + type (1 melee, 2 grenade) */
static volatile LONG  g_pubStance, g_peerStance;   /* 0 stand, 1 crouch, 2 prone, 3 airborne (7th packet field; old peers ignore it) */
static volatile LONG  g_peerSeq;           /* number of accepted peer packets */
static void PathIn(char* out, size_t cap, const char* name) { _snprintf(out, cap, "%s%s", g_dir, name); out[cap - 1] = 0; }

// The port is read from coop_port.txt when it exists. Needed because re-injecting into a running
// game is not possible: the first copy's UDP thread keeps the port bound even after its work
// thread has exited ("cvars not resolved"), and it silently swallows the packets.
// Returns 0 when there is no coop_port.txt (menu-controlled mode: the port is chosen when Host/Join is clicked).
static int ReadPort(void) {
    char p0[MAX_PATH]; PathIn(p0, sizeof p0, "coop_port.txt");
    FILE* f = fopen(p0, "r");
    if (!f) return 0;
    int p = 0;
    if (fscanf(f, "%d", &p) != 1 || p <= 0 || p > 65535) p = PORT;
    fclose(f);
    return p;
}

#define BRIDGE_VERSION "cod2net5 0.8.0"
#define BEACON_PORT 27202     // the host announces itself here (UDP broadcast); a guest in "auto" mode listens here
#define BEACON_MAGIC "COD2COOP1"
#define MENU_PORT 27201       // both players listen / send here when the in-game menu is used
#define MENU_LOGPORT 27300    // the guest forwards its log lines to the host here (tools\log_collector.py or none)

// How this bridge is driven. File mode (the launcher): coop_port.txt / coop_peer.txt are read at load.
// Menu mode (the d3d9 proxy loaded us at game start): nothing is read; the in-game Co-op menu sets the dvars
// coop_cmd ("host" | "join" | "off") and coop_ip, a control thread applies them, and nothing listens until then.
static int g_listenPort = 0;                 // 0 until known
static volatile LONG g_enabled = 0;          // 1 once a mode is active: the UDP thread binds, the work thread scans
static volatile LONG g_mode = 0;             // 0 off, 1 host, 2 join (menu mode)
static int g_fileMode = 0;                   // 1 when coop_port.txt / coop_peer.txt exist at load (the launcher path)
static volatile LONG g_discover = 0;         // 1 while a guest in "auto" mode is waiting for a host beacon
#ifdef COOP_LOCAL_TEST
#define LOOPBACK_OK 1                         /* a build for local tests: JOIN may point at this very PC (127.x) */
#else
#define LOOPBACK_OK 0                         /* release build: a peer must be another PC */
#endif
static char g_lastHost[64];                  // the host that last answered us (coop_lasthost.txt): the fallback of "auto"

// ---- live reload: the d3d9 proxy can stop this copy (CoopStop), free it and load a newer file without a game restart ----
static volatile LONG g_quit = 0;             // set by CoopStop: every thread leaves its loop
static volatile LONG g_buildKnown = 0;       // 1 when CoD2SP_s.exe matches Steam CRC or retail 1.3 size
/* threads now live in bridge_threads.c: a thread that is not registered there is not waited for by CoopStop,
   and the proxy frees the DLL as soon as CoopStop returns 1 (the crash of 2026-11-25). */
static SOCKET g_udpSock = INVALID_SOCKET;    // the listen socket: closed by CoopStop to wake the blocked recvfrom
static HANDLE g_mutex = NULL;                // the one-bridge-per-process mutex: released by CoopStop for the next copy
static void SleepQ(int ms) { while (ms > 0 && !g_quit) { Sleep(ms > 100 ? 100 : ms); ms -= 100; } }   // a sleep that wakes up on stop

/* ---- remembered menu settings ----
   main\coop_prefs.cfg holds the four settings of the CO-OP screen as console commands; the screen runs it when it is opened ("exec coop_prefs.cfg"),
   so the buttons and the address field show what was chosen last time. The bridge keeps the file up to date (SavePrefs) and reads the mission follow
   and the address from it at start. */
static void LOGF(const char* f, ...);
static int CbufAdd(const char* text);
static char g_curMap[96]; static volatile int g_curN = -1;      /* the newest checkpoint this PC knows (own or received): map name and number (map.svg = 0, map-1.svg = 1) */
static char g_curLoadName[96];                                   /* its file name under save\\autosave (own file, or "coopshared"): what the explicit loadgame after a death loads */
static volatile unsigned long g_lastRecvCrc = 0;                 /* CRC of the last received checkpoint: a file with this content is never sent back */
static char g_follow[8] = "on";           /* mission follow: "on" | "off" */
static char g_prefIp[40] = "auto";        /* the address field: "auto" or the typed host address of the last JOIN */
static void PrefsLoad(void) {
    char p[MAX_PATH], line[128]; PathIn(p, sizeof p, "main\\coop_prefs.cfg");
    FILE* f = fopen(p, "r"); if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char v[40];
        if (sscanf(line, "set coop_follow \"%7[^\"]\"", v) == 1 && (!_stricmp(v, "on") || !_stricmp(v, "off"))) { strcpy(g_follow, _stricmp(v, "on") ? "off" : "on"); }
        else if (sscanf(line, "set coop_ip \"%39[^\"]\"", v) == 1 && v[0]) strcpy(g_prefIp, v);
    }
    fclose(f);
}
static void PrefsSave(const char* win, const char* mouse) {
    static char last[400];
    char txt[400], p[MAX_PATH];
    _snprintf(txt, sizeof txt, "set coop_borderless \"%s\"\nset coop_rawmouse \"%s\"\nset coop_follow \"%s\"\nset coop_ip \"%s\"\n", win, mouse, g_follow, g_prefIp);
    txt[sizeof txt - 1] = 0;
    if (!strcmp(txt, last)) return;
    PathIn(p, sizeof p, "main\\coop_prefs.cfg");
    FILE* f = fopen(p, "w"); if (!f) return;
    fputs(txt, f); fclose(f); strcpy(last, txt);
    LOGF("prefs: saved (window %s, mouse %s, follow %s, address %s)", win, mouse, g_follow, g_prefIp);
}
static void LastHostPath(char* out, size_t cap) { PathIn(out, cap, "coop_lasthost.txt"); }
static void ReadLastHost(void) {
    char p0[MAX_PATH]; LastHostPath(p0, sizeof p0);
    FILE* f = fopen(p0, "r");
    if (!f) return;
    if (fscanf(f, "%63s", g_lastHost) != 1) g_lastHost[0] = 0;
    if (!LOOPBACK_OK && !strncmp(g_lastHost, "127.", 4)) g_lastHost[0] = 0;
    fclose(f);
}
static void WriteLastHost(const char* ip) {
    char p0[MAX_PATH]; LastHostPath(p0, sizeof p0);
    FILE* f = fopen(p0, "w");
    if (f) { fprintf(f, "%s\n", ip); fclose(f); }
    strncpy(g_lastHost, ip, sizeof g_lastHost - 1); g_lastHost[sizeof g_lastHost - 1] = 0;
}

// coop_peer.txt: "<ip> <port> [<logport>]" of the other player's bridge. Absent = receive only (the old
// slice). With <logport> every log line is also sent to <ip>:<logport> (tools\log_collector.py there).
// "auto <port>" = host mode: the peer's address is not known yet; it is learned from the first valid pose
// packet that arrives (the guest only has to know the host's address), and sends go to <that ip>:<port>.
static int g_hasPeer = 0, g_peerPort = 0, g_logPort = 0;
static int g_peerAuto = 0;                       // host mode
static volatile LONG g_peerKnown = 0;            // 0 until the first guest packet in host mode
static volatile unsigned long g_peerAddr = 0;    // network-order IPv4 of the learned peer
static char g_peerIp[64];
static void ReadPeer(void) {
    char p0[MAX_PATH]; PathIn(p0, sizeof p0, "coop_peer.txt");
    FILE* f = fopen(p0, "r");
    if (!f) return;
    char first[64] = "";
    if (fscanf(f, "%63s", first) == 1) {
        if (!_stricmp(first, "auto")) {
            int n = fscanf(f, "%d", &g_peerPort);
            if (n == 1 && g_peerPort > 0 && g_peerPort < 65536) { g_hasPeer = 1; g_peerAuto = 1; strcpy(g_peerIp, "(auto: first guest packet)"); }
            g_logPort = 0;   // the guest's address is not known yet, so the host forwards no log lines
        } else {
            strncpy(g_peerIp, first, sizeof g_peerIp - 1);
            int n = fscanf(f, "%d %d", &g_peerPort, &g_logPort);
            if (n >= 1 && g_peerPort > 0 && g_peerPort < 65536) g_hasPeer = 1;
            if (n < 2 || g_logPort <= 0 || g_logPort > 65535) g_logPort = 0;
            if (g_hasPeer) {
                unsigned long a = inet_addr(g_peerIp);
                if (a == INADDR_NONE) g_hasPeer = 0; else { g_peerAddr = a; g_peerKnown = 1; }
            }
        }
    }
    fclose(f);
}

static FILE* F;       // coop5.log: readable text, one line per event
static char g_logPath[MAX_PATH]; static long g_logBytes;   /* the path and the size of this session's part (audit F5: a cap) */
static FILE* CSVF;    // coop_net.csv: one row per packet, for latency / loss analysis
static FILE* WLOGF;   // coop_world.csv: the world dump the script makes for the divergence measurement (tools/compare_world.py)
static CRITICAL_SECTION L;
static CRITICAL_SECTION LSCAN;   // Collect() / ResolveCvar() share one region table and one buffer: the work thread and
                                 // the menu control thread both scan, so every scan takes this lock
static char g_pose[128] = "0 0 0";
static volatile LONG g_pkts = 0;
static volatile LONG g_anim = 0, g_animNew = 0;   // pose requested over UDP ("anim N")
static int g_tag = 0;   // port of this instance: stale instances stay alive in the process, so tag every line

// ---- clocks: wall clock for humans, QueryPerformanceCounter for intervals ----
static LARGE_INTEGER g_qf;
static double NowMs(void) { LARGE_INTEGER c; QueryPerformanceCounter(&c); return (double)c.QuadPart * 1000.0 / (double)g_qf.QuadPart; }
static unsigned long NowUs(void) { return (unsigned long)(NowMs() * 1000.0); }   // wraps after ~71 min: only differences are used
static void WallStr(char* out, size_t cap) {
    SYSTEMTIME t; GetLocalTime(&t);
    _snprintf(out, cap, "%02d:%02d:%02d.%03d", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    out[cap - 1] = 0;
}

// ---- log forwarding: every line also goes to <peer ip>:<logport> when coop_peer.txt names one ----
static SOCKET g_logSock = INVALID_SOCKET;
static struct sockaddr_in g_logAddr;

/* audit F1: the guest picks a random 64-bit token when it starts and sends it in the hello and as the last word of every pose packet (" T<digits>").
   The host remembers the token of the guest that holds the slot and does not give the slot to a sender from ANOTHER address without that token. */
static unsigned long long g_myTok = 0;        /* guest: this game's token */
static unsigned long long g_peerTok = 0;      /* host: the token of the guest that holds the slot (0: it sent none, an older version) */
static unsigned long long MyTok(void) {
    if (!g_myTok) { unsigned int a = 0, b = 0; rand_s(&a); rand_s(&b); g_myTok = ((unsigned long long)a << 32) | b; if (!g_myTok) g_myTok = 1; }
    return g_myTok;
}
/* 0.8.0 transport envelope: prepend "#<16-hex-token> " to every peer-to-peer UDP packet */
static int SendPeer(SOCKET s, const char* data, int len, const struct sockaddr_in* to) {
    if (s == INVALID_SOCKET || !data || len <= 0 || len > 1400) return -1;
    char buf[1450];
    int n = _snprintf(buf, sizeof buf, "#%016llx ", MyTok());
    if (n != 18) return -1;
    memcpy(buf + 18, data, (size_t)len);
    return sendto(s, buf, 18 + len, 0, (const struct sockaddr*)to, sizeof *to);
}
/* audit F12: test commands ("anim", "level", "C ...") and the loopback address as a partner are accepted only while the file coop_testmode.txt
   exists in the game folder (a build for local tests, LOOPBACK_OK, keeps accepting loopback packets) */
static int TestMode(void) { char tp[MAX_PATH]; PathIn(tp, sizeof tp, "coop_testmode.txt"); return GetFileAttributesA(tp) != INVALID_FILE_ATTRIBUTES; }
/* audit F5: coop5.log keeps at most about 24 MB per part; the full part becomes coop5.2.log (one generation) and a new coop5.log is started. Called with the log lock held. */
static void LogCap(void) {
    if (!F || !g_logPath[0]) return;
    fclose(F); F = NULL;
    char old[MAX_PATH]; PathIn(old, sizeof old, "coop5.2.log");
    DeleteFileA(old); MoveFileA(g_logPath, old);
    F = fopen(g_logPath, "a");
    g_logBytes = 0;
    if (F) fprintf(F, "[%d] log size cap: the earlier part of this session is in coop5.2.log\n", g_tag);
}

/* Addresses in the log are masked ("26.1.2.3" -> "26.1.x.x"; 127.x and 0.x stay): a log may be posted or sent around. A file coop_unmask_ips.txt
   in the game folder switches the masking off (for the developer). */
static void MaskIps(char* m) {
    char out[400]; size_t o = 0;
    for (size_t i = 0; m[i] && o < sizeof out - 1; ) {
        int prevDigit = i > 0 && ((m[i - 1] >= '0' && m[i - 1] <= '9') || m[i - 1] == '.');
        int a, b, c, d, n = 0;
        if (!prevDigit && m[i] >= '0' && m[i] <= '9' && sscanf(m + i, "%d.%d.%d.%d%n", &a, &b, &c, &d, &n) == 4 && n >= 7 &&
            a >= 0 && a <= 255 && b >= 0 && b <= 255 && c >= 0 && c <= 255 && d >= 0 && d <= 255 && !(m[i + n] >= '0' && m[i + n] <= '9')) {
            if (a == 127 || a == 0) {
                if (o + (size_t)n >= sizeof out) break;
                memcpy(out + o, m + i, (size_t)n); o += (size_t)n;
            } else {
                int w = _snprintf(out + o, sizeof out - o, "%d.%d.x.x", a, b);
                if (w < 0 || o + (size_t)w >= sizeof out) break;
                o += (size_t)w;
            }
            i += (size_t)n;
        } else out[o++] = m[i++];
    }
    out[o] = 0;
    strncpy(m, out, 399); m[399] = 0;
}
static void LOGF(const char* f, ...) {
    if (!F) return;
    char msg[400], ts[16];
    va_list a; va_start(a, f); int need = _vsnprintf(msg, sizeof msg - 1, f, a); va_end(a);
    msg[sizeof msg - 1] = 0;
    if (need < 0 || need >= (int)sizeof msg - 1) {   /* the line was cut: say so instead of losing the tail silently */
        strcpy(msg + sizeof msg - 15, "...[truncated]");
    }
    SecSanitize(msg);          /* audit F4: a packet can carry a line feed: a log line stays ONE line of plain text */
    SecHideToken(msg);         /* the session token is not written to a log that is sent around */
    { static int unmask = -1;
      if (unmask < 0) { char up[MAX_PATH]; PathIn(up, sizeof up, "coop_unmask_ips.txt"); unmask = GetFileAttributesA(up) != INVALID_FILE_ATTRIBUTES; }
      if (!unmask) MaskIps(msg); }
    WallStr(ts, sizeof ts);
    EnterCriticalSection(&L);
    if (g_logBytes > 24L * 1024 * 1024) LogCap();
    if (F) { fprintf(F, "[%d] %s %s\n", g_tag, ts, msg); fflush(F); g_logBytes += (long)strlen(msg) + 24; }
    if (g_logSock != INVALID_SOCKET) {
        char pkt[460];
        int len = _snprintf(pkt, sizeof pkt - 1, "[%d] %s %s", g_tag, ts, msg);
        if (len > 0) sendto(g_logSock, pkt, len, 0, (struct sockaddr*)&g_logAddr, sizeof g_logAddr);
    }
    LeaveCriticalSection(&L);
}

// one CSV row per packet: wall clock, monotonic ms, direction (tx/rx/echo), seq, the pose, a note
static void CSV(const char* dir, long seq, float x, float y, float z, float yaw, const char* note) {
    if (!CSVF) return;
    static int rows = 0;
    if (rows > 40000) return;                       /* about 4 MB per game start: the file used to grow without limit (143 MB on a guest PC) */
    char ts[16]; WallStr(ts, sizeof ts);
    EnterCriticalSection(&L);
    fprintf(CSVF, "%s,%.3f,%s,%ld,%.3f,%.3f,%.3f,%.3f,%s\n", ts, NowMs(), dir, seq, x, y, z, yaw, note ? note : "");
    if (++rows % 25 == 0) fflush(CSVF);
    LeaveCriticalSection(&L);
}

// ---- link statistics, summarised in the log every 5 s ----
static volatile LONG g_txn = 0, g_rxn = 0, g_lost = 0, g_reord = 0, g_echo = 0;
static long g_lastSeq = -1;
static double g_rttMin = 1e9, g_rttMax = 0, g_rttSum = 0; static long g_rttN = 0;
static double g_lastRxMs = 0, g_maxGapMs = 0;
static double g_lastPeerMs = 0;                 /* last packet of ANY kind from the linked peer: link timeout and reconnect use it */
static double PeerSilentMs(void) {              /* ms since the last accepted peer packet; 1e9 when no packet was ever seen */
    EnterCriticalSection(&L);
    double last = g_lastPeerMs;
    LeaveCriticalSection(&L);
    return last > 0 ? NowMs() - last : 1e9;
}

static int SC(void* d, const void* s, size_t n) {    __try { memcpy(d, s, n); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

/* guarded write into the game: only into a committed, writable, non-guard page (the rule from PLAYBOOK section 10:
   a blind write into .rdata crashed a copy once). Used by the Stage 5 freeze test on entity+0x138. */
static int SW(void* d, const void* s, size_t n) {    MEMORY_BASIC_INFORMATION b;
    if (!VirtualQuery(d, &b, sizeof b)) return 0;
    if (b.State != MEM_COMMIT) return 0;
    if (!(b.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE))) return 0;
    if (b.Protect & PAGE_GUARD) return 0;
    __try { memcpy(d, s, n); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static void AnimApplyPacket(const char* b);      /* stage 5 animation channel: defined below with the bind table, used by the UDP thread */

typedef struct { unsigned char* p; size_t s; } R;
static R g[4096]; static int nr; static unsigned char* BU;
#define CH (1u<<20)

static void Collect(void) {
    EnterCriticalSection(&LSCAN);
    int k = 0; unsigned char* q = 0; MEMORY_BASIC_INFORMATION b;
    while (VirtualQuery(q, &b, sizeof b) && k < 4096) {
        if (b.State == MEM_COMMIT && (b.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE))
            && !(b.Protect & PAGE_GUARD)) {
            g[k].p = (unsigned char*)b.BaseAddress; g[k].s = b.RegionSize; k++;
        }
        q = (unsigned char*)b.BaseAddress + b.RegionSize;
    }
    nr = k;
    LeaveCriticalSection(&LSCAN);
}

static int FindStr(const char* nd, DWORD* out, int max) {
    size_t nl = strlen(nd); int n = 0;
    if (!nl) return 0;
    for (int k = 0; k < nr && n < max; k++) {
        size_t s = g[k].s, o = 0;
        while (o < s && n < max) {
            size_t w = (s - o > CH) ? CH : (s - o);
            if (SC(BU, g[k].p + o, w)) {
                /* i + nl <= w: memcmp must not read past the chunk (BU holds exactly w bytes here; on the
                   last chunk a cmp could run past the region as well). A name straddling the chunk end is
                   caught by the overlap of the next step, not by reading past the buffer. */
                for (size_t i = 0; i + nl <= w; i++) {
                    if (BU[i] != nd[0]) continue;
                    if (memcmp(BU + i, nd, nl)) continue;
                    out[n++] = (DWORD)(ULONG_PTR)(g[k].p + o + i);
                    if (n >= max) break;
                }
            }
            o += (w > nl) ? (w - (nl - 1)) : w;      /* overlap nl-1 bytes: no name is lost at a chunk edge */
        }
    }
    return n;
}

static int FindPtr(DWORD t, DWORD* out, int max) {
    int n = 0;
    for (int k = 0; k < nr && n < max; k++) {
        size_t s = g[k].s, o = 0;
        while (o < s && n < max) {
            size_t w = (s - o > CH) ? CH : (s - o);
            if (SC(BU, g[k].p + o, w)) {
                for (size_t j = 0; j + 4 <= w; j += 4) {
                    DWORD v; memcpy(&v, BU + j, 4);
                    if (v == t) { out[n++] = (DWORD)(ULONG_PTR)(g[k].p + o + j); if (n >= max) break; }
                }
            }
            o += w;
        }
    }
    return n;
}

static void RStr(DWORD p, char* out, int cap) {
    int i = 0;
    for (; i < cap - 1; i++) {
        char c;
        if (!SC(&c, (void*)(p + i), 1)) break;
        if (!c) break;
        if (c < 0x20 || c > 0x7e) { i++; break; }
        out[i] = c;
    }
    out[i] = 0;
}

// A cvar is identified by: the name text equals the requested name, and +8 points at a numeric string.
// anyText: also accept non-numeric strings ("none", "spawned", "removed") - the readback cvar holds
// words, so the numeric test below made it unresolvable (prx=0) and the readback channel dead.
// anyText == 3: like 1 (text accepted) but silent: used by the menu control thread, which asks again every few seconds.
static DWORD ResolveCvarInner(const char* nm, int anyText) {
    int text = (anyText == 1 || anyText == 3), noisy = (anyText == 1);
    DWORD firstHit = 0;
    DWORD ns[16]; int k = FindStr(nm, ns, 16);
    for (int a = 0; a < k; a++) {
        char t[40]; RStr(ns[a], t, 39);
        if (strcmp(t, nm)) continue;
        DWORD ps[24]; int m = FindPtr(ns[a], ps, 24);
        for (int b = 0; b < m; b++) {
            DWORD p8 = 0;
            if (!SC(&p8, (void*)(ps[b] + 8), 4)) continue;
            if (p8 < 0x10000 || p8 > 0x80000000) continue;
            char v[40]; RStr(p8, v, 39);
            // a menu dvar can hold an empty string (coop_ip before anything is typed): the silent mode 3 keeps it,
            // the in-image check below still weeds out stray copies
            if (!v[0]) { if (noisy) LOGF("cand %s struct=%08lX str@%08lX EMPTY/unprintable", nm, ps[b], p8); if (anyText != 3) continue; }
            int num = 1;
            // anyText == 2: digits with an optional leading 'p'. The GSC cannot turn a float into a bare
            // string ("" + float is empty), so the net5 publisher writes "p" + x and the reader strips the p.
            for (int i = (anyText == 2 && v[0] == 'p') ? 1 : 0; v[i]; i++) {
                char c = v[i];
                if (!((c >= '0' && c <= '9') || c == '-' || c == '.' || c == '+')) { num = 0; break; }
            }
            if (noisy) LOGF("cand %s struct=%08lX str@%08lX '%s' num=%d", nm, ps[b], p8, v, num);
            // log every candidate, keep the first plausible one: copies of our own log text
            // ("coop_rx='' ...") also sit in memory and contain a quote, a real cvar value never does
            // text mode: the real cvar structs sit in the static pool (0x00786xxx); heap candidates are
            // copies of our own log lines. Take a static one at once, a heap one only as a fallback.
            // The real cvar structs are in the game's image (base 0x400000, size 0x18CA000: the pool is around
            // 0x0078xxxx). A struct below the image (seen: 0x000DEB6C for coop_lyaw) or in the heap is a
            // stray copy; taking one made tx silently send nothing. Image range only, in every mode.
            int inImage = ps[b] >= 0x00400000 && ps[b] < 0x01CCA000;
            if (text) {
                if (inImage) return ps[b];
                // mode 3 (menu dvars) takes no heap fallback: the only heap hit seen was a copy of the menu's own action
                // text ("coop_cmd" "off" ; "close" ...), which would be read as the host address. A dvar that does not
                // exist yet is simply not found yet (the editfield creates coop_ip only once something is typed).
                if (anyText != 3 && !firstHit && !strchr(v, '\'')) firstHit = ps[b];
                continue;
            }
            if (num && inImage) return ps[b];
        }
    }
    return firstHit;
}

static DWORD ResolveCvar(const char* nm, int anyText) {
    EnterCriticalSection(&LSCAN);
    DWORD r = ResolveCvarInner(nm, anyText);
    LeaveCriticalSection(&LSCAN);
    return r;
}

// The current string of a cvar, only if it is a heap string at least `need` chars long (never the exe image,
// never a short literal): the pointer in the cvar struct is read fresh on every call.
// The length is checked once per new pointer (a string the GSC has just created is the full padded
// 30+ chars); after our own write the content is shorter, so a later call accepts the pointer it already
// verified, until the GSC replaces it.
static struct { DWORD cvar, ptr; } g_cv[16];
static char* CvStr(DWORD cvar, size_t need) {
    DWORD sp = 0;
    if (!SC(&sp, (void*)(cvar + 8), 4) || sp < 0x01000000) return NULL;
    int slot = -1;
    for (int i = 0; i < 16; i++) { if (g_cv[i].cvar == cvar) { slot = i; break; } if (slot < 0 && !g_cv[i].cvar) slot = i; }
    if (slot >= 0 && g_cv[slot].cvar == cvar && g_cv[slot].ptr == sp) return (char*)sp;
    size_t n = 0; char c;
    while (n < need && SC(&c, (void*)(sp + n), 1) && c) n++;
    if (n < need) return NULL;
    if (slot >= 0) { g_cv[slot].cvar = cvar; g_cv[slot].ptr = sp; }
    return (char*)sp;
}
// plain read for logging
static const char* CvPeek(DWORD cvar, char* out, size_t cap) {
    DWORD sp = 0; out[0] = 0;
    if (SC(&sp, (void*)(cvar + 8), 4) && sp >= 0x00010000) RStr(sp, out, (int)cap);
    return out;
}

// Log lines also go to <ip>:<port> by UDP while a sink is open (the guest -> the host's log_collector).
static void OpenLogSink(const char* ip, int port) {
    EnterCriticalSection(&L);
    if (g_logSock != INVALID_SOCKET) { closesocket(g_logSock); g_logSock = INVALID_SOCKET; }
    if (ip && port > 0) {
        unsigned long a = inet_addr(ip);
        if (a != INADDR_NONE) {
            g_logSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            memset(&g_logAddr, 0, sizeof g_logAddr);
            g_logAddr.sin_family = AF_INET; g_logAddr.sin_port = htons((u_short)port); g_logAddr.sin_addr.s_addr = a;
        }
    }
    LeaveCriticalSection(&L);
}

// Strictly a.b.c.d with each part 0..255 (inet_addr also accepts "26." / "1.2" / hex, which a half-typed field would hit).
static int ValidIPv4(const char* s) {
    int parts = 0, digits = 0, val = 0;
    if (!s || !*s) return 0;
    for (const char* p = s;; p++) {
        if (*p >= '0' && *p <= '9') { val = val * 10 + (*p - '0'); digits++; if (digits > 3 || val > 255) return 0; }
        else if (*p == '.' || *p == 0) {
            if (!digits) return 0;
            parts++; digits = 0; val = 0;
            if (*p == 0) break;
        } else return 0;
    }
    return parts == 4;
}

// Menu mode: apply the player's choice. mode 0 off, 1 host (the guest is learned from its first packet), 2 join <ip>.
static void MenuEnable(int mode) {
    g_mode = mode; g_hasPeer = 1;
    if (!g_listenPort) { g_listenPort = MENU_PORT; g_tag = MENU_PORT; }
    InterlockedExchange(&g_enabled, 1);   // lets the UDP thread bind and the work thread start looking for the mission
}

// Join a host whose address is known. keepDiscover: the last-host fallback keeps listening for a real beacon.
static void SetPeerJoin(const char* ip, int keepDiscover) {
    if (!LOOPBACK_OK && !strncmp(ip, "127.", 4)) { LOGF("menu: JOIN %s refused: enter the address of the other PC (or 'auto')", ip); return; }
    strncpy(g_peerIp, ip, sizeof g_peerIp - 1); g_peerIp[sizeof g_peerIp - 1] = 0;
    g_peerAuto = 0; g_peerAddr = inet_addr(ip); g_peerKnown = 1;
    g_peerPort = MENU_PORT; g_logPort = MENU_LOGPORT;
    OpenLogSink(ip, MENU_LOGPORT);
    if (!keepDiscover) g_discover = 0;
    MenuEnable(2);
    LOGF("menu: JOIN %s (send to %s:%d, listen %d, log lines forwarded to %d)", ip, ip, MENU_PORT, MENU_PORT, MENU_LOGPORT);
}

static void ApplyMode(int mode, const char* ip) {
    if (mode == 0) {
        g_discover = 0; g_mode = 0; g_hasPeer = 0; OpenLogSink(NULL, 0);
        LOGF("menu: co-op off, nothing is sent any more");
        return;
    }
    if (mode == 2) {
        if (!ip || !ip[0] || !_stricmp(ip, "auto")) strcpy(g_prefIp, "auto");
        else if (ValidIPv4(ip)) { strncpy(g_prefIp, ip, sizeof g_prefIp - 1); g_prefIp[sizeof g_prefIp - 1] = 0; }
        if (!ip || !ip[0] || !strcmp(ip, "_") || !_stricmp(ip, "auto")) {
            // no address typed: find the host on the network by its beacon (see BEACON / DISC)
            strcpy(g_peerIp, "(auto: waiting for a host beacon)");
            EnterCriticalSection(&L);
            g_peerAuto = 0; g_peerKnown = 0; g_peerTok = 0; g_peerPort = MENU_PORT; g_logPort = 0;
            LeaveCriticalSection(&L);
            OpenLogSink(NULL, 0);
            int wasHost = LOOPBACK_OK && ((g_mode == 1) || !strcmp(g_lastHost, "127.0.0.1"));                 // this very game was the host a moment ago (solo test): it is the host to join
            g_discover = 1;
            MenuEnable(2);
            LOGF("menu: JOIN auto - looking for a host on the network (beacons on UDP %d)%s%s", BEACON_PORT,
                 g_lastHost[0] ? "; fallback after 10 s: the last host " : "", g_lastHost);
            if (wasHost) { LOGF("menu: JOIN auto: this game was the host / the last host is 127.0.0.1 (solo test): joining 127.0.0.1 now (a real beacon still wins)"); SetPeerJoin("127.0.0.1", 1); }
            return;
        }
        if (!ValidIPv4(ip)) { LOGF("menu: JOIN needs 'auto' or a valid IPv4 address of the host (a.b.c.d), got '%s'", ip); return; }
        SetPeerJoin(ip, 0);
        return;
    }
    g_discover = 0;
    strcpy(g_peerIp, "(auto: first guest packet)");
    EnterCriticalSection(&L);
    g_peerAuto = 1; g_peerKnown = 0; g_peerTok = 0; g_peerPort = MENU_PORT; g_logPort = 0;
    LeaveCriticalSection(&L);
    OpenLogSink(NULL, 0);
    MenuEnable(1);
    LOGF("menu: HOST (listen %d; the guest is learned from its first packet; announcing on UDP %d)", MENU_PORT, BEACON_PORT);
}

// Broadcast targets: 255.255.255.255 plus the directed broadcast of every active IPv4 adapter (a VPN adapter such as
// Radmin's does not get the limited broadcast, only the one for its own subnet, e.g. 26.255.255.255).
static int BroadcastTargets(unsigned long* out, int max) {
    int n = 0;
    out[n++] = 0xFFFFFFFFul;
    ULONG size = 16384;
    IP_ADAPTER_ADDRESSES* buf = (IP_ADAPTER_ADDRESSES*)malloc(size);
    if (!buf) return n;
    ULONG fl = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG r = GetAdaptersAddresses(AF_INET, fl, NULL, buf, &size);
    if (r == ERROR_BUFFER_OVERFLOW) { free(buf); buf = (IP_ADAPTER_ADDRESSES*)malloc(size); if (!buf) return n; r = GetAdaptersAddresses(AF_INET, fl, NULL, buf, &size); }
    if (r == NO_ERROR) {
        for (IP_ADAPTER_ADDRESSES* a = buf; a && n < max; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            for (IP_ADAPTER_UNICAST_ADDRESS* u = a->FirstUnicastAddress; u && n < max; u = u->Next) {
                struct sockaddr_in* sa = (struct sockaddr_in*)u->Address.lpSockaddr;
                if (!sa || sa->sin_family != AF_INET) continue;
                unsigned long ip = ntohl(sa->sin_addr.s_addr);
                if ((ip >> 16) == 0xA9FE) continue;                              // 169.254.x.x: link-local, no use
                unsigned p = u->OnLinkPrefixLength;
                if (p == 0 || p > 30) continue;
                unsigned long mask = 0xFFFFFFFFul << (32 - p);
                unsigned long b = htonl((ip & mask) | ~mask);
                int dup = 0; for (int i = 0; i < n; i++) if (out[i] == b) dup = 1;
                if (!dup) out[n++] = b;
            }
        }
    }
    free(buf);
    return n;
}

// HOST side: while hosting, announce ourselves so a guest can click JOIN without typing an address. Quiet when not hosting.

/* Modularized implementation units (unity-build includes) */
#include "cod2net5_net.inc.c"
#include "cod2net5_world.inc.c"
#include "cod2net5_ui.inc.c"
#include "cod2net5_script.inc.c"
