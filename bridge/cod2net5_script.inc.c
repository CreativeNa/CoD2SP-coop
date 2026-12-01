// ================================================================================================================
// Script built-ins: GSC functions implemented here. The engine's own helpers are called by address (docs/ENGINE.md, section
// "Script and dvar entry points", all derived from our SP image). Rules from that analysis: a handler reads ALL its parameters
// BEFORE the first Add* (every Add* pops and releases the remaining inputs); results are pushed with Add*; the handler is cdecl
// void f(void). The proxy has already patched the engine's lookups (CoopApi.hooksInstalled) and owns the stubs the engine caches.
// ================================================================================================================
#define E_PARAMCOUNT  0x00A0189Cu     /* number of parameters of the current built-in call (global, no accessor) */
#define E_GETINT      0x0046E4A0u     /* usercall: EAX = param index -> int in EAX (script error if missing or not an int) */
#define E_ADDINT      0x0046EEC0u     /* cdecl (int) */
#define E_ADDSTRING   0x0046F0C0u     /* usercall: ESI = const char* (copied into the script string table) */

static int E_GetInt(int n) {
    int r;
    __asm {
        push ebx
        push esi
        push edi
        mov eax, n
        mov ecx, E_GETINT
        call ecx
        mov r, eax
        pop edi
        pop esi
        pop ebx
    }
    return r;
}
static void E_AddInt(int v) { ((void (__cdecl*)(int))(ULONG_PTR)E_ADDINT)(v); }
static void E_AddString(const char* s) {
    __asm {
        push ebx
        push esi
        push edi
        mov esi, s
        mov eax, E_ADDSTRING
        call eax
        pop edi
        pop esi
        pop ebx
    }
}

#define E_GETFLOAT    0x0046E6D0u     /* usercall: EAX = param index, result in ST0 */
#define E_GETVECTOR   0x0046EA90u     /* usercall: EAX = param index, ECX = float[3]* destination */
#define E_ADDFLOAT    0x0046EF10u     /* cdecl (float) */
#define E_ADDVECTOR   0x0046F200u     /* usercall: ESI = const float[3]* */
static float E_GetFloat(int n) {
    float r;
    __asm {
        push ebx
        push esi
        push edi
        mov eax, n
        mov ecx, E_GETFLOAT
        call ecx
        fstp dword ptr [r]
        pop edi
        pop esi
        pop ebx
    }
    return r;
}
static void E_GetVector(int n, float* dst) {
    __asm {
        push ebx
        push esi
        push edi
        mov eax, n
        mov ecx, dst
        mov edx, E_GETVECTOR
        call edx
        pop edi
        pop esi
        pop ebx
    }
}
static void E_AddFloat(float f) { ((void (__cdecl*)(float))(ULONG_PTR)E_ADDFLOAT)(f); }
static void E_AddVector(const float* v) {
    __asm {
        push ebx
        push esi
        push edi
        mov esi, v
        mov eax, E_ADDVECTOR
        call eax
        pop edi
        pop esi
        pop ebx
    }
}

static const CoopApi* g_capi = NULL;
static int g_regFail = 0;
/* Every built-in goes through this: a failed registration used to be visible only in the "ok/FAILED" line, and a script
   calling an unregistered function then dies at COMPILE time - the level never starts and the game says only
   "script compile error". Counting the failures makes that one loud line. */
static int REG(const char* name, void* fn) {
    int ok = g_capi ? g_capi->RegisterFunction(name, fn) : 0;
    if (!ok) { g_regFail++; LOGF("built-in %s did NOT register (the engine table holds 64)", name); }
    return ok;
}

static void __cdecl H_coop_publish(void) {              /* coop_publish_state(origin, yaw): the local state the bridge sends to the peer */
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 2) return;
    float o[3], yaw; int stance = 0;
    E_GetVector(0, o);                                  /* all parameters are read before anything is pushed */
    yaw = E_GetFloat(1);
    int evt = 0;
    if (count >= 3) stance = E_GetInt(2);
    int wid = 0;
    if (count >= 4) evt = E_GetInt(3);
    int par = 0;
    if (count >= 5) wid = E_GetInt(4);
    if (count >= 6) par = E_GetInt(5);
    int hp = 100;
    if (count >= 7) hp = E_GetInt(6);
    g_pubHealth = (hp >= 0 && hp <= 999) ? hp : 100;
    g_pubParent = (par >= 0 && par < 2048) ? par : 0;
    if (!(fabsf(o[0]) < 1e6f && fabsf(o[1]) < 1e6f && fabsf(o[2]) < 1e6f && fabsf(yaw) < 1e6f)) return;
    g_pub[0] = o[0]; g_pub[1] = o[1]; g_pub[2] = o[2]; g_pub[3] = yaw;
    { LONG ns = (stance >= 0 && stance <= 15) ? stance : 0; if (ns != g_pubStance) LOGF("script: stance %d -> %d", (int)g_pubStance, (int)ns); g_pubStance = ns; }
    if (wid != g_pubWeapon) { LOGF("script: weapon id %d -> %d", (int)g_pubWeapon, wid); g_pubWeapon = (wid >= 0 && wid <= 99) ? wid : 0; }
    if (evt != g_pubEvt) {
        LOGF("script: event %d (counter %d, type %d)", evt, evt / 8, evt % 8); g_pubEvt = evt;
        if ((evt % 8) == 5 && g_curLoadName[0] && g_peerKnown && !SoloMirror()) {      /* own death: the newest known checkpoint is loaded by name while the death screen is on */
            _snprintf(g_deathLoadCmd, sizeof g_deathLoadCmd, "loadgame autosave/%s\n", g_curLoadName); g_deathLoadCmd[sizeof g_deathLoadCmd - 1] = 0;
            CurMapName(g_deathLoadMap, sizeof g_deathLoadMap);
            g_deathLoadAt = GetTickCount() + 3500; if (!g_deathLoadAt) g_deathLoadAt = 1;
            LOGF("own death: the newest known checkpoint '%s' is loaded by name in 3.5 s", g_curLoadName);
        }
    }
    g_pubMs = (LONG)GetTickCount();
    InterlockedIncrement(&g_pubSeq);
    static int n = 0;
    if (n < 3 || n % 200 == 0) LOGF("script: coop_publish_state #%d (%.1f %.1f %.1f yaw %.1f)", n, o[0], o[1], o[2], yaw);
    n++;
}
/* solo test (JOIN 127.0.0.1: the peer is this very game): the puppet would stand inside the player, so it is shown 150 units in front of
   the player, facing him. Only in that mode. */
