static DWORD WINAPI BEACON(LPVOID p) {
    (void)p;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    BOOL on = TRUE;
    if (s == INVALID_SOCKET) return 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (char*)&on, sizeof on);
    int seq = 0, logged = 0;
    while (!g_quit) {
        if (g_mode != 1 || !g_hasPeer) { SleepQ(500); logged = 0; continue; }
        unsigned long t[24]; int n = BroadcastTargets(t, 24);
        char msg[64]; int len = _snprintf(msg, sizeof msg - 1, BEACON_MAGIC " %d %d", MENU_PORT, seq++);
        struct sockaddr_in to; memset(&to, 0, sizeof to); to.sin_family = AF_INET; to.sin_port = htons(BEACON_PORT);
        for (int i = 0; i < n; i++) { to.sin_addr.s_addr = t[i]; sendto(s, msg, len, 0, (struct sockaddr*)&to, sizeof to); }
        if (!logged) { LOGF("host: announcing on the network (UDP %d, %d broadcast targets); a guest can click JOIN with 'auto'", BEACON_PORT, n); logged = 1; }
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK); sendto(s, msg, len, 0, (struct sockaddr*)&to, sizeof to);   // a guest on this very PC (solo test)
        SleepQ(g_peerKnown ? 1000 : 500);    // a guest that clicks JOIN again must find the host within a second (it was 8 s once a guest had been seen)
    }
    closesocket(s);
    return 0;
}

// GUEST side ("auto"): listen for the host's beacon and take the first sender's address. If nothing is heard for 10 s,
// fall back to the host that answered last time; a real beacon that arrives later still wins.
static DWORD WINAPI DISC(LPVOID p) {
    (void)p;
    while (!g_quit) {
        if (!g_discover) { SleepQ(300); continue; }
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) { SleepQ(2000); continue; }
        BOOL re = TRUE; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char*)&re, sizeof re);
        struct sockaddr_in a; memset(&a, 0, sizeof a);
        a.sin_family = AF_INET; a.sin_port = htons(BEACON_PORT); a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(s, (struct sockaddr*)&a, sizeof a) == SOCKET_ERROR) {
            LOGF("discovery: cannot listen on UDP %d (error %d); type the host's address instead", BEACON_PORT, WSAGetLastError());
            closesocket(s); SleepQ(5000); continue;
        }
        DWORD to = 500; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&to, sizeof to);
        DWORD t0 = GetTickCount(); int fb = 0;
        LOGF("discovery: listening for a host beacon on UDP %d", BEACON_PORT);
        while (g_discover && !g_quit) {
            char b[128]; struct sockaddr_in from; int fl = sizeof from;
            int r = recvfrom(s, b, sizeof b - 1, 0, (struct sockaddr*)&from, &fl);
            if (r > 0) {
                b[r] = 0;
                if (strncmp(b, BEACON_MAGIC " ", sizeof BEACON_MAGIC) != 0) continue;
                char ipstr[32]; strncpy(ipstr, inet_ntoa(from.sin_addr), sizeof ipstr - 1); ipstr[sizeof ipstr - 1] = 0;
                if (!ValidIPv4(ipstr)) continue;
                LOGF("discovery: host found at %s (its beacon)", ipstr);
                SetPeerJoin(ipstr, 0);          // clears g_discover: the loop ends
                break;
            }
            if (!fb && g_lastHost[0] && ValidIPv4(g_lastHost) && (LOOPBACK_OK || strncmp(g_lastHost, "127.", 4)) && GetTickCount() - t0 > 10000) {
                fb = 1;
                LOGF("discovery: no beacon for 10 s; trying the last host %s (still listening for a beacon)", g_lastHost);
                SetPeerJoin(g_lastHost, 1);
            }
        }
        closesocket(s);
    }
    return 0;
}

static void PhApply(const char* b) {   /* "PH <world id> <damage>": queue one player-hit event for the script */
    char wid[44]; long pdmg = -1;
    if (sscanf(b + 3, "%43s %ld", wid, &pdmg) != 2 || !SecWorldId(wid) || pdmg <= 0 || pdmg > 300) {
        LOGF("player hit packet refused: %s", b);
        return;
    }
    EnterCriticalSection(&L);
    LONG h = g_phHead;
    if (h - g_phTail < 16) {
        WorldNumEv* e = &g_phIn[h & 15];
        strcpy(e->wid, wid); e->val = (int)pdmg;
        g_phHead = h + 1;
        LeaveCriticalSection(&L);
        LOGF("player hit queued: %s dmg=%ld", wid, pdmg);
    } else {
        g_phTail = h - 15;
        LeaveCriticalSection(&L);
        LOGF("player hit dropped (the script is not consuming it): %s", wid);
    }
}