static int SoloMirror(void) { return g_mode == 2 && !strncmp(g_peerIp, "127.", 4); }
static void __cdecl H_coop_peer_state(void) {           /* vector coop_peer_state(): last origin received from the peer */
    float v[3] = { g_peer[0], g_peer[1], g_peer[2] };
    if (SoloMirror()) {
        /* in a vehicle (stance 4) the test puppet sits 45 units to the right of the player on the same deck, otherwise 150 units in front of him */
        int veh = ((g_peerStance & 7) == 4);
        if (veh) {                       /* in a vehicle: 45 units to the right of the view direction (the link is made once, later turns do not matter) */
            double r = ((double)g_peer[3] - 90.0) * 3.14159265358979 / 180.0;
            v[0] += (float)(cos(r) * 45.0); v[1] += (float)(sin(r) * 45.0);
        } else {                         /* on foot: a FIXED place in the world (150 units east of the player), so it does not swing round with his camera */
            v[0] += 150.0f;
        }
    }
    E_AddVector(v);
}
static void __cdecl H_coop_peer_yaw(void) { float y = g_peer[3]; if (SoloMirror() && (g_peerStance & 7) != 4) y = 180.0f; E_AddFloat(y); }   /* solo test on foot: the puppet faces west, toward the player */       /* float coop_peer_yaw() */
static void __cdecl H_coop_peer_stance(void) {
    static LONG lastRet = -1;
    LONG v = g_peerStance;
    if (v != lastRet) { LOGF("script: coop_peer_stance() returns %d (was %d)", (int)v, (int)lastRet); lastRet = v; }
    E_AddInt((int)v);
}   /* int coop_peer_stance(): 0 stand 1 crouch 2 prone 3 airborne */
static void __cdecl H_coop_peer_weapon(void) { E_AddInt((int)g_peerWeapon); }   /* int coop_peer_weapon(): id of the peer's weapon (0 = unknown) */
#define E_GETSTRING   0x0046E760u     /* usercall: EAX = param index -> a string handle in EAX; the characters are at *(char**)0x8AED00 + handle * 8 + 4 */
static int E_GetStringCopy(int n, char* out, size_t cap) {
    int h;
    __asm {
        push ebx
        push esi
        push edi
        mov eax, n
        mov ecx, E_GETSTRING
        call ecx
        mov h, eax
        pop edi
        pop esi
        pop ebx
    }
    char* base = *(char**)(ULONG_PTR)0x008AED00u;
    if (!base || h <= 0 || h > 0xFFFF) { out[0] = 0; return 0; }
    strncpy(out, base + (size_t)h * 8 + 4, cap - 1); out[cap - 1] = 0;
    return 1;
}
static void __cdecl H_coop_send_grenade(void) {         /* coop_send_grenade(weaponName, offset, velocity): the local player threw a grenade */
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 3) return;
    char nm[48]; float o[3], v[3];
    if (!E_GetStringCopy(0, nm, sizeof nm)) return;
    E_GetVector(1, o); E_GetVector(2, v);
    for (char* q = nm; *q; q++) if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_' || *q == '-')) { *q = 0; break; }
    if (!nm[0] || strlen(nm) > 38) return;
    char pkt[160]; int len = _snprintf(pkt, sizeof pkt - 1, "G %s %.1f %.1f %.1f %.1f %.1f %.1f", nm, o[0], o[1], o[2], v[0], v[1], v[2]);
    if (len > 0 && g_peerKnown && g_udpSock != INVALID_SOCKET) {
        struct sockaddr_in to; memset(&to, 0, sizeof to);
        to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
        SendPeer(g_udpSock, pkt, len, &to);
        SendPeer(g_udpSock, pkt, len, &to);
        LOGF("grenade sent: %s velocity %.0f %.0f %.0f", nm, v[0], v[1], v[2]);
    }
}
static void __cdecl H_coop_send_tank(void) {            /* coop_send_tank(origin, hullAngles, turretAngles, shotCounter): the local player's tank, ~20 times a second */
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 4) return;
    float o[3], a[3], t[3];
    E_GetVector(0, o); E_GetVector(1, a); E_GetVector(2, t);
    int fire = E_GetInt(3);
    char pkt[200]; int len = _snprintf(pkt, sizeof pkt - 1, "T %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %d", o[0], o[1], o[2], a[0], a[1], a[2], t[0], t[1], t[2], fire);
    if (len > 0 && g_peerKnown && g_udpSock != INVALID_SOCKET) {
        struct sockaddr_in to; memset(&to, 0, sizeof to);
        to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
        SendPeer(g_udpSock, pkt, len, &to);
    }
}
static TankSt TankGet(void) { TankSt s; EnterCriticalSection(&L); s = g_tankIn; LeaveCriticalSection(&L); return s; }
static void __cdecl H_coop_tank_pos(void)    { TankSt s = TankGet(); E_AddVector(s.o); }       /* vector coop_tank_pos(): the peer's tank position */
static void __cdecl H_coop_tank_ang(void)    { TankSt s = TankGet(); E_AddVector(s.a); }       /* vector coop_tank_ang(): hull angles */
static void __cdecl H_coop_tank_turret(void) { TankSt s = TankGet(); E_AddVector(s.t); }       /* vector coop_tank_turret(): turret angles (world) */
static void __cdecl H_coop_tank_fire(void)   { TankSt s = TankGet(); E_AddInt(s.fire); }       /* int coop_tank_fire(): the peer's shot counter */
static void __cdecl H_coop_tank_age(void)    { TankSt s = TankGet(); E_AddInt(s.tick ? (int)(GetTickCount() - s.tick) : 999999); }   /* int coop_tank_age(): ms since the last report (999999 = never) */
static void AnimResetBinds(void);
static void __cdecl H_coop_barrier_begin(void) {        /* coop_barrier_begin(map, skill, delaySeconds): hold the game (console command "pause") until the partner is ready in the same mission, 20 s at most */
    InterlockedExchange(&g_hostFN, 0); InterlockedExchange(&g_replayIdx, -1);   /* a new mission: nothing to replay from the old one */
    EnterCriticalSection(&L);
    AnimResetBinds();
    LeaveCriticalSection(&L);
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    char mp[48];
    if (count < 3 || !E_GetStringCopy(0, mp, sizeof mp)) return;
    for (char* q = mp; *q; q++) if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_' || *q == '-')) { *q = 0; break; }
    int sk = E_GetInt(1); float delay = E_GetFloat(2);
    if (!(delay >= 0.0f && delay < 120.0f)) delay = 0.0f;
    LONG now = (LONG)GetTickCount();
    strcpy(g_bMap, mp); g_bSkill = sk; g_bBegin = now; g_bReadyAt = now + (LONG)(delay * 1000.0f); g_bDeadline = now + 20000 + (LONG)(delay * 1000.0f);
    g_rdySet = 0; g_bHold = 1;
    int p = 0; DvarInt("cl_paused", &p);
    g_bPaused = SetPaused(1) ? 1 : 0;      /* while a level loads the engine keeps cl_paused at 1 itself and clears it when the level goes live: hold it either way */
    LOGF("barrier: begin in '%s' (difficulty %d), this PC reports ready in %.1f s, game %s", mp, sk, delay, g_bPaused ? (p ? "held (the engine had it paused already)" : "paused") : "NOT paused (write failed)");
}
static void __cdecl H_coop_barrier_active(void) { E_AddInt(g_bHold ? 1 : 0); }    /* int coop_barrier_active(): 1 while the game is held for the partner */
static void __cdecl H_coop_apply_host_skill(void) {     /* coop_apply_host_skill(): on the guest, write the host's difficulty into g_gameskill (read only for the console, reset by the engine at the level start);
                                                           called from main() of the mission, BEFORE the level's own script reads it (maps\_gameskill: level.gameSkill = getcvarint("g_gameskill")) */
    LONG hs = g_hostSkill;
    if (g_mode != 2 || hs < 0 || hs > 3 || SoloMirror()) return;
    DWORD d = FastDvar("g_gameskill"); DWORD v = 0;
    if (!d || !SC(&v, (void*)(ULONG_PTR)(d + 8), 4)) { LOGF("difficulty: dvar g_gameskill not readable"); return; }
    if (v > 3) { LOGF("difficulty: g_gameskill holds %lu, not a difficulty: not touched", (unsigned long)v); return; }
    if ((LONG)v == hs) { LOGF("difficulty: %ld here and on the host, nothing to do", (long)hs); return; }
    int ok = 1;
    __try { *(volatile DWORD*)(ULONG_PTR)(d + 8) = (DWORD)hs; } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    LOGF("difficulty: %lu here, %ld on the host: written into g_gameskill before the level's script reads it: %s", (unsigned long)v, (long)hs, ok ? "ok" : "FAILED");
}
static void __cdecl H_coop_link_active(void) {          /* int coop_link_active(): 1 while a partner is linked (host: packets or its hello within seconds; guest: packets, or before the first mission) */
    double now = NowMs(); EnterCriticalSection(&L); double lr = g_lastPeerMs; LeaveCriticalSection(&L);
    int fresh = lr > 0 && (now - lr) < 5000.0;
    int hello = g_helloMs && (LONG)(GetTickCount() - (DWORD)g_helloMs) < 10000;
    int on = (g_mode == 1 && (fresh || hello)) ||
             (g_mode == 2 && g_peerKnown && (fresh || g_txn == 0));   /* g_txn == 0: guest is still in the menu, before its first publish */
    E_AddInt(on ? 1 : 0);
}
static void __cdecl H_coop_pop_grenade(void) {          /* string coop_pop_grenade(): weapon name of the oldest received grenade (its offset and velocity are then read with the two functions below), or "" */
    char nm[40] = "";
    EnterCriticalSection(&L);
    if (g_gTail < g_gHead) { g_gLast = g_gIn[g_gTail & 7]; g_gTail++; strcpy(nm, g_gLast.name); }
    LeaveCriticalSection(&L);
    E_AddString(nm);
}
static void __cdecl H_coop_grenade_org(void) { E_AddVector(g_gLast.o); }    /* vector coop_grenade_org(): start offset of the last popped grenade */
static void __cdecl H_coop_grenade_vel(void) { E_AddVector(g_gLast.v); }    /* vector coop_grenade_vel(): its velocity */
static void __cdecl H_coop_send_flag(void) {            /* coop_send_flag(name): tell the peer that this mission flag was set here */
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 1) return;
    char nm[48]; if (!E_GetStringCopy(0, nm, sizeof nm)) return;
    for (char* q = nm; *q; q++) if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_' || *q == ' ')) { *q = 0; break; }
    if (!nm[0] || strlen(nm) > 38) return;
    char pkt[64]; int len = _snprintf(pkt, sizeof pkt - 1, "F %s", nm);
    if (g_mode == 1 && g_hostFN < HF_MAX) {                   /* the host remembers it (until its next checkpoint) */
        int have = 0; for (LONG i = 0; i < g_hostFN; i++) if (!strcmp(g_hostFlags[i], nm)) { have = 1; break; }
        if (!have) { strcpy(g_hostFlags[g_hostFN], nm); g_hostFN++; }
    }
    if (len > 0 && g_peerKnown && g_udpSock != INVALID_SOCKET) {
        struct sockaddr_in to; memset(&to, 0, sizeof to);
        to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
        SendPeer(g_udpSock, pkt, len, &to);
        SendPeer(g_udpSock, pkt, len, &to);
        LOGF("flag sent: %s", nm);
    } else LOGF("flag %s NOT sent (no peer yet)", nm);
}
static void __cdecl H_coop_flag_applied(void) {         /* coop_flag_applied(name): the map script set a flag the peer reported (a log line, so the application is visible in the log) */
    char nm[48]; if (*(volatile int*)(ULONG_PTR)E_PARAMCOUNT >= 1 && E_GetStringCopy(0, nm, sizeof nm)) { nm[39] = 0; LOGF("flag applied: %s", nm); }
}
static void __cdecl H_coop_log(void) {                  /* coop_log(text): a line "script: <text>" in coop5.log (diagnostics that must NOT appear on the player's screen) */
    char m[200]; if (*(volatile int*)(ULONG_PTR)E_PARAMCOUNT >= 1 && E_GetStringCopy(0, m, sizeof m)) {
        m[sizeof m - 1] = 0; for (char* q = m; *q; q++) if ((unsigned char)*q < 32) *q = ' ';
        LOGF("script: %s", m);
    }
}
static void __cdecl H_coop_wlog(void) {                 /* coop_wlog(row): one row of the world dump the script makes for the divergence measurement -> coop_world.csv */
    char m[300];
    if (!WLOGF) return;
    if (*(volatile int*)(ULONG_PTR)E_PARAMCOUNT < 1 || !E_GetStringCopy(0, m, sizeof m)) return;
    m[sizeof m - 1] = 0;
    for (char* q = m; *q; q++) if ((unsigned char)*q < 32) *q = ' ';
    char ts[16]; WallStr(ts, sizeof ts);
    const char* role = SoloMirror() ? "solo" : (g_mode == 2 ? "guest" : "host");
    EnterCriticalSection(&L);
    fprintf(WLOGF, "%s,%.0f,%s,%s\n", ts, NowMs(), role, m);
    fflush(WLOGF);
    LeaveCriticalSection(&L);
}
static void __cdecl H_coop_pop_flag(void) {             /* string coop_pop_flag(): the oldest received flag name, or "" */
    char nm[40] = "";
    EnterCriticalSection(&L);
    if (g_flagTail < g_flagHead) { strcpy(nm, g_flagQ[g_flagTail & 15]); g_flagTail++; }
    LeaveCriticalSection(&L);
    E_AddString(nm);
}
static void __cdecl H_coop_send_kill(void) {            /* coop_send_kill(origin): tell the peer an enemy died here */
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 1) return;
    float o[3];
    E_GetVector(0, o);
    LONG id = InterlockedIncrement(&g_kSeq);
    char pkt[96];
    int len = _snprintf(pkt, sizeof pkt - 1, "K %.1f %.1f %.1f %ld", o[0], o[1], o[2], (long)id);
    if (len > 0 && g_peerKnown && g_udpSock != INVALID_SOCKET) {
        struct sockaddr_in to; memset(&to, 0, sizeof to);
        to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
        SendPeer(g_udpSock, pkt, len, &to);
        SendPeer(g_udpSock, pkt, len, &to);
        LOGF("kill event sent #%ld at %.0f %.0f %.0f", (long)id, o[0], o[1], o[2]);
    } else LOGF("kill event #%ld NOT sent (no peer yet)", (long)id);
}
static void __cdecl H_coop_send_kill_key(void) {        /* coop_send_kill_key(origin, key): like coop_send_kill, plus the key of the killed character (test switch coop_keykill) */
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 2) return;
    float o[3]; char key[40] = "";
    E_GetVector(0, o);
    if (!E_GetStringCopy(1, key, sizeof key)) key[0] = 0;
    { char* q; for (q = key; *q; q++) if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_')) { *q = 0; break; } }
    if (strlen(key) > 30) key[30] = 0;
    LONG id = InterlockedIncrement(&g_kSeq);
    char pkt[112];
    int len = key[0] ? _snprintf(pkt, sizeof pkt - 1, "K %.1f %.1f %.1f %ld %s", o[0], o[1], o[2], (long)id, key) : _snprintf(pkt, sizeof pkt - 1, "K %.1f %.1f %.1f %ld", o[0], o[1], o[2], (long)id);
    if (len > 0 && g_peerKnown && g_udpSock != INVALID_SOCKET) {
        struct sockaddr_in to; memset(&to, 0, sizeof to);
        to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
        SendPeer(g_udpSock, pkt, len, &to);
        SendPeer(g_udpSock, pkt, len, &to);
        LOGF("kill event sent #%ld at %.0f %.0f %.0f key %s", (long)id, o[0], o[1], o[2], key[0] ? key : "-");
    } else LOGF("kill event #%ld NOT sent (no peer yet)", (long)id);
}
static void __cdecl H_coop_kill_count(void) {
    EnterCriticalSection(&L);
    int cnt = (int)(g_kInHead - g_kInTail);
    LeaveCriticalSection(&L);
    E_AddInt(cnt);
}       /* int coop_kill_count(): received kills waiting */
static void __cdecl H_coop_pop_kill(void) {                                                    /* vector coop_pop_kill(): the oldest one */
    float v[3] = { 0, 0, 0 };
    EnterCriticalSection(&L);
    LONG t = g_kInTail;
    g_lastKillKey[0] = 0;
    if (g_kInHead - t > 0) { KillEv* e = &g_kIn[t & 15]; v[0] = e->p[0]; v[1] = e->p[1]; v[2] = e->p[2]; strcpy(g_lastKillKey, e->key); g_kInTail = t + 1; }
    LeaveCriticalSection(&L);
    E_AddVector(v);
}
static void __cdecl H_coop_kill_key(void) { E_AddString(g_lastKillKey); }                      /* string coop_kill_key(): the key of the kill event popped last, or "" */
static void __cdecl H_coop_send_world(void) {           /* coop_send_world(worldId): the actor with this name died here (host: authoritative, guest: a claim) */

    if (VerMismatch()) { static LONG vs; if ((InterlockedIncrement(&vs) % 100) == 1) LOGF("sync paused: the partner runs another version (%ld sends dropped)", (long)vs); return; }
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 1) return;
    char wid[44] = "";
    if (!E_GetStringCopy(0, wid, sizeof wid)) return;
    wid[sizeof wid - 1] = 0;
    if (!SecWorldId(wid)) { LOGF("world death NOT sent: '%s' is not a world id", wid); return; }
    g_wdSeen = 1;                                        /* arms the stack sampler: this is combat */
    if (SoloMirror()) { LOGF("world death (solo test, not sent): %s", wid); return; }
    LONG seq = InterlockedIncrement(&g_wSeq);
    char pkt[80];
    int len = _snprintf(pkt, sizeof pkt - 1, "WD %s %ld", wid, (long)seq);
    if (len > 0 && g_peerKnown && g_udpSock != INVALID_SOCKET) {
        struct sockaddr_in to; memset(&to, 0, sizeof to);
        to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
        for (int i = 0; i < 3; i++) SendPeer(g_udpSock, pkt, len, &to);   /* UDP may drop one; the receiver drops the copies by sequence number */
        LOGF("world death sent: %s (seq %ld, %s)", wid, (long)seq, g_mode == 2 ? "a kill claim for the host" : "authoritative (host)");
    } else LOGF("world death %s NOT sent (no peer yet)", wid);
}
static void __cdecl H_coop_world_pop(void) {            /* string coop_world_pop(): the oldest received world death, or "" when there is none */
    char wid[44] = "";
    EnterCriticalSection(&L);
    LONG t = g_wInTail;
    if (g_wInHead - t > 0) { strcpy(wid, g_wIn[t & 15].wid); g_wInTail = t + 1; }
    LeaveCriticalSection(&L);
    E_AddString(wid);
}
/* Stage 1, health: the host owns the health of an axis actor. The guest reports the damage its own copy took ("HD"), the host applies it to
   its copy and sends the resulting health back ("WH"); the guest never raises health from a packet, so its own damage is not rolled back. */