static DWORD WINAPI UDP(LPVOID p) {
    (void)p;
    while (!g_enabled && !g_quit) Sleep(250);        // menu mode: nothing listens until Host / Join is clicked
    if (g_quit) return 0;
    int port = g_listenPort;
    g_tag = port;
    LOGF("peer %s, log forwarding %s", g_hasPeer ? g_peerIp : "none (receive only)", g_logSock != INVALID_SOCKET ? "on" : "off");
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) { LOGF("socket fail"); return 1; }
    g_udpSock = s;                          // CoopStop closes it to unblock the recvfrom below
    {   /* keep ICMP "port unreachable" from turning into a permanent WSAECONNRESET stream */
        BOOL off = FALSE; DWORD ignored = 0;
        if (WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, NULL, 0, &ignored, NULL, NULL) != 0)
            LOGF("udp: could not disable WSAECONNRESET reporting (error %d); a lost peer may log recv errors", WSAGetLastError());
    }
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(port);
    // loopback unless the peer is on another machine (then the packets arrive from the LAN).
    // The listener only parses numbers into cvar strings; it is still reachable from the LAN while open.
    // ALWAYS all interfaces: the socket lives as long as the game and the peer may change from 127.0.0.1 (the fast solo join) to a real address;
    // a socket bound to loopback cannot send to any other address (WSAENETUNREACH), which left a guest silent (host rx=0) after the 0.7.7 fast join.
    int lan = 1;
    a.sin_addr.s_addr = htonl(lan ? INADDR_ANY : INADDR_LOOPBACK);
    LOGF("listen on %s", lan ? "all interfaces (peer is remote)" : "loopback");
    if (bind(s, (struct sockaddr*)&a, sizeof a) == SOCKET_ERROR) {
        LOGF("bind %d FAILED err=%d", port, WSAGetLastError());
        return 1;
    }
    LOGF("udp bound %d", port);
    char b[256];
    while (!g_quit) {
        struct sockaddr_in from; int fl = sizeof from;
        int r = recvfrom(s, b, sizeof b - 1, 0, (struct sockaddr*)&from, &fl);
        if (r <= 0) {
            if (g_quit) break;
            int e = WSAGetLastError();
            static DWORD lastErrLog = 0; static int lastErr = 0;
            DWORD nowt = GetTickCount();
            if (e != lastErr || nowt - lastErrLog > 30000) { lastErr = e; lastErrLog = nowt; LOGF("recv err %d", e); }
            Sleep(e == WSAECONNRESET ? 10 : 50);
            continue;
        }
        b[r] = 0;
        double peerSilent = PeerSilentMs();
        int peerStale = peerSilent > PEER_TIMEOUT_MS;
        {   /* 0.8.0 transport envelope: "#<16-hex-token> <payload>" on every peer-to-peer packet.
               Loopback local test commands ("C ...", "anim ...", "level ...") may arrive without a token. */
            unsigned long fsrc = from.sin_addr.s_addr;
            int isLoop = (fsrc == inet_addr("127.0.0.1"));
            int hasTok = 0;
            unsigned long long pktTok = 0;
            if (r >= 18 && b[0] == '#' && b[17] == ' ') {
                int hexOk = 1;
                for (int hi = 1; hi <= 16; hi++) {
                    char hc = b[hi];
                    if (!((hc >= '0' && hc <= '9') || (hc >= 'a' && hc <= 'f') || (hc >= 'A' && hc <= 'F'))) { hexOk = 0; break; }
                }
                if (hexOk) {
                    pktTok = strtoull(b + 1, NULL, 16);
                    if (pktTok != 0) {
                        hasTok = 1;
                        memmove(b, b + 18, (size_t)(r - 18 + 1));
                        r -= 18;
                    }
                }
            }
            if (!hasTok && !isLoop) {
                static DWORD lastNoTok = 0; static unsigned long lastNoTokSrc = 0; DWORD tnow = GetTickCount();
                if (fsrc != lastNoTokSrc || tnow - lastNoTok > 30000) {
                    lastNoTokSrc = fsrc; lastNoTok = tnow;
                    LOGF("ignored a packet without 0.8.0 session token from %s (%d bytes)", inet_ntoa(from.sin_addr), r);
                }
                continue;
            }
            int isPose = ((b[0] >= '0' && b[0] <= '9') || b[0] == '-' || b[0] == '.');
            int isHello = (b[0] == 'H' && b[1] == ' ');
            int allowed = isLoop && (TestMode() || LOOPBACK_OK);       /* audit F12: another process on this PC is not the partner unless a test is on */
            if (!allowed) {
                EnterCriticalSection(&L);
                unsigned long long tokSnap = g_peerTok;
                int peerKnownSnap = g_peerKnown;
                unsigned long peerAddrSnap = g_peerAddr;
                LeaveCriticalSection(&L);
                allowed = SecPeerAdmit(g_mode, peerKnownSnap, g_peerAuto, fsrc == peerAddrSnap,
                                       isPose, isHello, tokSnap, b,
                                       peerStale || (peerKnownSnap && fsrc == peerAddrSnap && (isPose || isHello)));
                if (allowed && hasTok) {
                    if (g_mode == 2) {
                        if (tokSnap == 0 || peerStale) {
                            EnterCriticalSection(&L); g_peerTok = pktTok; LeaveCriticalSection(&L);
                        } else if (pktTok != tokSnap) {
                            allowed = 0;
                        }
                    } else if (peerKnownSnap && tokSnap != 0 && pktTok != tokSnap) {
                        if (!((isHello || isPose) && (peerStale || fsrc == peerAddrSnap)))
                            allowed = 0;
                    }
                }
            }
            if (!allowed) {
                static DWORD lastBadLog = 0; static unsigned long lastBadSrc = 0; DWORD tnow = GetTickCount();
                if (fsrc != lastBadSrc || tnow - lastBadLog > 30000) {
                    lastBadSrc = fsrc; lastBadLog = tnow;
                    LOGF("ignored a packet from %s: that is not the partner (first byte '%c', %d bytes)", inet_ntoa(from.sin_addr), (b[0] >= 32 && b[0] < 127) ? b[0] : '?', r);
                }
                continue;
            }
            if ((!strncmp(b, "anim ", 5) || !strncmp(b, "level ", 6) || !strncmp(b, "C ", 2)) && !TestMode()) {
                static DWORD lastTc; if (GetTickCount() - lastTc > 30000) { lastTc = GetTickCount(); LOGF("ignored a test command: create the file coop_testmode.txt in the game folder to allow them"); }
                continue;
            }
            if ((!strncmp(b, "anim ", 5) || !strncmp(b, "level ", 6)) && !isLoop) { LOGF("ignored a test command from %s (only this PC may send it)", inet_ntoa(from.sin_addr)); continue; }
            if (!strncmp(b, "C ", 2)) LOGF("test cmd raw: [%s]", b);
        }
        { EnterCriticalSection(&L); g_lastPeerMs = NowMs(); LeaveCriticalSection(&L); }   /* any accepted packet keeps the link alive */
        if (!strncmp(b, "anim ", 5)) {   // pose command: "anim N" -> cvar coop_anim, no console needed
            g_anim = atoi(b + 5);
            g_animNew = 1;
            LOGF("anim command %d", g_anim);
            continue;
        }
        if (!strncmp(b, "C anim ", 7) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) {   // dev test from this PC only: "C anim <0-9>" plays a test pose on the puppet (console variable coop_anim)
            int an = atoi(b + 7); char cmd[48]; _snprintf(cmd, sizeof cmd, "set coop_anim %d\n", (an >= 1 && an <= 6) ? an + 10 : 1);   /* test poses are 11-16: the script sets coop_anim to 1 by itself (the calm default) */
            LOGF("test: puppet pose %d %s", an, CbufAdd(cmd) ? "queued" : "FAILED"); continue;
        }
        if (!strncmp(b, "C wp ", 5) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) {   // dev test from this PC only: "C wp <world id> <x> <y> <z> <yaw>" injects one world-position event, exactly as a WP packet from the host would
            char pkt[128]; _snprintf(pkt, sizeof pkt - 1, "WP %s", b + 5); pkt[sizeof pkt - 1] = 0;
            char wid[44]; long wx, wy, wz, wyaw;
            if (SecWorldPosPkt(pkt, wid, sizeof wid, &wx, &wy, &wz, &wyaw)) {
                LONG h = g_posHead;
                if (h - g_posTail < 32) {
                    WorldPosEv* e = &g_posIn[h & 31];
                    strcpy(e->wid, wid);
                    e->p[0] = (int)wx; e->p[1] = (int)wy; e->p[2] = (int)wz; e->yaw = (int)wyaw;
                    g_posHead = h + 1;
                    LOGF("test: world position injected: %s %ld %ld %ld yaw %ld", wid, wx, wy, wz, wyaw);
                } else LOGF("test: world position queue is full");
            } else LOGF("test: bad world position command '%s'", b);
            continue;
        }
        if (!strncmp(b, "C fade", 6) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) { InterlockedExchange(&g_peerDeathFx, 1); LOGF("test: kill of the local player requested"); continue; }   // dev test from this PC only
        if (!strncmp(b, "C loadgame ", 11) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) {   // dev test from this PC only: "C loadgame <save name>"
            char nm[80]; int n2 = 0;
            for (const char* q = b + 11; *q && n2 < 70; q++) {
                if ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_' || *q == '-' || *q == '/') nm[n2++] = *q; else break;
            }
            nm[n2] = 0;
            if (n2 > 0) { char cmd[120]; _snprintf(cmd, sizeof cmd, "loadgame %s\n", nm); LOGF("test: console command loadgame %s %s", nm, CbufAdd(cmd) ? "queued" : "FAILED"); }
            continue;
        }
        if (!strncmp(b, "level ", 6)) {  // test automation: "level <name>" -> the script calls changelevel
            char nm[40]; int n2 = 0;
            for (const char* q = b + 6; *q && n2 < 38; q++) {
                if ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') || *q == '_') nm[n2++] = *q; else break;
            }
            nm[n2] = 0;
            if (n2 > 0) { EnterCriticalSection(&L); strcpy(g_pendLevel, nm); LeaveCriticalSection(&L); LOGF("level change requested: %s", nm); }
            continue;
        }
        if (!strncmp(b, "C map ", 6) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) {   // dev test from this PC only: "C map <name>" starts a level through the engine's own console command (the same route MissionFollow uses)
            char nm[40]; int n2 = 0;
            for (const char* q = b + 6; *q && n2 < 38; q++) {
                if ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') || *q == '_') nm[n2++] = *q; else break;
            }
            nm[n2] = 0;
            if (n2 > 0) { char cmd[64]; _snprintf(cmd, sizeof cmd, "map %s\n", nm); LOGF("test: console \"map %s\" %s", nm, CbufAdd(cmd) ? "queued" : "FAILED"); }
            continue;
        }
        if (!strncmp(b, "C set ", 6) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) {   // dev test from this PC only: "C set <cvar> <value>" queues the console command (test switches at runtime)
            char nm[32]; int n2 = 0; const char* q = b + 6;
            while (*q && *q != ' ' && n2 < 30) { char c = *q++; if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') nm[n2++] = c; else break; }
            nm[n2] = 0;
            char val[32]; int n3 = 0;
            while (*q == ' ') q++;
            while (*q && n3 < 30) { char c = *q++; if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '#' || c == '-') val[n3++] = c; else break; }
            val[n3] = 0;
            if (n2 > 0) { char cmd[96]; _snprintf(cmd, sizeof cmd, "set %s %s\n", nm, val); LOGF("test: console \"set %s %s\" %s", nm, val, CbufAdd(cmd) ? "queued" : "FAILED"); }
            continue;
        }
        if (!strncmp(b, "C freeze ", 9) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) {   // dev test from this PC only: "C freeze <entity number> <0|1>" stops the actor's think by pushing its next-think time out of reach
            /* Stage 5 groundwork: FUN_004DA090 runs an actor's think only when 0 < entity+0x138 <= current time (ms),
               so a value far in the future makes the dispatcher skip that actor forever, per actor and without a code
               patch. The think function itself would re-arm the timer, but it never runs. */
            int ent = -1, on = 1;
            if (sscanf(b + 9, "%d %d", &ent, &on) >= 1 && ent >= 0 && ent < 0x800) {
                DWORD addr = 0x1B15F00u + (DWORD)ent * 0x1FCu + 0x138u;
                /* IMPORTANT: the dispatcher runs the think only when 0 < next-think <= now, so writing 0 does NOT resume the
                   actor, it disables it forever as well. A positive value in the past (1) makes it fire on the next tick; the
                   think function then re-arms the field itself. */
                int v = on ? 0x7FFFFFF0 : 1;
                if (SW((void*)(ULONG_PTR)addr, &v, 4))
                    LOGF("test: think %s for entity %d (next-think at 0x%08lX = 0x%08X)", on ? "frozen" : "resumed", ent, (unsigned long)addr, (unsigned)v);
                else LOGF("test: cannot write entity %d next-think at 0x%08lX", ent, (unsigned long)addr);
            } else LOGF("test: bad freeze command '%s'", b);
            continue;
        }
        if (!strncmp(b, "C ap ", 5) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) {   // dev test from this PC only: "C ap <world id> <8 hex words>" feeds an animation packet through the real handler
            char pkt[200]; _snprintf(pkt, sizeof pkt - 1, "AP %s", b + 5); pkt[sizeof pkt - 1] = 0;
            AnimApplyPacket(pkt);
            LOGF("test: animation packet injected: %s", pkt);
            continue;
        }
        if (!strncmp(b, "C pose ", 7) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) {   // dev test from this PC only: "C pose <srcEnt> <dstEnt>" copies the animation state (pool slot +0xD4, +0x170..0x188) from one actor to another, validated
            int se = -1, de = -1;
            if (sscanf(b + 7, "%d %d", &se, &de) == 2 && se >= 0 && se < 0x800 && de >= 0 && de < 0x800) {
                DWORD ep[2] = { 0x1B15F00u + (DWORD)se * 0x1FCu, 0x1B15F00u + (DWORD)de * 0x1FCu };
                DWORD slot[2] = { 0, 0 };
                if (SC(&slot[0], (void*)(ULONG_PTR)(ep[0] + 0x100u), 4) && SC(&slot[1], (void*)(ULONG_PTR)(ep[1] + 0x100u), 4)
                    && slot[0] > 0x400000u && slot[0] < 0x20000000u && slot[1] > 0x400000u && slot[1] < 0x20000000u) {
                    static const DWORD offs[8] = { 0x0D4, 0x170, 0x174, 0x178, 0x17C, 0x180, 0x184, 0x188 };
                    int wrote = 0;
                    for (int i = 0; i < 8; i++) {
                        DWORD v = 0;
                        if (!SC(&v, (void*)(ULONG_PTR)(slot[0] + offs[i]), 4)) continue;
                        if (i == 0) { if (v > 0x10000u) continue; }                     /* the index word */
                        else {                                                                  /* the pose words: finite, sane magnitude */
                            if ((v & 0x7F800000u) == 0x7F800000u) continue;                   /* NaN / inf */
                            float f; memcpy(&f, &v, 4);
                            if (fabsf(f) > 100000.0f) continue;
                        }
                        if (SW((void*)(ULONG_PTR)(slot[1] + offs[i]), &v, 4)) wrote++;
                    }
                    LOGF("test: pose copied from entity %d to %d (slot 0x%08lX -> 0x%08lX, %d of 8 words)", se, de,
                         (unsigned long)slot[0], (unsigned long)slot[1], wrote);
                } else LOGF("test: pose copy: cannot read the slots of %d/%d", se, de);
            } else LOGF("test: bad pose command '%s'", b);
            continue;
        }
        if (!strncmp(b, "C p", 3)) LOGF("probe: [%s] from=%s", b, inet_ntoa(from.sin_addr));
        if (!strncmp(b, "C ph ", 5) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) {   /* "C ph " is five characters: a length of six compared the literal's NUL against the first letter of the id */   // dev test: "C ph <wid> <dmg>" queues a player-hit event as the host would
            char pkt[64]; _snprintf(pkt, sizeof pkt - 1, "PH %s", b + 5); pkt[sizeof pkt - 1] = 0;
            PhApply(pkt);
            LOGF("test: player hit injected: %s", pkt);
            continue;
        }
        if (!strncmp(b, "C ver ", 6) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) {   // dev test from this PC only: "C ver <version>" sends this PC a fake "V" report, so the version gate can be exercised on one machine
            char pkt[64]; _snprintf(pkt, sizeof pkt - 1, "V %s", b + 6); pkt[sizeof pkt - 1] = 0;
            struct sockaddr_in to; memset(&to, 0, sizeof to);
            to.sin_family = AF_INET; to.sin_addr.s_addr = inet_addr("127.0.0.1"); to.sin_port = htons((u_short)g_peerPort);
            if (g_udpSock != INVALID_SOCKET) SendPeer(g_udpSock, pkt, (int)strlen(pkt), &to);
            LOGF("test: injected version report '%s'", pkt);
            continue;
        }        if (!strncmp(b, "C rd ", 5) && from.sin_addr.s_addr == inet_addr("127.0.0.1")) {   // dev test from this PC only: "C rd <hexaddr> [ndwords]" logs a read-only dump of game memory
            unsigned long a2 = 0; int nd = 8;
            if (sscanf(b + 5, "%lx %d", &a2, &nd) >= 1 && a2 >= 0x00400000u && a2 < 0x20000000u) {
                if (nd < 1 || nd > 32) nd = 8;
                char line[512]; int o = 0;
                o += _snprintf(line + o, sizeof line - o, "test: read 0x%08lX:", a2);
                for (int i = 0; i < nd && o < (int)sizeof line - 16; i++) {
                    DWORD v = 0;
                    if (SC(&v, (void*)(ULONG_PTR)(a2 + (unsigned long)i * 4), 4)) o += _snprintf(line + o, sizeof line - o, " %08lX", (unsigned long)v);
                    else { o += _snprintf(line + o, sizeof line - o, " ????????"); }
                }
                LOGF("%s", line);
            } else LOGF("test: bad read command '%s'", b);
            continue;
        }
        if (!strncmp(b, "K ", 2)) {      // enemy kill event from the peer: "K x y z id"
            float kx, ky, kz; long kid = 0;
            if (sscanf(b + 2, "%f %f %f %ld", &kx, &ky, &kz, &kid) == 4 && fabsf(kx) < 1e6f && fabsf(ky) < 1e6f && fabsf(kz) < 1e6f) {
                EnterCriticalSection(&L);
                int dup = 0;
                for (int i = 0; i < 32; i++) if (g_kSeen[i] == kid && kid != 0) dup = 1;
                if (!dup) {
                    g_kSeen[g_kSeenN++ & 31] = kid;
                    LONG h = g_kInHead;
                    if (h - g_kInTail < 16) {
                        KillEv* e = &g_kIn[h & 15]; e->p[0] = kx; e->p[1] = ky; e->p[2] = kz; e->id = kid; e->key[0] = 0;
                        {   /* an optional key of the killed character ("K x y z id key"): letters, digits and "_" only */
                            const char* kp = b + 2; int sp = 0;
                            while (*kp && sp < 4) { if (*kp == ' ') sp++; kp++; }
                            int n = 0;
                            if (sp >= 4) for (; *kp && n < 30; kp++) { if ((*kp >= 'a' && *kp <= 'z') || (*kp >= 'A' && *kp <= 'Z') || (*kp >= '0' && *kp <= '9') || *kp == '_') e->key[n++] = *kp; else break; }
                            e->key[n] = 0;
                        }
                        g_kInHead = h + 1;
                        char kkey[32]; strcpy(kkey, e->key);
                        LeaveCriticalSection(&L);
                        if (kkey[0]) LOGF("kill event received #%ld at %.0f %.0f %.0f key %s", kid, kx, ky, kz, kkey);
                        else LOGF("kill event received #%ld at %.0f %.0f %.0f", kid, kx, ky, kz);
                    } else { LeaveCriticalSection(&L); }
                } else { LeaveCriticalSection(&L); }
            }
            continue;
        }
        if (!strcmp(b, "WR")) {          // stage 1 resync: the guest asks for a snapshot of the world (it has just loaded a world of its own)
            if (g_mode != 2 && !SoloMirror()) {
                InterlockedExchange(&g_wSnapDue, 1);
                LOGF("world snapshot requested by the guest");
            }
            continue;
        }
        /* version gate: world state from another build is dropped, not applied (see VerMismatch) */
        if ((!strncmp(b, "WD ", 3) || !strncmp(b, "WH ", 3) || !strncmp(b, "HD ", 3) || !strncmp(b, "WP ", 3) || !strncmp(b, "AP ", 3)) && VerMismatch()) {
            static LONG vdrop;
            if ((InterlockedIncrement(&vdrop) % 100) == 1) LOGF("sync paused: the partner runs another version (%ld world packets dropped)", (long)vdrop);
            continue;
        }
        if (!strcmp(b, "RR")) {          // the host asks both PCs to go back to the last checkpoint (F9)
            if (g_mode == 2 && !SoloMirror()) {
                if (!g_deathPending) LOGF("reload: the host asks for a checkpoint reload");
                InterlockedExchange(&g_deathPending, 1);
            }
            continue;
        }
        if (!strncmp(b, "WD ", 3)) {     // stage 1: a death that names the actor: "WD <world id> <seq>" (a claim from the guest, the authority from the host)
            char wid[44]; long wseq = 0;
            if (SecWorldPkt(b, wid, sizeof wid, &wseq)) {
                EnterCriticalSection(&L);
                int dup = 0;
                for (int i = 0; i < 32; i++) if (g_wSeen[i] == (LONG)wseq && wseq != 0) dup = 1;
                if (dup) { LeaveCriticalSection(&L); LOGF("world death dropped (copy of sequence %ld): %s", wseq, wid); continue; }
                g_wSeen[g_wSeenN++ & 31] = (LONG)wseq;
                LONG h = g_wInHead;
                if (h - g_wInTail < 16) {
                    WorldEv* e = &g_wIn[h & 15];
                    strcpy(e->wid, wid); e->seq = (LONG)wseq;
                    g_wInHead = h + 1;
                    LeaveCriticalSection(&L);
                    LOGF("world death received: %s (seq %ld) %s", wid, wseq,
                         g_mode == 2 ? "from the host" : "a kill claim from the guest");
                } else { LeaveCriticalSection(&L); LOGF("world death dropped (the script is not consuming them): %s", wid); }
            } else LOGF("world death packet refused: it does not name an actor");
            continue;
        }
        if (!strncmp(b, "WH ", 3) || !strncmp(b, "HD ", 3)) {   // stage 1: health of one actor (WH host -> guest) / a damage claim (HD guest -> host)
            char wid[44]; long wval = -1, wseq = -1;
            const char* tag = b[1] == 'H' ? "WH" : "HD";
            if (SecWorldStatePkt(b, tag, wid, sizeof wid, &wval, &wseq)) {
                LONG h;
                if (b[1] == 'H') {          /* the host's health: idempotent, an out-of-order copy is harmless (the guest only ever lowers health) */
                    EnterCriticalSection(&L);
                    h = g_hpHead;
                    if (h - g_hpTail < 16) {
                        WorldNumEv* e = &g_hpIn[h & 15];
                        strcpy(e->wid, wid); e->val = (int)wval; e->seq = (LONG)wseq;
                        g_hpHead = h + 1;
                        LeaveCriticalSection(&L);
                    } else { LeaveCriticalSection(&L); LOGF("world health dropped (the script is not consuming it): %s", wid); }
                } else {                    /* a damage claim must be applied exactly once */
                    EnterCriticalSection(&L);
                    int dup = 0;
                    for (int i = 0; i < 32; i++) if (g_hitSeen[i] == (LONG)wseq && wseq != 0) dup = 1;
                    if (dup) { LeaveCriticalSection(&L); continue; }
                    g_hitSeen[g_hitSeenN++ & 31] = (LONG)wseq;
                    h = g_hitHead;
                    if (h - g_hitTail < 16) {
                        WorldNumEv* e = &g_hitIn[h & 15];
                        strcpy(e->wid, wid); e->val = (int)wval; e->seq = (LONG)wseq;
                        g_hitHead = h + 1;
                        LeaveCriticalSection(&L);
                        LOGF("world damage claim received: %s %ld", wid, wval);
                    } else { LeaveCriticalSection(&L); LOGF("world damage dropped (the script is not consuming it): %s", wid); }
                }
            } else LOGF("world health packet refused: bad id, value or format");
            continue;
        }
        if (!strncmp(b, "PH ", 3)) {   // stage 5: "PH <world id> <damage>": the host says that actor hit our player
            PhApply(b);
            continue;
        }
        if (!strncmp(b, "WP ", 3)) {     // stage 2: "WP <world id> <x> <y> <z> <yaw>": where that actor stands on the host
            char wid[44]; long wx, wy, wz, wyaw;
            if (SecWorldPosPkt(b, wid, sizeof wid, &wx, &wy, &wz, &wyaw)) {
                EnterCriticalSection(&L);
                LONG h = g_posHead;
                if (h - g_posTail < 32) {
                    WorldPosEv* e = &g_posIn[h & 31];
                    strcpy(e->wid, wid);
                    e->p[0] = (int)wx; e->p[1] = (int)wy; e->p[2] = (int)wz; e->yaw = (int)wyaw;
                    g_posHead = h + 1;
                } else g_posTail = h - 31;      /* full: drop the oldest, a position is only worth the newest */
                LeaveCriticalSection(&L);
            } else LOGF("world position packet refused: bad id or format");
            continue;
        }
        if (!strncmp(b, "AP ", 3)) {     // stage 5: "AP <world id> <8 hex words>": the host's animation state for that actor
            AnimApplyPacket(b);
            continue;
        }

        if (!strncmp(b, "R ", 2)) {      // the peer is in a mission and ready: "R <map> <skill>"
            RdyEv re; memset(&re, 0, sizeof re); char mp[48]; int sk = 0, ok = 1;
            if (sscanf(b + 2, "%47s %d", mp, &sk) == 2) {
                for (const char* q = mp; *q; q++) if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_' || *q == '-')) ok = 0;
                if (ok) { strcpy(re.map, mp); re.skill = sk; re.tick = GetTickCount(); EnterCriticalSection(&L); g_rdyPeer = re; LeaveCriticalSection(&L); }
            }
            continue;
        }
        if (!strncmp(b, "V ", 2)) {      // the peer's version: "V 0.7.4"
            char pv[24]; memset(pv, 0, sizeof pv);
            if (sscanf(b + 2, "%23s", pv) == 1) {
                const char* mine = strchr(BRIDGE_VERSION, ' '); mine = mine ? mine + 1 : BRIDGE_VERSION;
                size_t ml = strcspn(mine, " ");
                if (strlen(pv) != ml || strncmp(pv, mine, ml)) {
                    static char lastBad[24];
                    if (strcmp(lastBad, pv)) { strncpy(lastBad, pv, sizeof lastBad - 1); LOGF("VERSION MISMATCH: the partner runs %s, this PC runs %.*s - install the same release on both PCs", pv, (int)ml, mine); }
                    g_verBadMs = (LONG)GetTickCount() | 1;
                } else g_verBadMs = 0;
            }
            continue;
        }
        if (!strncmp(b, "T ", 2)) {      // the peer's tank: "T ox oy oz ax ay az tx ty tz fire" (position, hull angles, turret angles, shot counter)
            TankSt ts; memset(&ts, 0, sizeof ts); int ok = 1;
            if (sscanf(b + 2, "%f %f %f %f %f %f %f %f %f %d", &ts.o[0], &ts.o[1], &ts.o[2], &ts.a[0], &ts.a[1], &ts.a[2], &ts.t[0], &ts.t[1], &ts.t[2], &ts.fire) != 10) ok = 0;
            for (int i = 0; ok && i < 3; i++) if (!(fabsf(ts.o[i]) < 1e6f && fabsf(ts.a[i]) < 1e6f && fabsf(ts.t[i]) < 1e6f)) ok = 0;
            if (ok) { ts.tick = GetTickCount(); EnterCriticalSection(&L); g_tankIn = ts; LeaveCriticalSection(&L); }
            continue;
        }
        if (!strncmp(b, "G ", 2)) {      // a grenade the peer threw: "G <weapon> ox oy oz vx vy vz"
            GrenEv ev; memset(&ev, 0, sizeof ev); char wn[40];
            if (sscanf(b + 2, "%39s %f %f %f %f %f %f", wn, &ev.o[0], &ev.o[1], &ev.o[2], &ev.v[0], &ev.v[1], &ev.v[2]) == 7) {
                int ok = 1; for (const char* q = wn; *q; q++) if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_' || *q == '-')) ok = 0;
                for (int i = 0; i < 3; i++) if (!(fabsf(ev.o[i]) < 1e5f && fabsf(ev.v[i]) < 1e5f)) ok = 0;
                static char lastG[160]; static DWORD lastGt = 0;      /* every grenade packet is sent twice (loss): the copy must not start a second grenade */
                if (ok && lastGt && GetTickCount() - lastGt < 400 && !strncmp(lastG, b, sizeof lastG - 1)) ok = 0;
                if (ok) { strncpy(lastG, b, sizeof lastG - 1); lastG[sizeof lastG - 1] = 0; lastGt = GetTickCount(); }
                if (ok) {
                    strcpy(ev.name, wn);
                    EnterCriticalSection(&L);
                    if (g_gHead - g_gTail < 8) { g_gIn[g_gHead & 7] = ev; g_gHead++; LOGF("grenade received: %s offset %.0f %.0f %.0f velocity %.0f %.0f %.0f", wn, ev.o[0], ev.o[1], ev.o[2], ev.v[0], ev.v[1], ev.v[2]); }
                    LeaveCriticalSection(&L);
                }
            }
            continue;
        }
        if (!strncmp(b, "Q", 1) && (b[1] == 0 || b[1] == ' ') && g_mode == 1) {   // the guest took the host's checkpoint (F7): send the keys sent since it again
            if (g_hostFN > 0) { g_replayNext = GetTickCount(); InterlockedExchange(&g_replayIdx, 0); LOGF("replay: the guest asked, re-sending %ld flag keys", (long)g_hostFN); }
            else LOGF("replay: the guest asked, nothing to re-send");
            continue;
        }
        if (!strncmp(b, "F ", 2)) {      // a mission flag the peer's script set: "F <name>"
            char nm[40]; int n2 = 0;
            for (const char* q = b + 2; *q && n2 < 38; q++) {
                if ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_' || *q == ' ') nm[n2++] = *q; else break;
            }
            nm[n2] = 0;
            if (n2 > 0) {
                EnterCriticalSection(&L);
                int dup = 0;
                for (LONG i = g_flagTail; i < g_flagHead; i++) if (!strcmp(g_flagQ[i & 15], nm)) dup = 1;
                if (!dup && g_flagHead - g_flagTail < 16) { strcpy(g_flagQ[g_flagHead & 15], nm); g_flagHead++; LOGF("flag received: %s", nm); }
                LeaveCriticalSection(&L);
            }
            continue;
        }
        if (!strncmp(b, "M ", 2)) {      // the host's current mission (guest side): "M <name>"
            char nm[40]; int n2 = 0;
            for (const char* q = b + 2; *q && n2 < 38; q++) {
                if ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') || *q == '_') nm[n2++] = *q; else break;
            }
            nm[n2] = 0;
            { const char* sp = b + 2 + n2; while (*sp == ' ') sp++; if (*sp >= '0' && *sp <= '3' && g_mode == 2) g_hostSkill = *sp - '0'; }
            if (n2 > 0 && g_mode == 2) {
                EnterCriticalSection(&L); strcpy(g_hostMap, nm); LeaveCriticalSection(&L);
                g_hostMapMs = (LONG)GetTickCount(); g_hostMapFresh = 1;
            }
            continue;
        }
        if (!strncmp(b, "H ", 2)) {      // hello from a guest that has clicked JOIN but is not in a mission yet (host side only)
            if (g_mode == 1) {
                unsigned long src = from.sin_addr.s_addr;
                unsigned long long tok = SecPktToken(b);
                int wasKnown = g_peerKnown;
                if (!wasKnown || peerStale) {
                    if (!wasKnown || src != g_peerAddr || tok != g_peerTok) {
                        EnterCriticalSection(&L);
                        g_peerAddr = src; g_peerKnown = 1; g_peerTok = tok; g_lastSeq = -1;
                        LeaveCriticalSection(&L);
                        LOGF("peer learned: %s (hello%s%s)", inet_ntoa(from.sin_addr),
                             peerStale && wasKnown ? ", previous peer silent" : ", before any pose packet",
                             tok ? "" : ", no token (old version)");
                    }
                }
                g_helloMs = (LONG)GetTickCount();
            }
            continue;
        }
        if (!strncmp(b, "E ", 2)) {      // echo of one of our packets: "E <seq> <our us timestamp>"
            long eseq = 0; unsigned long eus = 0;
            if (sscanf(b + 2, "%ld %lu", &eseq, &eus) == 2) {
                double rtt = (double)(unsigned long)(NowUs() - eus) / 1000.0;   // ms, same clock as the sender's
                EnterCriticalSection(&L);
                if (rtt < g_rttMin) g_rttMin = rtt;
                if (rtt > g_rttMax) g_rttMax = rtt;
                g_rttSum += rtt; g_rttN++;
                LeaveCriticalSection(&L);
                InterlockedIncrement(&g_echo);
                char note[32]; _snprintf(note, sizeof note - 1, "rtt_ms=%.2f", rtt); note[sizeof note - 1] = 0;
                CSV("echo", eseq, 0, 0, 0, 0, note);
            }
            continue;
        }
        // a pose packet: "x y z yaw [seq us]"
        float px_, py_, pz_, pyw_ = 0; long seq = -1; unsigned long sus = 0; int stn_ = 0; long evt_ = 0; int wid_ = 0; int par_ = 0; int hp_ = 100;
        int nf = sscanf(b, "%f %f %f %f %ld %lu %d %ld %d %d %d", &px_, &py_, &pz_, &pyw_, &seq, &sus, &stn_, &evt_, &wid_, &par_, &hp_);
        double now = NowMs();
        // host mode: learn the guest from the first well-formed pose packet; follow a new sender only when the
        // old one has been silent for 5 s (a guest that reconnected from another address)
        if (g_peerAuto && nf >= 6) {
            unsigned long src = from.sin_addr.s_addr;
            unsigned long long tok = SecPktToken(b);
            int wasKnown = g_peerKnown;
            if (!wasKnown) {
                EnterCriticalSection(&L);
                g_peerAddr = src; g_peerKnown = 1; g_peerTok = tok; g_lastSeq = -1;
                memset(g_kSeen, 0, sizeof g_kSeen); g_kSeenN = 0;
                memset(g_wSeen, 0, sizeof g_wSeen); g_wSeenN = 0;
                memset(g_hitSeen, 0, sizeof g_hitSeen); g_hitSeenN = 0;
                LeaveCriticalSection(&L);
                LOGF("peer learned: %s (first pose packet)", inet_ntoa(from.sin_addr));
            } else if (src == g_peerAddr && tok != g_peerTok) {
                /* same PC, new process: the old session token is gone, the silence rule allows it */
                EnterCriticalSection(&L);
                g_peerTok = tok; g_lastSeq = -1;
                memset(g_kSeen, 0, sizeof g_kSeen); g_kSeenN = 0;
                memset(g_wSeen, 0, sizeof g_wSeen); g_wSeenN = 0;
                memset(g_hitSeen, 0, sizeof g_hitSeen); g_hitSeenN = 0;
                LeaveCriticalSection(&L);
                LOGF("peer token renewed for %s (new process, previous peer was silent for %.1f s)", inet_ntoa(from.sin_addr), peerSilent / 1000.0);
            } else if (src != g_peerAddr && peerStale) {
                EnterCriticalSection(&L);
                g_peerAddr = src; g_peerTok = tok; g_lastSeq = -1;
                memset(g_kSeen, 0, sizeof g_kSeen); g_kSeenN = 0;
                memset(g_wSeen, 0, sizeof g_wSeen); g_wSeenN = 0;
                memset(g_hitSeen, 0, sizeof g_hitSeen); g_hitSeenN = 0;
                LeaveCriticalSection(&L);
                LOGF("peer switched to %s (the previous one was silent for %.1f s)", inet_ntoa(from.sin_addr), peerSilent / 1000.0);
            }
        }
        // a guest that is being answered by its host remembers it: the fallback of the next "auto" when no beacon is heard
        static int savedHost = 0;
        if (!savedHost && nf >= 6 && g_mode == 2 && g_peerKnown && g_peerIp[0] != '(') {
            savedHost = 1;
            if (strcmp(g_lastHost, g_peerIp)) { WriteLastHost(g_peerIp); LOGF("remembered the host %s for the next 'auto' (coop_lasthost.txt)", g_peerIp); }
        }
        if (nf >= 6) {                   // from the other bridge: echo at once (it measures RTT), track loss and gaps
            char e[64];
            int el = _snprintf(e, sizeof e - 1, "E %ld %lu", seq, sus);
            // the packet came from the sender's TX socket (a random port nobody reads); the echo must go to
            // the sender's LISTENING port, which is the peer port from our own coop_peer.txt
            struct sockaddr_in to = from;
            if (g_hasPeer) to.sin_port = htons((u_short)g_peerPort);
            SendPeer(s, e, el, &to);
            EnterCriticalSection(&L);
            if (g_lastSeq >= 0) {
                if (seq > g_lastSeq + 1) g_lost += (LONG)(seq - g_lastSeq - 1);
                else if (seq <= g_lastSeq && g_lastSeq - seq < 1000) g_reord++;   // late or duplicate
            }
            if (seq > g_lastSeq || g_lastSeq - seq >= 1000) g_lastSeq = seq;      // a far smaller seq = the peer restarted
            if (g_lastRxMs > 0 && now - g_lastRxMs > g_maxGapMs) g_maxGapMs = now - g_lastRxMs;
            g_lastRxMs = now;
            LeaveCriticalSection(&L);
        } else {
            EnterCriticalSection(&L);
            g_lastRxMs = now;
            LeaveCriticalSection(&L);
        }
        if (nf >= 3) { InterlockedIncrement(&g_rxn); CSV("rx", seq, px_, py_, pz_, pyw_, ""); }
        if (!g_mute && nf >= 3 && fabsf(px_) < 1e6f && fabsf(py_) < 1e6f && fabsf(pz_) < 1e6f && fabsf(pyw_) < 1e6f) {   /* script channel */
            g_peer[0] = px_; g_peer[1] = py_; g_peer[2] = pz_; g_peer[3] = nf >= 4 ? pyw_ : 0.0f;
            g_peerStance = (nf >= 7 && stn_ >= 0 && stn_ <= 15) ? stn_ : 0;
            if (nf >= 8) g_peerEvt = (LONG)evt_;
            if (nf >= 8 && (evt_ % 8) != 5) g_deathEvt = 0;   /* another event: the next death counts again (the counter restarts after a reload from a save) */
            if (nf >= 8 && (evt_ % 8) == 5 && (LONG)evt_ != g_deathEvt) { g_deathEvt = (LONG)evt_; g_deathPending = 1; LOGF("follow: the peer died (event %d)", (int)evt_); }
            g_peerWeapon = (nf >= 9 && wid_ >= 0 && wid_ <= 99) ? wid_ : 0;
            g_peerParent = (nf >= 10 && par_ >= 0 && par_ < 2048) ? par_ : 0;
            g_peerHealth = (nf >= 11 && hp_ >= 0 && hp_ <= 999) ? hp_ : 100;
            InterlockedIncrement(&g_peerSeq);
        }
        EnterCriticalSection(&L);
        strncpy(g_pose, b, sizeof g_pose - 1);
        LeaveCriticalSection(&L);
        LONG n = InterlockedIncrement(&g_pkts);
        if (n <= 3 || n % 100 == 0) LOGF("pkt %ld: %s", n, b);
    }
    closesocket(s);                          // (a stop already closed it; closing again only returns an error)
    return 0;
}