static void __cdecl H_coop_send_world_state(void) {     /* coop_send_world_state(worldId, health): host only */

    if (VerMismatch()) { static LONG vs; if ((InterlockedIncrement(&vs) % 100) == 1) LOGF("sync paused: the partner runs another version (%ld sends dropped)", (long)vs); return; }
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 2) return;
    char wid[44] = "";
    if (!E_GetStringCopy(0, wid, sizeof wid)) return;
    wid[sizeof wid - 1] = 0;
    int hp = E_GetInt(1);
    if (!SecWorldId(wid) || hp < 0 || hp > 1000) { LOGF("world health NOT sent: bad id '%s' or value %d", wid, hp); return; }
    if (SoloMirror() || g_mode != 1) return;             /* only the host is authoritative */
    LONG seq = InterlockedIncrement(&g_hpSeq);
    char pkt[80];
    int len = _snprintf(pkt, sizeof pkt - 1, "WH %s %d %ld", wid, hp, (long)seq);
    if (len > 0 && g_peerKnown && g_udpSock != INVALID_SOCKET) {
        struct sockaddr_in to; memset(&to, 0, sizeof to);
        to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
        SendPeer(g_udpSock, pkt, len, &to);
        SendPeer(g_udpSock, pkt, len, &to);
        static LONG n; if ((InterlockedIncrement(&n) % 25) == 1) LOGF("world health sent: %s %d (packet %ld)", wid, hp, (long)n);
    }
}
static void __cdecl H_coop_send_world_hit(void) {       /* coop_send_world_hit(worldId, damage): guest only, a damage claim for the host */

    if (VerMismatch()) { static LONG vs; if ((InterlockedIncrement(&vs) % 100) == 1) LOGF("sync paused: the partner runs another version (%ld sends dropped)", (long)vs); return; }
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 2) return;
    char wid[44] = "";
    if (!E_GetStringCopy(0, wid, sizeof wid)) return;
    wid[sizeof wid - 1] = 0;
    int dmg = E_GetInt(1);
    if (!SecWorldId(wid) || dmg <= 0 || dmg > 1000) return;
    if (SoloMirror() || g_mode != 2) return;             /* host: its own copy already took the damage */
    LONG seq = InterlockedIncrement(&g_hitSeq);
    char pkt[80];
    int len = _snprintf(pkt, sizeof pkt - 1, "HD %s %d %ld", wid, dmg, (long)seq);
    if (len > 0 && g_peerKnown && g_udpSock != INVALID_SOCKET) {
        struct sockaddr_in to; memset(&to, 0, sizeof to);
        to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
        for (int i = 0; i < 3; i++) SendPeer(g_udpSock, pkt, len, &to);   /* a lost claim is lost damage */
        static LONG n; if ((InterlockedIncrement(&n) % 25) == 1) LOGF("world damage claim sent: %s %d (claim %ld)", wid, dmg, (long)n);
    } else LOGF("world damage claim %s NOT sent (no peer yet)", wid);
}
static void __cdecl H_coop_world_state_pop(void) {      /* string coop_world_state_pop(): the oldest received health of an actor, or "" */
    char wid[44] = "";
    EnterCriticalSection(&L);
    LONG t = g_hpTail;
    g_lastHpVal = 0;
    if (g_hpHead - t > 0) { strcpy(wid, g_hpIn[t & 15].wid); g_lastHpVal = g_hpIn[t & 15].val; g_hpTail = t + 1; }
    LeaveCriticalSection(&L);
    E_AddString(wid);
}
static void __cdecl H_coop_world_state_hp(void) { E_AddInt(g_lastHpVal); }    /* int coop_world_state_hp(): the health of the entry popped last */
static void __cdecl H_coop_world_hit_pop(void) {        /* string coop_world_hit_pop(): "<world id> <damage>" of the oldest claim, or "" - one builtin instead of two (the table holds 64) */
    char out[64] = "";
    EnterCriticalSection(&L);
    LONG t = g_hitTail;
    g_lastHitVal = 0;
    if (g_hitHead - t > 0) {
        g_lastHitVal = g_hitIn[t & 15].val;
        _snprintf(out, sizeof out - 1, "%s %d", g_hitIn[t & 15].wid, (int)g_lastHitVal);
        g_hitTail = t + 1;
    }
    LeaveCriticalSection(&L);
    E_AddString(out);
}
static void __cdecl H_coop_send_player_hit(void) {       /* coop_send_player_hit(worldId, damage): host -> guest, an enemy hit the guest player */
    int n = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (n < 2) return;
    char wid[44] = "";
    if (!E_GetStringCopy(0, wid, sizeof wid)) return;
    int dmg = E_GetInt(1);
    if (!SecWorldId(wid) || dmg <= 0 || dmg > 300) return;
    if (!(SoloMirror() && SoloLoop()) && (g_mode != 1 || SoloMirror())) return;   /* the solo test may send to itself */
    if (!g_peerKnown || g_udpSock == INVALID_SOCKET) return;
    char pkt[80]; int len = _snprintf(pkt, sizeof pkt - 1, "PH %s %d", wid, dmg);
    if (len > 0) {
        struct sockaddr_in to; memset(&to, 0, sizeof to);
        to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
        SendPeer(g_udpSock, pkt, len, &to);
        static LONG nph; if ((InterlockedIncrement(&nph) % 100) == 1) LOGF("player hits sent: %s dmg=%d (packet %ld)", wid, dmg, (long)nph);
    }
}
static void __cdecl H_coop_player_hit_pop(void) {         /* string coop_player_hit_pop(): "<world id> <damage>" of the oldest event, or "" */
    char out[64] = "";
    EnterCriticalSection(&L);
    LONG t = g_phTail;
    g_lastPhDmg = 0;
    if (g_phHead - t > 0) {
        g_lastPhDmg = g_phIn[t & 15].val;
        _snprintf(out, sizeof out - 1, "%s %d", g_phIn[t & 15].wid, (int)g_lastPhDmg);
        g_phTail = t + 1;
    }
    LeaveCriticalSection(&L);
    E_AddString(out);
}
static void __cdecl H_coop_world_ask(void) {            /* coop_world_ask(): guest -> host, "send me a snapshot of the world" */
    if (SoloMirror() || g_mode != 2) return;
    if (!(g_peerKnown && g_udpSock != INVALID_SOCKET)) { LOGF("world snapshot request NOT sent (no peer yet)"); return; }
    struct sockaddr_in to; memset(&to, 0, sizeof to);
    to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
    for (int i = 0; i < 3; i++) SendPeer(g_udpSock, "WR", 2, &to);
    LOGF("world snapshot requested from the host");
}
static void __cdecl H_coop_world_resync(void) { E_AddInt((int)InterlockedExchange(&g_wSnapDue, 0)); }   /* int coop_world_resync(): 1 once when the guest asked for a snapshot */
static void __cdecl H_coop_send_world_pos(void) {       /* coop_send_world_pos(worldId, origin, yaw): host only, where that actor stands */

    if (VerMismatch()) { static LONG vs; if ((InterlockedIncrement(&vs) % 100) == 1) LOGF("sync paused: the partner runs another version (%ld sends dropped)", (long)vs); return; }
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 3) return;
    char wid[44] = "";
    if (!E_GetStringCopy(0, wid, sizeof wid)) return;
    wid[sizeof wid - 1] = 0;
    float o[3];
    E_GetVector(1, o);
    int yaw = E_GetInt(2);
    if (!SecWorldId(wid)) return;
    if (!(SoloMirror() && SoloLoop()) && (SoloMirror() || g_mode != 1)) return;   /* the solo test may send to itself to exercise the host half */
    if (!(fabsf(o[0]) < 100000.0f && fabsf(o[1]) < 100000.0f && fabsf(o[2]) < 100000.0f)) return;
    int x = (int)o[0], y = (int)o[1], z = (int)o[2];
    yaw %= 360; if (yaw < 0) yaw += 360;
    char pkt[96];
    int len = _snprintf(pkt, sizeof pkt - 1, "WP %s %d %d %d %d", wid, x, y, z, yaw);
    if (len > 0 && g_peerKnown && g_udpSock != INVALID_SOCKET) {
        struct sockaddr_in to; memset(&to, 0, sizeof to);
        to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
        SendPeer(g_udpSock, pkt, len, &to);
        SendPeer(g_udpSock, pkt, len, &to);
        static LONG n; if ((InterlockedIncrement(&n) % 200) == 1) LOGF("world positions sent: %s %d %d %d (packet %ld)", wid, x, y, z, (long)n);
    }
}
static void __cdecl H_coop_world_pos_pop(void) {        /* string coop_world_pos_pop(): the oldest received position event, or "" */
    char wid[44] = "";
    EnterCriticalSection(&L);
    LONG t = g_posTail;
    g_lastPos[0] = g_lastPos[1] = g_lastPos[2] = g_lastPos[3] = 0;
    if (g_posHead - t > 0) {
        WorldPosEv* e = &g_posIn[t & 31];
        strcpy(wid, e->wid);
        g_lastPos[0] = e->p[0]; g_lastPos[1] = e->p[1]; g_lastPos[2] = e->p[2]; g_lastPos[3] = e->yaw;
        g_posTail = t + 1;
    }
    LeaveCriticalSection(&L);
    E_AddString(wid);
}
static void __cdecl H_coop_world_pos_org(void) {        /* vector coop_world_pos_org(): the position of the event popped last */
    float v[3] = { (float)g_lastPos[0], (float)g_lastPos[1], (float)g_lastPos[2] };
    E_AddVector(v);
}
static void __cdecl H_coop_world_pos_yaw(void) { E_AddInt(g_lastPos[3]); }   /* int coop_world_pos_yaw(): the yaw of the event popped last */
static void __cdecl H_coop_probe_slot(void) {           /* coop_probe_slot(slot, tag): read-only probe of one actor-pool slot (the AI state) */
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 1) return;
    int slot = E_GetInt(0);
    char tag[24] = "";
    if (count >= 2 && E_GetStringCopy(1, tag, sizeof tag)) {
        for (char* q = tag; *q; q++) if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_' || *q == '-')) { *q = 0; break; }
    } else tag[0] = 0;
    E_AddInt(ProbeSlotBegin(slot, tag[0] ? tag : "ai"));
}static void __cdecl H_coop_probe_actor(void) {          /* coop_probe_actor(entityNumber, tag): read-only memory probe of one actor (engine work) */
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (count < 2) return;
    int en = E_GetInt(0);
    char tag[24] = "";
    if (!E_GetStringCopy(1, tag, sizeof tag)) tag[0] = 0;
    for (char* q = tag; *q; q++) if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_' || *q == '-')) { *q = 0; break; }
    int ok = ProbeBegin(en, tag[0] ? tag : "actor");
    E_AddInt(ok);
}
static void __cdecl H_coop_pending_level(void) {        /* string coop_pending_level(): a requested level name, or "" */
    char nm[40];
    EnterCriticalSection(&L); strcpy(nm, g_pendLevel); g_pendLevel[0] = 0; LeaveCriticalSection(&L);
    E_AddString(nm);
}
/* int coop_player_link(): 1 while the local player is linked to another entity (a vehicle, a ride rig, a cut-scene mover), else 0.
   Engine facts (ENGINE.md): a linked entity has a link node at entity+0x1C8 whose first field is the parent entity; the player is entity 0
   (base 0x1B15F00, stride 0x1FC). Changes are logged with the parent's entity number and classname. */
static volatile LONG g_lastParent = -1;
static void __cdecl H_coop_player_parent(void) { E_AddInt(g_lastParent > 0 ? (int)g_lastParent : 0); }   /* int coop_player_parent(): entity number of the parent we are linked to (after coop_player_link) */
static volatile int g_forceGuest = -1;                  /* -1 = not read yet; 1 when coop_force_guest.txt exists (dev: exercise the guest paths in the solo test) */
static volatile int g_soloLoop = -1;                    /* -1 = not read yet; 1 when coop_solo_loop.txt exists (dev: send packets to this same PC) */
static int SoloLoop(void) {
    int v = g_soloLoop;
    if (v >= 0) return v;
    char p[MAX_PATH]; PathIn(p, sizeof p, "coop_solo_loop.txt");
    v = (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
    g_soloLoop = v;
    if (v) LOGF("test: coop_solo_loop.txt is present, packets are sent to this same PC (the host half is exercised)");
    return v;
}
static int ForceGuest(void) {
    int v = g_forceGuest;
    if (v >= 0) return v;
    char p[MAX_PATH]; PathIn(p, sizeof p, "coop_force_guest.txt");
    v = (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
    g_forceGuest = v;
    if (v) LOGF("test: coop_force_guest.txt is present, the script is told it is the guest even in the solo test");
    return v;
}
static void __cdecl H_coop_is_guest(void) { E_AddInt(g_mode == 2 && (!SoloMirror() || ForceGuest()) ? 1 : 0); }   /* int coop_is_guest(): 1 on the guest PC (not in the solo test, unless the test file forces it) */

/* Stage 5: the per-actor think gate. FUN_004DA090 runs an actor's think only when 0 < entity+0x138 <= engine time, so an
   actor that is driven by the host can be switched off by keeping that field out of reach. Data only: no code is patched.
   A small thread re-applies the value, because a respawn or a mode change may reset the field. */
#define FRZ_MAX 64
static volatile int g_frzEnt[FRZ_MAX];
static DWORD g_frzSlot[FRZ_MAX];              /* the sentient/slot pointer the actor had when it was frozen: the identity check below */
static volatile LONG g_frzN = 0;
static volatile LONG g_frzThreadUp = 0;
static DWORD SlotOf(int ent);                 /* defined with the animation channel further down */

static DWORD WINAPI FRZTHR(LPVOID p) {
    (void)p;
    while (!g_quit) {   /* a stop request (live reload) must end this thread, or it runs in freed code */
        EnterCriticalSection(&L);
        LONG n = g_frzN;
        for (LONG k = 0; k < n && k < FRZ_MAX; k++) {
            int ent = g_frzEnt[k];
            /* Identity: if the entity now carries a different sentient, the engine freed this entity and gave it to another
               actor - that one must not be frozen by accident. Drop the entry instead of writing into a stranger. */
            DWORD slot = SlotOf(ent);
            if (!slot) {   /* the entity is gone or its sentient cannot be read: drop the entry instead of writing into whatever is there now */
                DWORD was0 = g_frzSlot[k];
                LONG last0 = g_frzN - 1;
                if (last0 > k) { g_frzEnt[k] = g_frzEnt[last0]; g_frzSlot[k] = g_frzSlot[last0]; }
                g_frzN--;
                n = g_frzN;
                LOGF("stage5: freeze released for entity %d (its sentient is no longer readable, slot was 0x%08lX)", ent, (unsigned long)was0);
                k--;
                continue;
            }
            if (g_frzSlot[k] && slot != g_frzSlot[k]) {
                DWORD was = g_frzSlot[k];
                LONG last = g_frzN - 1;
                if (last > k) { g_frzEnt[k] = g_frzEnt[last]; g_frzSlot[k] = g_frzSlot[last]; }
                g_frzN--;
                n = g_frzN;
                LOGF("stage5: freeze released for entity %d (it now belongs to another actor: slot 0x%08lX -> 0x%08lX)",
                     ent, (unsigned long)was, (unsigned long)slot);
                k--;
                continue;
            }
            DWORD addr = 0x1B15F00u + (DWORD)ent * 0x1FCu + 0x138u;
            int v = 0;
            if (!SC(&v, (void*)(ULONG_PTR)addr, 4)) continue;
            if (v > 0 && v < 0x7FF00000) { int big = 0x7FFFFFF0; SW((void*)(ULONG_PTR)addr, &big, 4); }
        }
        LeaveCriticalSection(&L);
        Sleep(100);
    }
    return 0;
}

/* Stage 5, animation channel: the animation state of an actor lives in its pool slot at +0xD4 and +0x170..0x188
   (measured 2026-11-25, see docs/RE/08_AI_ACCESS.md). The script binds every tracked actor's world id to its entity number,
   the host reads those words and sends them, the guest writes them into its own copy - the same scheme as the position
   channel, and no table from index to animation name is needed because the raw state is copied. */
#define BIND_MAX 64
static char g_bindWid[BIND_MAX][44];
static int g_bindEnt[BIND_MAX];
static volatile LONG g_bindN = 0;
static void AnimResetBinds(void) { g_bindN = 0; }
static DWORD g_bindLast[BIND_MAX][8];
static DWORD g_bindTick[BIND_MAX];              /* when this actor last had an animation packet (throttle) */
static volatile LONG g_animSent = 0, g_animThrottled = 0;
static int g_bindSent[BIND_MAX];

static int BindIndex(const char* wid) {
    LONG n = g_bindN;
    for (LONG i = 0; i < n && i < BIND_MAX; i++) if (!strcmp(g_bindWid[i], wid)) return (int)i;
    return -1;
}
static DWORD SlotOf(int ent) {
    DWORD slot = 0;
    if (ent < 0 || ent >= 0x800) return 0;   /* the engine caps entities at 0x7FE: a larger number would address other image data */
    if (!SC(&slot, (void*)(ULONG_PTR)(0x1B15F00u + (DWORD)ent * 0x1FCu + 0x100u), 4)) return 0;
    if (slot <= 0x400000u || slot >= 0x20000000u) return 0;
    return slot;
}
static const DWORD g_animOff[8] = { 0x0D4, 0x170, 0x174, 0x178, 0x17C, 0x180, 0x184, 0x188 };
static int AnimWordOk(int i, DWORD v) {
    if (i == 0) return v <= 0x10000u;
    if ((v & 0x7F800000u) == 0x7F800000u) return 0;              /* NaN or inf */
    float f; memcpy(&f, &v, 4);
    return fabsf(f) <= 100000.0f;
}
static int AnimRead(int ent, DWORD w[8]) {
    DWORD slot = SlotOf(ent);
    if (!slot) return 0;
    for (int i = 0; i < 8; i++) if (!SC(&w[i], (void*)(ULONG_PTR)(slot + g_animOff[i]), 4)) return 0;
    return 1;
}
static int AnimWrite(int ent, const DWORD w[8]) {
    DWORD slot = SlotOf(ent);
    if (!slot) return 0;
    int wrote = 0;
    for (int i = 0; i < 8; i++) {
        if (!AnimWordOk(i, w[i])) continue;
        if (SW((void*)(ULONG_PTR)(slot + g_animOff[i]), &w[i], 4)) wrote++;
    }
    return wrote;
}
static void __cdecl H_coop_bind_wid(void) {              /* coop_bind_wid(worldId, entityNumber): remember which entity this actor is here */
    int n = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (n < 2) return;
    char wid[44] = "";
    if (!E_GetStringCopy(0, wid, sizeof wid)) return;
    int ent = E_GetInt(1);
    if (!SecWorldId(wid) || ent < 0 || ent >= 0x800) return;
    int idx = BindIndex(wid);
    if (idx >= 0) { g_bindEnt[idx] = ent; g_bindSent[idx] = 0; return; }
    LONG i = g_bindN;
    if (i >= BIND_MAX) {
        static int warned;
        if (!warned) { warned = 1; LOGF("stage5: the world id -> entity table is full (%d entries), later actors get no animation", BIND_MAX); }
        return;
    }
    strcpy(g_bindWid[i], wid);
    g_bindEnt[i] = ent;
    g_bindSent[i] = 0;
    InterlockedIncrement(&g_bindN);
}
static void __cdecl H_coop_anim_send(void) {             /* coop_anim_send(worldId): host side, send this actor's animation words */

    if (VerMismatch()) { static LONG vs; if ((InterlockedIncrement(&vs) % 100) == 1) LOGF("sync paused: the partner runs another version (%ld sends dropped)", (long)vs); return; }
    int n = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (n < 1) return;
    char wid[44] = "";
    if (!E_GetStringCopy(0, wid, sizeof wid)) return;
    int idx = BindIndex(wid);
    if (idx < 0) return;
    if (!(SoloMirror() && SoloLoop()) && (g_mode != 1 || SoloMirror())) return;   /* the solo test may send to itself */
    if (!g_peerKnown || g_udpSock == INVALID_SOCKET) return;
    DWORD w[8];
    if (!AnimRead(g_bindEnt[idx], w)) return;
    if (g_bindSent[idx] && !memcmp(w, g_bindLast[idx], sizeof w)) return;   /* unchanged: nothing to send */
    DWORD nowMs = GetTickCount();
    if (g_bindTick[idx] && (nowMs - g_bindTick[idx]) < 120) { InterlockedIncrement(&g_animThrottled); return; }   /* at most ~8 packets/s per actor */
    g_bindTick[idx] = nowMs;
    memcpy(g_bindLast[idx], w, sizeof w);
    g_bindSent[idx] = 1;
    char pkt[160];
    int len = _snprintf(pkt, sizeof pkt - 1, "AP %s %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX", wid,
                        (unsigned long)w[0], (unsigned long)w[1], (unsigned long)w[2], (unsigned long)w[3],
                        (unsigned long)w[4], (unsigned long)w[5], (unsigned long)w[6], (unsigned long)w[7]);
    if (len > 0) {
        struct sockaddr_in to; memset(&to, 0, sizeof to);
        to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
        SendPeer(g_udpSock, pkt, len, &to);
        if ((InterlockedIncrement(&g_animSent) % 500) == 1)
            LOGF("animation: %ld packets sent, %ld throttled by the 120 ms per-actor limit", (long)g_animSent, (long)g_animThrottled);
    }
}
static void AnimApplyPacket(const char* b) {             /* "AP <wid> <8 hex words>": guest side */
    char wid[44]; unsigned long v[8];
    if (sscanf(b + 3, "%43s %lx %lx %lx %lx %lx %lx %lx %lx", wid, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) != 9) return;
    if (!SecWorldId(wid)) return;
    int idx = BindIndex(wid);
    if (idx < 0) { static LONG miss; if ((InterlockedIncrement(&miss) % 50) == 1) LOGF("animation packet for an unbound actor: %s", wid); return; }
    DWORD w[8];
    for (int i = 0; i < 8; i++) { w[i] = (DWORD)v[i]; if (!AnimWordOk(i, w[i])) { LOGF("animation packet refused (word %d) for %s", i, wid); return; } }
    AnimWrite(g_bindEnt[idx], w);
    static LONG n; if ((InterlockedIncrement(&n) % 200) == 1) LOGF("animation applied: %s (packet %ld)", wid, (long)n);
}

static void __cdecl H_coop_freeze(void) {               /* coop_freeze(entityNumber [, 0]): keep this actor's think off; a second argument 0 releases it again */
    int n = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    if (n < 1) return;
    int ent = E_GetInt(0);
    if (ent < 0 || ent >= 0x800) return;
    int release = (n >= 2 && E_GetInt(1) == 0);
    EnterCriticalSection(&L);
    if (release) {
        LONG m = g_frzN;
        for (LONG k = 0; k < m && k < FRZ_MAX; k++) if (g_frzEnt[k] == ent) {
            LONG last = m - 1;
            if (last > k) { g_frzEnt[k] = g_frzEnt[last]; g_frzSlot[k] = g_frzSlot[last]; }
            g_frzN--;
            LOGF("stage5: think released for entity %d (its own AI runs again)", ent);
            break;
        }
        LeaveCriticalSection(&L);
        return;
    }
    LONG i = g_frzN;
    for (LONG k = 0; k < i && k < FRZ_MAX; k++) if (g_frzEnt[k] == ent) { LeaveCriticalSection(&L); return; }
    if (i >= 0 && i < FRZ_MAX) {
        g_frzEnt[i] = ent;
        g_frzSlot[i] = SlotOf(ent);
        g_frzN++;
        if (!g_frzThreadUp) { g_frzThreadUp = 1; ThreadsStart(FRZTHR, "freeze", LOGF); }
    } else if (i == FRZ_MAX) LOGF("stage5: freeze list is full, entity %d not frozen", ent);
    LeaveCriticalSection(&L);
}
static void __cdecl H_coop_pop_peer_death(void) { E_AddInt((int)InterlockedExchange(&g_peerDeathFx, 0)); }   /* int coop_pop_peer_death(): 1 once when the partner died: the script kills the local player (the engine then shows its own death screen and reloads the checkpoint) */
static void __cdecl H_coop_death_started(void) { LOGF("follow: the local player died by the script (the death screen is on); the explicit load of the shared checkpoint follows"); }   /* coop_death_started(): a log line only (the engine's own reload picked a different file in testing, so the explicit load is always made) */
static void __cdecl H_coop_pop_teleport(void) { E_AddInt((int)InterlockedExchange(&g_tpPending, 0)); }   /* int coop_pop_teleport(): 1 once after F8 */
static void __cdecl H_coop_peer_health(void) { E_AddInt((int)g_peerHealth); }                             /* int coop_peer_health(): the peer's health (0..999, 100 = full) */
static void __cdecl H_coop_peer_parent(void) { E_AddInt((int)g_peerParent); }                              /* int coop_peer_parent(): the peer's parent entity number */
static void __cdecl H_coop_player_link(void) {
    DWORD node = 0; int r = 0;
    if (SC(&node, (void*)(ULONG_PTR)(0x01B15F00u + 0x1C8u), 4) && node) r = 1;
    static LONG last = -1;
    if (r != last) {
        char cls[48] = ""; DWORD par = 0; int pn = -1;
        if (r) {
            if (SC(&par, (void*)(ULONG_PTR)node, 4) && par >= 0x01B15F00u && par < 0x01B15F00u + 0x7FEu * 0x1FCu) {
                pn = (int)((par - 0x01B15F00u) / 0x1FCu);
                unsigned short h = 0; DWORD sb = 0;
                if (SC(&h, (void*)(ULONG_PTR)(par + 0x118u), 2) && SC(&sb, (void*)0x008AED00, 4) && h) RStr(sb + (DWORD)h * 8u + 4u, cls, sizeof cls);
            }
        }
        LOGF("script: player link %d -> %d (parent entity %d, classname '%s')", (int)last, r, pn, cls);
        g_lastParent = (r && strstr(cls, "vehicle")) ? pn : 0;   /* only a real vehicle is a seat; ride rigs and cut-scene cameras (script_model) are not */
        last = r;
    }
    E_AddInt(r);
}
static void __cdecl H_coop_peer_solo(void) { E_AddInt(SoloMirror() ? 1 : 0); }   /* int coop_peer_solo(): 1 when the peer is this very game (JOIN 127.0.0.1) */
static void __cdecl H_coop_peer_event(void) { E_AddInt((int)g_peerEvt); }   /* int coop_peer_event(): counter*8+type, changes on every melee/grenade of the peer */
static void __cdecl H_coop_peer_seq(void) { CbufDrain(); E_AddInt((int)g_peerSeq); }    /* int coop_peer_seq(): changes with every peer packet */

static void __cdecl H_coop_version(void) {              /* string coop_version() */
    LOGF("script: coop_version() was called from GSC");
    E_AddString(BRIDGE_VERSION);
}
static void __cdecl H_coop_modver(void) {                /* string coop_modver() -> the version alone, e.g. "0.7.5" */
    const char* s = strchr(BRIDGE_VERSION, ' ');
    E_AddString(s ? s + 1 : BRIDGE_VERSION);
}
static void __cdecl H_coop_ping(void) {                 /* int coop_ping(int n) -> n + 1: proves parameters in and a result out */
    int count = *(volatile int*)(ULONG_PTR)E_PARAMCOUNT;
    int v = count >= 1 ? E_GetInt(0) : 0;                /* read first, push after */
    LOGF("script: coop_ping(%d) -> %d (%d parameter%s)", v, v + 1, count, count == 1 ? "" : "s");
    E_AddInt(v + 1);
}

// Called by the d3d9 proxy right after it loads this copy: register the built-ins. Older proxies never call it.
__declspec(dllexport) void __cdecl CoopInit(const CoopApi* api) {
    g_capi = api;
    g_regFail = 0;   /* counted by REG below: the engine table holds 64 entries and silently refuses the rest */
    g_gameTid = GetCurrentThreadId();
    if (!api || api->version != 1) { LOGF("script built-ins: unknown CoopApi version, none registered"); return; }
    /* the engine's script-function table is fixed (66 entries failed, 64 fit): coop_version is not called by the script */
    int b = REG("coop_ping", H_coop_ping);
    REG("coop_modver", H_coop_modver);
    int c = REG("coop_publish_state", H_coop_publish);
    int d = REG("coop_peer_state", H_coop_peer_state);
    int e = REG("coop_peer_yaw", H_coop_peer_yaw);
    int f = REG("coop_peer_seq", H_coop_peer_seq);
    int g = REG("coop_peer_stance", H_coop_peer_stance);
    int h = REG("coop_peer_event", H_coop_peer_event);
    int k = REG("coop_peer_solo", H_coop_peer_solo);
    int w = REG("coop_peer_weapon", H_coop_peer_weapon);
    int ks = REG("coop_send_kill", H_coop_send_kill);
    REG("coop_pending_level", H_coop_pending_level);
    REG("coop_player_link", H_coop_player_link);
    REG("coop_player_parent", H_coop_player_parent);
    REG("coop_peer_parent", H_coop_peer_parent);
    REG("coop_peer_health", H_coop_peer_health);
    REG("coop_pop_teleport", H_coop_pop_teleport);
    REG("coop_pop_peer_death", H_coop_pop_peer_death);
    REG("coop_death_started", H_coop_death_started);
    REG("coop_is_guest", H_coop_is_guest);
    REG("coop_freeze", H_coop_freeze);
    REG("coop_bind_wid", H_coop_bind_wid);
    REG("coop_anim_send", H_coop_anim_send);
    REG("coop_send_flag", H_coop_send_flag);
    REG("coop_send_grenade", H_coop_send_grenade);
    REG("coop_send_tank", H_coop_send_tank);
    REG("coop_barrier_begin", H_coop_barrier_begin);
    REG("coop_apply_host_skill", H_coop_apply_host_skill);
    /* coop_barrier_active is not called by the script either: both slots are needed by the A3 built-ins */
    REG("coop_link_active", H_coop_link_active);
    REG("coop_tank_pos", H_coop_tank_pos);
    REG("coop_tank_ang", H_coop_tank_ang);
    REG("coop_tank_turret", H_coop_tank_turret);
    REG("coop_tank_fire", H_coop_tank_fire);
    REG("coop_tank_age", H_coop_tank_age);
    REG("coop_pop_grenade", H_coop_pop_grenade);
    REG("coop_grenade_org", H_coop_grenade_org);
    REG("coop_grenade_vel", H_coop_grenade_vel);
    REG("coop_pop_flag", H_coop_pop_flag);
    REG("coop_flag_applied", H_coop_flag_applied);
    REG("coop_log", H_coop_log);
    REG("coop_wlog", H_coop_wlog);
    int kc = REG("coop_kill_count", H_coop_kill_count);
    int kp = REG("coop_pop_kill", H_coop_pop_kill);
    REG("coop_send_kill_key", H_coop_send_kill_key);
    int wk = REG("coop_kill_key", H_coop_kill_key);
    int ws = REG("coop_send_world", H_coop_send_world);
    int wp = REG("coop_world_pop", H_coop_world_pop);
    int wh = REG("coop_send_world_state", H_coop_send_world_state);
    int hd = REG("coop_send_world_hit", H_coop_send_world_hit);
    int hp1 = REG("coop_world_state_pop", H_coop_world_state_pop);
    int hp2 = REG("coop_world_state_hp", H_coop_world_state_hp);
    int ht1 = REG("coop_world_hit_pop", H_coop_world_hit_pop);
    REG("coop_send_player_hit", H_coop_send_player_hit);
    REG("coop_player_hit_pop", H_coop_player_hit_pop);
    /* coop_player_hit_dmg is gone for the same reason */
    int ht2 = 1;   /* coop_world_hit_dmg is gone: the pop returns the damage itself */
    int wa = REG("coop_world_ask", H_coop_world_ask);
    int wr = REG("coop_world_resync", H_coop_world_resync);
    int wp1 = REG("coop_send_world_pos", H_coop_send_world_pos);
    int wp2 = REG("coop_world_pos_pop", H_coop_world_pos_pop);
    int wp3 = REG("coop_world_pos_org", H_coop_world_pos_org);
    int wp4 = REG("coop_world_pos_yaw", H_coop_world_pos_yaw);
    int pr = REG("coop_probe_actor", H_coop_probe_actor);
    int ps = REG("coop_probe_slot", H_coop_probe_slot);
    int a = 1;
    LOGF("script built-ins registered (coop_version %s, coop_ping %s, publish %s, peer_state %s, peer_yaw %s, peer_seq %s, peer_stance %s, peer_event %s, peer_solo %s, peer_weapon %s, kill built-ins %s, world built-ins %s, world health built-ins %s, world resync built-ins %s, world position built-ins %s, probe %s, slot probe %s); engine lookup hooks %s",
         a ? "ok" : "FAILED", b ? "ok" : "FAILED", c ? "ok" : "FAILED", d ? "ok" : "FAILED", e ? "ok" : "FAILED", f ? "ok" : "FAILED", g ? "ok" : "FAILED", h ? "ok" : "FAILED", k ? "ok" : "FAILED", w ? "ok" : "FAILED", (ks && kc && kp && wk) ? "ok" : "FAILED", (ws && wp) ? "ok" : "FAILED", (wh && hd && hp1 && hp2 && ht1 && ht2) ? "ok" : "FAILED", (wa && wr) ? "ok" : "FAILED", (wp1 && wp2 && wp3 && wp4) ? "ok" : "FAILED", pr ? "ok" : "FAILED", ps ? "ok" : "FAILED", api->hooksInstalled ? "installed" : "NOT installed: scripts cannot see them");
    if (g_regFail) {
        LOGF("bridge is PARTLY inactive: %d built-in(s) did not register - a script that calls one of them will not compile and the level will not start", g_regFail);
        /* a marker file next to the exe: the game only says "script compile error", and the reason lives in this log */
        char mp[MAX_PATH]; PathIn(mp, sizeof mp, "coop_bridge_incomplete.txt");
        FILE* mf = fopen(mp, "w");
        if (mf) { fprintf(mf, "%s: %d built-in(s) did not register\n", BRIDGE_VERSION, g_regFail); fclose(mf); }
    } else {
        char mp[MAX_PATH]; PathIn(mp, sizeof mp, "coop_bridge_incomplete.txt"); DeleteFileA(mp);   /* a stale marker would lie after a good start */
    }
}

// Called by the d3d9 proxy before it frees this copy and loads a newer file (live reload). Returns 1 when every thread has
// left and everything is released (the DLL may be freed), 0 when a thread did not stop in time (do NOT free the DLL).
__declspec(dllexport) int __cdecl CoopStop(void) {
    if (!F) return 1;                                  // never started (not the single-player exe): nothing to stop
    LOGF("bridge %s: stop requested (live reload)", BRIDGE_VERSION);
    if (!RemoveRaw()) { LOGF("bridge stop: the raw-input thread is still running, this copy stays loaded"); return 0; }
    InterlockedExchange(&g_quit, 1);
    if (g_capi) g_capi->UnregisterAll();               // the proxy's stubs stay, but stop pointing into this DLL
    if (g_udpSock != INVALID_SOCKET) { SOCKET s = g_udpSock; g_udpSock = INVALID_SOCKET; closesocket(s); }   // wakes recvfrom
    if (!ThreadsWaitAll(8000)) {
        LOGF("bridge stop: a thread is still running after 8 s (%d registered), this copy stays loaded (restart the game to load a newer bridge)", ThreadsCount());
        return 0;
    }
    OpenLogSink(NULL, 0);
    LOGF("bridge %s: stopped", BRIDGE_VERSION);
    if (CSVF) { fclose(CSVF); CSVF = NULL; }
    if (WLOGF) { fclose(WLOGF); WLOGF = NULL; }
    if (BU) { free(BU); BU = NULL; }
    if (g_mutex) { ReleaseMutex(g_mutex); CloseHandle(g_mutex); g_mutex = NULL; }   // the next copy takes it
    { FILE* f = F; F = NULL; fclose(f); }
    WSACleanup();
    return 1;
}

