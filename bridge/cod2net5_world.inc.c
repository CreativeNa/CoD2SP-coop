/* ================================================================================================================
   Read-only entity probe (engine work, Stage 5 groundwork). The script names one actor by its entity number
   (getentitynumber), the bridge samples that actor's 0x1FC-byte entity structure for a few seconds and writes what
   changed plus the pointers it found to coop_probe.txt. The point is to learn the layout — origin, angles, animation
   phase, the sentient pointer, and through it the code pointer of the AI update — BEFORE any patch is attempted.
   Nothing is written into the game: this is a measurement.
   ================================================================================================================ */
#define ENT_BASE   0x01B15F00u
#define ENT_STRIDE 0x1FCu
#define ENT_COUNT  0x7FEu
#define ACT_BASE   0x01C6051Cu          /* the actor pool (AI state): 32 slots */
#define ACT_STRIDE 0x21A4u
#define ACT_COUNT  32u
#define ACT_INUSE  0x2110u
#define PROBE_MAX  0x21A4u              /* the biggest structure probed: one actor slot */
#define PROBE_WORDS (PROBE_MAX / 4)
#define PROBE_SAMPLES 40

static struct {
    volatile LONG active;
    DWORD addr, started, n;
    DWORD size;
    int samples;
    unsigned long entnum;
    char tag[24];
    unsigned char first[PROBE_MAX], last[PROBE_MAX];
    unsigned short changed[PROBE_WORDS];
    DWORD firstv[PROBE_WORDS], lastv[PROBE_WORDS];
} g_probe;

static int ProbeLooksCode(DWORD v) { return v >= 0x00401000u && v < 0x18C0200u; }   /* the .text range of this image */
static float ProbeAsFloat(DWORD v) { float f; memcpy(&f, &v, 4); return f; }

static int ProbeBeginRaw(DWORD addr, DWORD size, int samples, const char* tag, unsigned long id) {
    if (!F) return 0;
    if (g_probe.active) { LOGF("probe: busy, '%s' ignored", tag ? tag : "?"); return 0; }
    if (!size || size > PROBE_MAX) return 0;
    if (!SC(g_probe.first, (void*)(ULONG_PTR)addr, size)) { LOGF("probe: %08lX is not readable", addr); return 0; }
    g_probe.size = size;
    g_probe.samples = samples > 0 ? samples : PROBE_SAMPLES;
    memcpy(g_probe.last, g_probe.first, size);
    memset(g_probe.changed, 0, sizeof g_probe.changed);
    for (int i = 0; i < (int)(size / 4u); i++) {
        g_probe.firstv[i] = ((DWORD*)(void*)g_probe.first)[i];
        g_probe.lastv[i] = g_probe.firstv[i];
    }
    g_probe.addr = addr; g_probe.entnum = id; g_probe.n = 0;
    g_probe.started = GetTickCount();
    g_probe.tag[0] = 0;
    if (tag) { strncpy(g_probe.tag, tag, sizeof g_probe.tag - 1); g_probe.tag[sizeof g_probe.tag - 1] = 0; }
    g_probe.active = 1;
    LOGF("probe started: '%s' id %lu at %08lX, %u bytes, %d samples", g_probe.tag, id, addr, size, g_probe.samples);
    return 1;
}

static int ProbeBegin(int entnum, const char* tag) {          /* one entity */
    if (entnum < 0 || (unsigned)entnum >= ENT_COUNT) { LOGF("probe: entity number %d is out of range", entnum); return 0; }
    return ProbeBeginRaw(ENT_BASE + (DWORD)entnum * ENT_STRIDE, ENT_STRIDE, PROBE_SAMPLES, tag, (unsigned long)entnum);
}

static int ProbeSlotBegin(int slot, const char* tag) {        /* one slot of the actor pool: the AI state, not the body */
    if (slot < 0 || (unsigned)slot >= ACT_COUNT) { LOGF("probe: actor slot %d is out of range", slot); return 0; }
    /* 0x1C6051C holds a POINTER to the pool (the allocator does `mov edx, dword ptr [0x1c6051c]`), not the pool itself */
    DWORD pool = 0;
    if (!SC(&pool, (void*)(ULONG_PTR)ACT_BASE, 4) || pool < 0x00010000u || pool >= 0x7FFF0000u) {
        LOGF("probe: actor pool pointer at %08lX is not usable (%08lX)", (unsigned long)ACT_BASE, (unsigned long)pool);
        return 0;
    }
    DWORD addr = pool + (DWORD)slot * ACT_STRIDE;
    unsigned char inUse = 0;
    if (!SC(&inUse, (void*)(ULONG_PTR)(addr + ACT_INUSE), 1)) { LOGF("probe: slot %d is not readable", slot); return 0; }
    if (!inUse) return 0;                                     /* a free slot is normal: no log line for it */
    LOGF("probe: actor pool at %08lX, slot %d at %08lX is in use", (unsigned long)pool, slot, (unsigned long)addr);
    return ProbeBeginRaw(addr, ACT_STRIDE, 24, tag, (unsigned long)slot);
}

static void ProbeFinish(void) {
    g_probe.active = 0;
    char path[MAX_PATH]; PathIn(path, sizeof path, "coop_probe.txt");
    FILE* f = fopen(path, "a");
    if (!f) { LOGF("probe: cannot write %s", path); return; }
    char cls[48] = "?";
    unsigned short h = 0; DWORD sb = 0;
    if (g_probe.size == ENT_STRIDE && SC(&h, (void*)(ULONG_PTR)(g_probe.addr + 0x118u), 2) && SC(&sb, (void*)0x008AED00, 4) && h) RStr(sb + (DWORD)h * 8u + 4u, cls, sizeof cls);
    char ts[16]; WallStr(ts, sizeof ts);
    fprintf(f, "\n=== probe %s: id %lu, addr %08lX, %u bytes, %lu samples in %lu ms, wall %s, this PC is %s\n",
            g_probe.tag, g_probe.entnum, g_probe.addr, g_probe.size, g_probe.n, (unsigned long)(GetTickCount() - g_probe.started), ts,
            SoloMirror() ? "solo" : (g_mode == 2 ? "guest" : "host"));
    fprintf(f, "classname: '%s'\n", cls);
    fprintf(f, "-- fields that changed (offset, samples changed, first -> last, as int / as float)\n");
    int nch = 0;
    int words = (int)(g_probe.size / 4u);
    for (int i = 0; i < words; i++) {
        if (!g_probe.changed[i]) continue;
        nch++;
        fprintf(f, "+0x%03X  %3u  %08lX -> %08lX  (%.2f -> %.2f)\n", i * 4, (unsigned)g_probe.changed[i],
                (unsigned long)g_probe.firstv[i], (unsigned long)g_probe.lastv[i],
                ProbeAsFloat(g_probe.firstv[i]), ProbeAsFloat(g_probe.lastv[i]));
    }
    if (!nch) fprintf(f, "(none)\n");
    fprintf(f, "-- pointers in the structure whose value never changed (a '*' marks a dword that looks like a code address)\n");
    for (int i = 0; i < words; i++) {
        DWORD v = g_probe.lastv[i];
        if (v < 0x00010000u || v >= 0x7FFF0000u) continue;
        if (g_probe.firstv[i] != v) continue;
        DWORD t[16];
        if (!SC(t, (void*)(ULONG_PTR)v, sizeof t)) continue;
        fprintf(f, "+0x%03X -> %08lX :", i * 4, (unsigned long)v);
        for (int j = 0; j < 16; j++) fprintf(f, " %08lX%s", (unsigned long)t[j], ProbeLooksCode(t[j]) ? "*" : "");
        fprintf(f, "\n");
    }
    /* Deep dump: an actor's sentient/actor objects point back at the entity (the entity pool lives at 0x1B15F00..), which is how they are
       recognised without knowing the layout. Code addresses are marked '*', so the AI entry points can be read out of the result. */
    fprintf(f, "-- deep dump of pointed-to structures that point back at this entity ('*' = code address)\n");
    for (int i2 = 0; i2 < (g_probe.size == ENT_STRIDE ? words : 0); i2++) {
        DWORD v = g_probe.lastv[i2];
        if (v < 0x00010000u || v >= 0x7FFF0000u) continue;
        DWORD back = 0;
        if (!SC(&back, (void*)(ULONG_PTR)v, 4)) continue;
        if (back != g_probe.addr) continue;
        fprintf(f, "+0x%03X -> %08lX :\n", i2 * 4, (unsigned long)v);
        for (int k = 0; k < 128; k++) {
            DWORD w = 0;
            if (!SC(&w, (void*)(ULONG_PTR)(v + (DWORD)k * 4u), 4)) break;
            if (k % 8 == 0) fprintf(f, "  %08lX:", (unsigned long)(v + (DWORD)k * 4u));
            if (ProbeLooksCode(w)) fprintf(f, " %08lX*", (unsigned long)w);
            else fprintf(f, " %08lX", (unsigned long)w);
            if (k % 8 == 7) fprintf(f, "\n");
        }
        fprintf(f, "\n");
    }
    fclose(f);
    LOGF("probe finished: %s (id %lu, %d fields changed)", path, g_probe.entnum, nch);
}

static void ProbeTick(void) {                   /* one sample, called from the WORK loop (~100 ms) */
    if (!g_probe.active) return;
    unsigned char cur[PROBE_MAX];
    if (!SC(cur, (void*)(ULONG_PTR)g_probe.addr, g_probe.size)) { LOGF("probe: id %lu became unreadable, stopped", g_probe.entnum); g_probe.active = 0; return; }
    DWORD* cw = (DWORD*)(void*)cur;
    for (int i = 0; i < (int)(g_probe.size / 4u); i++) {
        if (cw[i] != g_probe.lastv[i]) {
            if (g_probe.changed[i] < 0xFFFF) g_probe.changed[i]++;
            g_probe.lastv[i] = cw[i];
        }
    }
    memcpy(g_probe.last, cur, g_probe.size);
    if (++g_probe.n >= (DWORD)g_probe.samples) ProbeFinish();
}

/* ================================================================================================================
   Stack sampler (engine work, Stage 5 groundwork). A trigger file coop_stack.txt next to the exe starts this on the next
   bridge load: 400 samples ~10 ms apart, the game thread is suspended for the moment of the read, EIP and the EBP chain are
   captured, and the result goes to coop_stack_out.txt. Nothing is written into the game. The AI update has to be found in
   code (the engine has no vtables in the actor structures), and a hot function shows up as a repeated frame here.
   ================================================================================================================ */
static volatile DWORD g_gameTid = 0;      /* the thread that owns the game window: the main thread */
static BOOL CALLBACK DummyFindWnd(HWND h, LPARAM l) {
    DWORD pid = 0; char cls[32];
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    GetClassNameA(h, cls, sizeof cls);
    if (strcmp(cls, "CoD2")) return TRUE;
    *(HWND*)l = h; return FALSE;
}

static int StackTrigger(void) {
    char p[MAX_PATH]; PathIn(p, sizeof p, "coop_stack.txt");
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}

static volatile LONG g_stackRounds = 0;
static volatile LONG g_wdSeen = 0;          /* a world death was sent: the fight has started, this is when the AI update runs */
#define SS_N 400
#define SS_D 10

static DWORD WINAPI STACKSAMP(LPVOID p) {
    (void)p;
    if (!StackTrigger()) return 0;
    /* Wait for the first enemy death instead of a fixed delay after the mission start: the AI update only runs while actors
       fight, and a sample taken at the intro is all WaitMessage (that is what the first attempt produced). */
    for (int w = 0; w < 1200 && !g_quit; w++) {           /* up to 300 s */
        if (g_wdSeen) break;
        SleepQ(250);
    }
    if (!g_wdSeen && !g_quit) LOGF("stack: no world death in 5 minutes, sampling anyway (the frames may not be AI)");
    SleepQ(1500);
    if (g_quit) return 0;
    /* the thread to sample: the one that owns the game window, else the busiest thread of the process (the game's main thread).
       A minimised game only pumps messages, so wait until its window is up: a sample taken then would be all WaitMessage. */
    for (int w2 = 0; w2 < 600 && !g_quit; w2++) {
        HWND gw0 = NULL; EnumWindows(DummyFindWnd, (LPARAM)&gw0);
        if (gw0 && !IsIconic(gw0)) break;
        SleepQ(500);
    }
    if (g_quit) return 0;
    HANDLE h = NULL;
    { HWND gw = NULL; EnumWindows(DummyFindWnd, (LPARAM)&gw);
      if (gw) { DWORD wid = 0; DWORD wt = GetWindowThreadProcessId(gw, &wid);   /* the RETURN value is the thread id; the out param is the process id (feeding the pid to OpenThread gave error 87 and 0 samples) */
        if (wt) { h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, wt);
                  if (h) { g_gameTid = wt; LOGF("stack: window thread %lu", (unsigned long)wt); }
                  else LOGF("stack: window thread %lu: OpenThread error %lu", (unsigned long)wt, GetLastError()); } } }
    if (!h) {                                              /* fallback: the thread that burnt the most CPU is the game loop */
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            THREADENTRY32 te; memset(&te, 0, sizeof te); te.dwSize = sizeof te;
            ULONGLONG best = 0; DWORD bestTid = 0;
            if (Thread32First(snap, &te)) do {
                if (te.th32OwnerProcessID != GetCurrentProcessId()) continue;
                HANDLE th = OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
                if (!th) continue;
                FILETIME c0, e0, k0, u0; ULONGLONG t = 0;
                if (GetThreadTimes(th, &c0, &e0, &k0, &u0))
                    t = ((ULONGLONG)u0.dwHighDateTime << 32 | u0.dwLowDateTime) + ((ULONGLONG)k0.dwHighDateTime << 32 | k0.dwLowDateTime);
                CloseHandle(th);
                if (t > best) { best = t; bestTid = te.th32ThreadID; }
            } while (Thread32Next(snap, &te));
            CloseHandle(snap);
            if (bestTid) { h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, bestTid);
                           if (h) { g_gameTid = bestTid; LOGF("stack: using the busiest thread %lu", (unsigned long)bestTid); } }
        }
    }
    if (!h) { LOGF("stack: no thread to sample (error %lu)", GetLastError()); return 0; }
    static DWORD eips[SS_N], frames[SS_N][SS_D];
    static int depths[SS_N];
    char path[MAX_PATH]; PathIn(path, sizeof path, "coop_stack_out.txt");
    int got = 0;
again:
    got = 0;
    LOGF("stack: sampling %d times, thread %lu (round %ld)", SS_N, (unsigned long)g_gameTid, (long)g_stackRounds + 1);
    for (int i = 0; i < SS_N * 8 && got < SS_N && !g_quit; i++) {
        if (SuspendThread(h) == (DWORD)-1) break;
        CONTEXT c; memset(&c, 0, sizeof c);
        c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (GetThreadContext(h, &c)) {
            int inCode = (c.Eip >= 0x00401000u && c.Eip < 0x18C0200u);
            if (!inCode) { ResumeThread(h); Sleep(2); continue; }   /* only the game's own code is interesting */
            eips[got] = c.Eip;
            int d = 0;
            DWORD ebp = c.Ebp;
            for (; d < SS_D; d++) {
                DWORD pair[2];
                if (ebp < 0x00010000u || ebp > 0x7FFE0000u) break;
                if (!SC(pair, (void*)(ULONG_PTR)ebp, 8)) break;
                if (pair[1] < 0x00401000u || pair[1] >= 0x18C0200u) break;   /* only frames inside this image's code */
                frames[got][d] = pair[1];
                if (pair[0] <= ebp) break;
                ebp = pair[0];
            }
            if (d == 0) {                                 /* no frame pointer chain: scan the stack for code addresses instead */
                DWORD s[64];
                if (SC(s, (void*)(ULONG_PTR)c.Esp, sizeof s)) {
                    for (int k = 0; k < 64 && d < SS_D; k++)
                        if (s[k] >= 0x00401000u && s[k] < 0x18C0200u) frames[got][d++] = s[k];
                }
            }
            depths[got] = d;
            got++;
        }
        ResumeThread(h);
        Sleep(10);
    }
    FILE* f = fopen(path, g_stackRounds ? "a" : "w");   /* the first round starts the file, later rounds append */
    if (!f) { LOGF("stack: cannot write %s", path); CloseHandle(h); return 0; }
    fprintf(f, "=== stack sample: %d samples ~10 ms apart, game thread %lu, round %ld, wall %s\n", got, (unsigned long)g_gameTid, (long)g_stackRounds + 1, "");
    /* EIP histogram */
    fprintf(f, "-- suspended EIP histogram\n");
    for (int i = 0; i < got; i++) {
        if (!eips[i]) continue;
        int n = 0, first = 1;
        for (int j = 0; j < got; j++) if (eips[j] == eips[i]) { n++; if (j < i) first = 0; }
        if (first && n > 1) fprintf(f, "  %08lX  %d\n", (unsigned long)eips[i], n);
    }
    /* return-address histograms per depth */
    for (int d = 0; d < SS_D; d++) {
        fprintf(f, "-- depth %d return addresses (count > 1)\n", d + 1);
        for (int i = 0; i < got; i++) {
            if (depths[i] <= d) continue;
            DWORD a = frames[i][d];
            if (!a) continue;
            int n = 0, first = 1;
            for (int j = 0; j < got; j++) {
                if (depths[j] > d && frames[j][d] == a) { n++; if (j < i) first = 0; }
            }
            if (first && n > 1) fprintf(f, "  %08lX  %d\n", (unsigned long)a, n);
        }
    }
    fprintf(f, "-- raw chains (first 30)\n");
    for (int i = 0; i < got && i < 30; i++) {
        fprintf(f, "  %3d EIP=%08lX", i + 1, (unsigned long)eips[i]);
        for (int d = 0; d < depths[i]; d++) fprintf(f, " -> %08lX", (unsigned long)frames[i][d]);
        fprintf(f, "\n");
    }
    fclose(f);
    LOGF("stack: written %s (%d samples, round %ld)", path, got, (long)g_stackRounds + 1);
    g_stackRounds++;
    if (!g_quit && g_stackRounds < 60 && StackTrigger()) { Sleep(10000); goto again; }   /* ~4 minutes of the fight, 20 rounds */
    CloseHandle(h);
    return 0;
}

static DWORD WINAPI WORK(LPVOID p) {
    (void)p;
    if (!F || !BU) return 0;
    while (!g_enabled && !g_quit) Sleep(250);        // menu mode: do not scan the game's memory until a mode is chosen
    if (g_quit) return 0;

    // The mod's cvars appear when a mission starts. Instead of giving up (the old behaviour left the UDP
    // port bound and the log closed, so a second try could not work) wait here, up to 20 minutes.
    DWORD px = 0, py = 0, pz = 0;
    for (int waited = 0;; waited++) {
        Collect();
        px = ResolveCvar("coop_px", 0); py = ResolveCvar("coop_py", 0); pz = ResolveCvar("coop_pz", 0);
        if (px && py && pz) break;
        if (waited % 5 == 0) LOGF("waiting for a mission: the mod's cvars do not exist yet (start a NEW mission, not a save)");
        if (waited >= 400) { LOGF("gave up waiting for a mission after 20 min"); return 0; }
        SleepQ(3000);
        if (g_quit) return 0;
    }
    LOGF("regions=%d", nr);
    LOGF("structs px=%08lX py=%08lX pz=%08lX", px, py, pz);

    // optional readback channel: the GSC writes what getcvarfloat() returned into coop_rx
    DWORD prx = ResolveCvar("coop_rx", 1);
    LOGF("readback cvar %08lX", prx);

    // incoming yaw (net5 mod): optional, 0 when the loaded mod does not create it
    DWORD pyaw = ResolveCvar("coop_pyaw", 0);
    LOGF("coop_pyaw cvar %08lX", pyaw);

    // outgoing side: the local player's state, published by the net5 GSC in coop_lx/ly/lz/lyaw
    // The socket always exists; WHERE it sends is read from the runtime state (g_peerAddr / g_peerPort) at every send,
    // so a Host / Join change from the menu takes effect without restarting anything.
    SOCKET tx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in peer; memset(&peer, 0, sizeof peer);
    peer.sin_family = AF_INET;
    // (the main loop below runs `while (!g_quit)`)
    if (tx == INVALID_SOCKET) LOGF("tx socket failed (error %d): nothing can be sent", WSAGetLastError());
    else if (g_hasPeer && g_peerAuto) LOGF("host mode: waiting for the guest's first packet, then tx -> <guest>:%d", g_peerPort);
    else if (g_hasPeer) LOGF("tx ready (peer %s)", g_peerIp);
    DWORD lc[4] = { 0, 0, 0, 0 };   // coop_lx coop_ly coop_lz coop_lyaw
    int txtick = 0, resolvetick = 0, txn = 0;
    static const char* lname[4] = { "coop_lx", "coop_ly", "coop_lz", "coop_lyaw" };

    LONG last = 0;
    int n = 0;
    int rbtick = 0, stattick = 0, peerQuiet = 0;
    while (!g_quit) {
        LONG pk = g_pkts;
        if (g_hasPeer) {
            int pubFresh = g_pubSeq && (LONG)(GetTickCount() - (DWORD)g_pubMs) < 1000;
            if (!lc[0] && !pubFresh && ++resolvetick >= 50) {   // once a second until the GSC has created them
                resolvetick = 0;
                int ok = 1;
                for (int i = 0; i < 4; i++) { lc[i] = ResolveCvar(lname[i], 2); if (!lc[i]) ok = 0; }
                if (ok) LOGF("local state cvars %08lX %08lX %08lX %08lX", lc[0], lc[1], lc[2], lc[3]);
                else { memset(lc, 0, sizeof lc); }
            }
            if (pubFresh && ++txtick >= 2) {       /* published by the script through coop_publish: no cvar strings */
                txtick = 0;
                float pv[4]; for (int i = 0; i < 4; i++) pv[i] = g_pub[i];
                char pkt[200];
                int len = _snprintf(pkt, sizeof pkt - 1, "%.3f %.3f %.3f %.3f %d %lu %ld %ld %ld %ld %ld", pv[0], pv[1], pv[2], pv[3], txn, NowUs(), (long)g_pubStance, (long)g_pubEvt, (long)g_pubWeapon, (long)g_pubParent, (long)g_pubHealth);
                if (g_mode == 2 && len > 0 && len < (int)sizeof pkt - 32) { len += _snprintf(pkt + len, sizeof pkt - 1 - len, " T%I64u", MyTok()); pkt[len] = 0; }
                if (!g_peerKnown || tx == INVALID_SOCKET) len = 0;
                else { peer.sin_port = htons((u_short)g_peerPort); peer.sin_addr.s_addr = g_peerAddr; }
                if (len > 0) {
                    SendPeer(tx, pkt, len, &peer);
                    CSV("tx", txn, pv[0], pv[1], pv[2], pv[3], "");
                    InterlockedIncrement(&g_txn);
                    if (txn < 3 || txn % 100 == 0) LOGF("tx %d (script channel): %s", txn, pkt);
                    txn++;
                }
            } else if (lc[0] && ++txtick >= 2) {   // ~40 ms
                txtick = 0;
                char v[4][40]; int ok = 1, bad = -1;
                for (int i = 0; i < 4; i++) {
                    DWORD sp = 0;
                    if (!SC(&sp, (void*)(lc[i] + 8), 4) || sp < 0x01000000) { ok = 0; bad = i; break; }
                    RStr(sp, v[i], 39);
                }
                // a silent failure cost a whole test (tx=0 with no hint): say why, every ~5 s
                static int skipped = 0;
                if (!ok && (skipped++ % 125) == 0)
                    LOGF("tx skipped: local cvar %d (%s at %08lX) has no readable heap string; resolving again", bad, lname[bad], lc[bad]);
                if (!ok) { static int fails = 0; if (++fails >= 50) { fails = 0; memset(lc, 0, sizeof lc); } }   // re-resolve
                if (ok) {
                    char pkt[200];
                    const char* f[4];
                    for (int i = 0; i < 4; i++) f[i] = (v[i][0] == 'p') ? v[i] + 1 : v[i];   // strip the GSC's "p"
                    // "x y z yaw seq us": seq and our own timestamp let the peer echo them back (RTT) and count loss
                    int len = _snprintf(pkt, sizeof pkt - 1, "%s %s %s %s %d %lu", f[0], f[1], f[2], f[3], txn, NowUs());
                    if (g_mode == 2 && len > 0 && len < (int)sizeof pkt - 32) { len += _snprintf(pkt + len, sizeof pkt - 1 - len, " T%I64u", MyTok()); pkt[len] = 0; }
                    if (!g_peerKnown || tx == INVALID_SOCKET) len = 0;   // nobody to send to yet (host: guest not seen yet)
                    else { peer.sin_port = htons((u_short)g_peerPort); peer.sin_addr.s_addr = g_peerAddr; }
                    if (len > 0) {
                        SendPeer(tx, pkt, len, &peer);
                        CSV("tx", txn, (float)atof(f[0]), (float)atof(f[1]), (float)atof(f[2]), (float)atof(f[3]), "");
                        InterlockedIncrement(&g_txn);
                        if (txn < 3 || txn % 100 == 0) LOGF("tx %d: %s", txn, pkt);
                        txn++;
                    }
                }
            }
        }
        // pose command: the GSC polls coop_anim; a single digit fits the 2-byte string the GSC created
        if (g_animNew) {
            g_animNew = 0;
            // numeric mode: coop_anim is always a string of digits, and the text mode also matches
            // copies of our own log lines in memory (it wrote into one of those: the pose never changed)
            DWORD pan = ResolveCvar("coop_anim", 0);
            if (!pan) LOGF("coop_anim not resolved (is the net4 mod loaded?)");
            else {
                DWORD ap = *(DWORD*)(pan + 8);
                int v = (int)g_anim;
                if (v < 0 || v > 999) v = 0;
                // never write into the exe image: a short literal like "0" is shared by other cvars
                // (that is how a first version of this corrupted it). The GSC creates coop_anim as a
                // 10-char zero string in the heap, so write 9 zeros + digit and keep the length.
                if (ap < 0x01000000) LOGF("coop_anim string is in the exe image (%08lX): refusing to write", ap);
                else {
                    char* as = (char*)ap;
                    __try {
                        if (strlen(as) < 10) { LOGF("coop_anim string too short (%u): refusing", (unsigned)strlen(as)); }
                        else { memset(as, '0', 7); as[7] = (char)('0' + v / 100); as[8] = (char)('0' + (v / 10) % 10); as[9] = (char)('0' + v % 10); LOGF("coop_anim <- %d", v); }
                    } __except (EXCEPTION_EXECUTE_HANDLER) { LOGF("coop_anim write fault"); }
                }
            }
        }
        // only real pose packets: an injection without traffic must not zero the puppet's position
        if (pk != last) {
            last = pk;
            char q[128];
            EnterCriticalSection(&L);
            strncpy(q, g_pose, sizeof q - 1);
            q[sizeof q - 1] = 0;
            LeaveCriticalSection(&L);
            float x, y, z, yaw = 0;
            int nf = sscanf(q, "%f %f %f %f", &x, &y, &z, &yaw);
            // packets may now come from the LAN: "%.3f" of 1e38 would overflow the 30-char cvar buffer
            // (and NaN fails every comparison), so only sane map coordinates are accepted
            if (nf >= 3 && !(fabsf(x) < 1e6f && fabsf(y) < 1e6f && fabsf(z) < 1e6f && fabsf(yaw) < 1e6f)) {
                LOGF("rx rejected (out of range): %s", q);
                nf = 0;
            }
            if (nf >= 3) {
                int w = 1;
                // the GSC re-creates these strings at every mission start: read the pointer each time
                char* s0 = CvStr(px, 12); char* s1 = CvStr(py, 12); char* s2 = CvStr(pz, 12);
                if (!s0 || !s1 || !s2) w = 0;
                else __try {
                    sprintf(s0, "%.3f", x);
                    sprintf(s1, "%.3f", y);
                    sprintf(s2, "%.3f", z);
                } __except (EXCEPTION_EXECUTE_HANDLER) { w = 0; LOGF("write fault"); }
                if (nf >= 4 && pyaw) {   // heap string only, same rule as the position cvars
                    char* yp = CvStr(pyaw, 12);
                    if (yp) {
                        __try { sprintf(yp, "%.3f", yaw); }
                        __except (EXCEPTION_EXECUTE_HANDLER) { LOGF("yaw write fault"); }
                    }
                }
                if (w && (n < 3 || n % 100 == 0))
                    LOGF("apply %d (pkt %ld): %.2f %.2f %.2f str='%s'", n, pk, x, y, z, s0);
                n++;
            }
        }
        // link summary every 5 s, and a note when the peer goes quiet or comes back
        if (++stattick >= 250) {
            stattick = 0;
            EnterCriticalSection(&L);
            long rn = g_rttN; double rmin = g_rttMin, rmax = g_rttMax, ravg = rn ? g_rttSum / rn : 0, gap = g_maxGapMs;
            g_rttMin = 1e9; g_rttMax = 0; g_rttSum = 0; g_rttN = 0; g_maxGapMs = 0;
            LeaveCriticalSection(&L);
            LOGF("stats tx=%ld rx=%ld echo=%ld lost=%ld reordered=%ld | rtt ms min/avg/max=%.1f/%.1f/%.1f (n=%ld) | max rx gap %.0f ms",
                 (long)g_txn, (long)g_rxn, (long)g_echo, (long)g_lost, (long)g_reord,
                 rn ? rmin : 0.0, ravg, rmax, rn, gap);
        }
        {
            double nowm = NowMs();
            EnterCriticalSection(&L);
            double lr = g_lastPeerMs;
            LeaveCriticalSection(&L);
            if (lr > 0) {
                int quiet = (nowm - lr) > 5000.0;
                if (quiet && !peerQuiet) { LOGF("peer silent for > 5 s (no packets received)"); peerQuiet = 1; }
                else if (!quiet && peerQuiet) { LOGF("peer is sending again"); peerQuiet = 0; }
            }
        }
        // readback is logged on its own timer: after the packets stop nothing else is printed,
        // and that is exactly when the GSC writes its "removed" marker
        if (++rbtick >= 50) {   // ~1 s
            rbtick = 0;
            char rb[96];
            rb[0] = 0;
            if (prx) {
                void* sp = (void*)(*(DWORD*)(prx + 8));
                if (sp) RStr((DWORD)(ULONG_PTR)sp, rb, sizeof rb);   // byte-wise: a block copy fails at a page edge
            }
            char cur[40];
            LOGF("gsc readback coop_rx='%s' (cvar string now '%s')", rb, CvPeek(px, cur, sizeof cur));
        }
        Sleep(20);
    }
    if (tx != INVALID_SOCKET) closesocket(tx);
    return 0;                                // F is closed by CoopStop, after every thread has left
}

// Instant dvar lookup through the engine's own Dvar_FindVar (0x431260, cdecl (const char*) -> dvar* or 0; ENGINE.md section 3).
// The call is guarded (SEH) and the result is checked: inside the image range and its name at +0 must match. 0 = not (yet) there.
static DWORD FastDvar(const char* name) {
    if (!g_buildKnown) {
        static volatile LONG warned = 0;
        if (!InterlockedExchange(&warned, 1)) LOGF("FastDvar disabled on unrecognized CoD2SP_s.exe build");
        return 0;
    }
    DWORD r = 0;
    __try { r = (DWORD)(ULONG_PTR)((void* (__cdecl*)(const char*))(ULONG_PTR)0x00431260u)(name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    if (r < 0x00400000u || r > 0x01CCA000u) return 0;
    DWORD np = 0; char nm[40];
    if (!SC(&np, (void*)(ULONG_PTR)r, 4) || np < 0x00010000u) return 0;
    RStr(np, nm, sizeof nm);
    return !strcmp(nm, name) ? r : 0;
}

// Menu control: the in-game Co-op menu sets the dvars coop_cmd ("host" | "join" | "off") and coop_ip; this thread
// applies a change of that pair. The dvars do not exist until the menu has been opened and a value set, so it looks
// for them every ~2.5 s (a scan of the game's memory, silent) and then only reads their strings (read-only).
/* Cbuf_AddText (0x41AFC0, usercall: EAX = the text, which must end with a newline): queues a console command, here "map <level>
" - exactly what
   the mission-select menu of the game does. */
static void CbufAddRaw(const char* text) {
    __asm {
        push ebx
        push esi
        push edi
        mov eax, text
        mov ecx, 0x0041AFC0
        call ecx
        pop edi
        pop esi
        pop ebx
    }
}
static char g_cbufQ[16][256];
static volatile LONG g_cbufHead = 0, g_cbufTail = 0;
static int DvarInt(const char* name, int* out);

static void CbufDrain(void) {
    if (!g_buildKnown || g_cbufHead == g_cbufTail) return;
    for (;;) {
        char cmd[256];
        EnterCriticalSection(&L);
        if (g_cbufTail == g_cbufHead) { LeaveCriticalSection(&L); break; }
        strncpy(cmd, g_cbufQ[g_cbufTail & 15], sizeof cmd - 1);
        cmd[sizeof cmd - 1] = 0;
        g_cbufTail++;
        LeaveCriticalSection(&L);
        __try { CbufAddRaw(cmd); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

static int CbufAdd(const char* text) {
    if (!g_buildKnown) {
        static volatile LONG warned = 0;
        if (!InterlockedExchange(&warned, 1)) LOGF("CbufAdd disabled on unrecognized CoD2SP_s.exe build");
        return 0;
    }
    int run = 0;
    DvarInt("sv_running", &run);
    if (run) {
        EnterCriticalSection(&L);
        if (g_cbufHead - g_cbufTail < 16) {
            strncpy(g_cbufQ[g_cbufHead & 15], text, 255);
            g_cbufQ[g_cbufHead & 15][255] = 0;
            g_cbufHead++;
            LeaveCriticalSection(&L);
            return 1;
        }
        LeaveCriticalSection(&L);
    }
    __try { CbufAddRaw(text); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return 1;
}
static int DvarInt(const char* name, int* out) {   /* int dvar through the engine lookup: value at +8; 0 = the dvar does not exist yet */
    DWORD d = FastDvar(name); DWORD v = 0;
    if (!d || !SC(&v, (void*)(ULONG_PTR)(d + 8), 4)) return 0;
    *out = (int)v; return 1;
}
/* Mission follow: the host announces the mission it is in ("M <name>" every 2 s); the guest starts the same one by itself. In a mission the proven
   script path is used (changelevel), in the menus the console command. At most once per 25 s, and never when the guest is already there. */
static int SoloMirror(void);
static int SaveBase(char* out, size_t cap);
/* START BARRIER (pause based): the script announces the mission with coop_barrier_begin; the game is paused with the console command "pause" (it stops every script
   and the whole world, no matter what the script does) and released by THIS thread, in real time, when the partner reports "ready" for the same mission and
   difficulty, or after 20 s. (Slowing the game with timescale is locked without cheats; waiting inside main() breaks the level set-up.) */
static volatile LONG g_bHold = 0, g_bPaused = 0; static LONG g_bReadyAt = 0, g_bDeadline = 0, g_bBegin = 0; static char g_bMap[48]; static int g_bSkill = 0;
static int PeerReadyState(const char* mp, int sk, DWORD since) {
    RdyEv e; EnterCriticalSection(&L); e = g_rdyPeer; LeaveCriticalSection(&L);
    if (!e.tick || GetTickCount() - e.tick >= 3000) return 0;
    if (since && (LONG)(e.tick - since) < 0) return 0;          /* a report from before this barrier began */
    return strcmp(e.map, mp) ? 2 : (e.skill == sk ? 1 : 3);
}
static int SetPaused(int on) {                       /* the engine has no "pause" command: its own pause state is the variable cl_paused (int at +8 of the dvar struct) */
    DWORD d = FastDvar("cl_paused"); DWORD v = 0;
    if (!d || !SC(&v, (void*)(ULONG_PTR)(d + 8), 4)) return 0;
    int ok = 1;
    __try { *(volatile DWORD*)(ULONG_PTR)(d + 8) = on ? 1 : 0; } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    LOGF("barrier: cl_paused %lu -> %d: %s", (unsigned long)v, on ? 1 : 0, ok ? "written" : "FAILED");
    return ok;
}
static void BarrierRelease(const char* why) {
    int p = 0; DvarInt("cl_paused", &p);
    if (g_bPaused && p) SetPaused(0);
    g_bPaused = 0; g_bHold = 0;
    LOGF("barrier: GO (%s)", why);
}
static void BarrierTick(void) {
    if (!g_bHold) return;
    LONG now = (LONG)GetTickCount();
    if (g_bPaused) {                                    /* the engine may reset cl_paused while the level comes up: put it back */
        int pp = 0; DvarInt("cl_paused", &pp);
        if (!pp) { static LONG lastLog = 0; if ((LONG)(now - lastLog) > 2000) { lastLog = now; LOGF("barrier: the engine dropped the pause, set again"); } SetPaused(1); }
    }
    if (!g_rdySet && now - g_bReadyAt >= 0) {
        EnterCriticalSection(&L); strcpy(g_rdyMap, g_bMap); g_rdySkill = g_bSkill; g_rdySet = 1; g_rdySetTick = now; LeaveCriticalSection(&L);
        LOGF("barrier: this PC is ready in '%s'", g_bMap);
    }
    if (g_rdySet) {
        int r = PeerReadyState(g_bMap, g_bSkill, (DWORD)g_bBegin);
        if (r == 1) { BarrierRelease("partner ready"); return; }
        if (r == 3) { BarrierRelease("the partner is ready, on another difficulty"); return; }
    }
    if (now - g_bDeadline >= 0) BarrierRelease("timeout, no partner report");
}
static void CurMapName(char* out, size_t cap) {          /* the name of the running mission ("" when none) */
    out[0] = 0; DWORD dm = FastDvar("mapname"); if (dm) CvPeek(dm, out, cap); out[cap - 1] = 0;
}
static void MissionFollow(int tick) {
    static LONG lastFollow = 0;
    if (g_deathLoadAt && (LONG)(GetTickCount() - g_deathLoadAt) >= 0) {   /* the delayed explicit load after the partner's death */
        char c[160]; strncpy(c, g_deathLoadCmd, sizeof c - 1); c[sizeof c - 1] = 0; g_deathLoadAt = 0;
        char nowMap[40]; CurMapName(nowMap, sizeof nowMap);
        if (g_deathLoadMap[0] && nowMap[0] && strcmp(nowMap, g_deathLoadMap)) {   /* the mission changed during the 3.5 s: a checkpoint of the old mission would load it AGAIN */
            LOGF("follow: the delayed checkpoint load is dropped: the mission changed from '%s' to '%s' meanwhile", g_deathLoadMap, nowMap);
        } else
        LOGF("follow: loading the shared checkpoint now: %s", CbufAdd(c) ? "queued" : "FAILED");
    }
    {   /* timeline of the engine's own mission state (for the earliest moment a level change can be announced) */
        static int lrun = -9; static char lmap[40]; int run = 0; DWORD dm = FastDvar("mapname"); char mp[40] = "";
        DvarInt("sv_running", &run); if (dm) CvPeek(dm, mp, sizeof mp);
        if (run != lrun || strcmp(mp, lmap)) {
            static char lastMission[48];
            if (mp[0] && strcmp(mp, lastMission)) { if (lastMission[0]) { g_curMap[0] = 0; g_curN = -1; g_curLoadName[0] = 0; } strncpy(lastMission, mp, sizeof lastMission - 1); lastMission[sizeof lastMission - 1] = 0; }
            lrun = run; strcpy(lmap, mp); LOGF("dvar watch: sv_running=%d mapname='%s'", run, mp);
            if (g_rdySet && (LONG)(GetTickCount() - (DWORD)g_rdySetTick) > 1500) { g_rdySet = 0; LOGF("barrier: the mission changed or reloaded, this PC is no longer 'ready'"); }
        }
    }
    if (g_udpSock == INVALID_SOCKET || !g_peerKnown) return;
    if (g_mode == 1) {                                         /* host: announce at every change at once, and every 2 s */
        static char lastSent[40]; static LONG lastSentMs = 0;
        int run = 0; DWORD dm = FastDvar("mapname"); char mp0[48] = "", mp[48] = "";
        if (DvarInt("sv_running", &run) && run && dm) {
            CvPeek(dm, mp0, sizeof mp0);
            /* a briefing (slide show / movie map) names the mission that follows it (level.levelToLoad in the game's own briefing scripts): the guest starts
               that mission NOW and skips the briefing, so its slower load runs in parallel with the host's briefing instead of after it */
            { static const char* const brief[][2] = { {"movie_africa", "decoytrenches"}, {"movie_eastern", "moscow"}, {"movie_europe", "duhoc_assault"},
                {"slideshow_bergstein", "bergstein"}, {"slideshow_caen", "beltot"}, {"slideshow_earlygrad", "tankhunt"}, {"slideshow_lategrad", "downtown_assault"},
                {"slideshow_libya", "libya"}, {"slideshow_rhine", "rhine"}, {"slideshow_tunisia", "toujane_ride"} };
              strcpy(mp, mp0);
              for (int bi = 0; bi < (int)(sizeof brief / sizeof brief[0]); bi++) if (!strcmp(mp0, brief[bi][0])) { strcpy(mp, brief[bi][1]); break; } }
            if (strcmp(mp, lastSent) || tick % 10 == 0) { strncpy(lastSent, mp, sizeof lastSent - 1); lastSent[sizeof lastSent - 1] = 0; lastSentMs = (LONG)GetTickCount(); }
            else mp[0] = 0;                                    /* nothing new and not the 2 s repeat */
            if (mp[0] && strncmp(mp, "movie", 5) && strncmp(mp, "slideshow", 9) && strncmp(mp, "credits", 7) && strncmp(mp, "cinematic", 9)) {
                int hs = -1; DvarInt("g_gameskill", &hs);
                char pkt[64]; int len = (hs >= 0 && hs <= 3) ? _snprintf(pkt, sizeof pkt, "M %s %d", mp, hs) : _snprintf(pkt, sizeof pkt, "M %s", mp);
                struct sockaddr_in to; memset(&to, 0, sizeof to);
                to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
                SendPeer(g_udpSock, pkt, len, &to);
                static char shown[40];
                if (strcmp(shown, mp)) { strcpy(shown, mp); LOGF("follow: announcing the mission '%s' to the guest", mp); }
            }
        }
    }
    if (g_deathPending && tick % 5 == 0) {                       /* either side: the peer died, so both continue from the last checkpoint */
        static DWORD lastDeath = 0; DWORD now = GetTickCount(); int run = 0;
        g_deathPending = 0;
        DvarInt("sv_running", &run);
        if (SoloMirror()) { LOGF("follow: the peer died: solo test (the peer is this game), the game reloads itself, nothing to do"); return; }
        if (_stricmp(g_follow, "off") && run && (!lastDeath || (DWORD)(now - lastDeath) > 6000)) {
            lastDeath = now ? now : 1;
            {   /* explicit: the guest loads coopshared (the host's checkpoint), the host its newest checkpoint; loadgame_continue read a different file */
                char cmd[160] = "loadgame_continue" ; char why[120];
                if (g_curLoadName[0]) _snprintf(cmd, sizeof cmd, "loadgame autosave/%s", g_curLoadName);
                else if (g_mode == 2) {
                    char cp[MAX_PATH], base[MAX_PATH];
                    if (SaveBase(base, sizeof base)) { _snprintf(cp, sizeof cp, "%ssave\\autosave\\coopshared.svg", base); cp[sizeof cp - 1] = 0; if (GetFileAttributesA(cp) != INVALID_FILE_ATTRIBUTES) strcpy(cmd, "loadgame autosave/coopshared"); }
                }
                _snprintf(why, sizeof why, "%s", cmd); why[sizeof why - 1] = 0;
                strncat(cmd, "\n", sizeof cmd - strlen(cmd) - 1);
                strncpy(g_deathLoadCmd, cmd, sizeof g_deathLoadCmd - 1); g_deathLoadCmd[sizeof g_deathLoadCmd - 1] = 0;
                InterlockedExchange(&g_hostFN, 0); InterlockedExchange(&g_replayIdx, -1);   /* both worlds go back to the checkpoint: what was sent after it is undone */
                CurMapName(g_deathLoadMap, sizeof g_deathLoadMap);
                g_deathLoadAt = GetTickCount() + 3500; if (!g_deathLoadAt) g_deathLoadAt = 1;   /* the explicit load of the shared checkpoint while the engine's own death screen is shown */
                InterlockedExchange(&g_peerDeathFx, 1);
                LOGF("follow: the peer died: the local player is killed by the script (the original death screen), the shared checkpoint is loaded by name in 3.5 s: %s", why);
            }
        } else LOGF("follow: the peer died: no reload (%s)", !_stricmp(g_follow, "off") ? "follow is off" : (!run ? "no mission here" : "just reloaded"));
    }
    if (g_mode == 2 && (tick % 5 == 0 || g_hostMapFresh) && g_hostMap[0]) {         /* guest */
        g_hostMapFresh = 0;
        static LONG pendSince = 0;
        LONG now = (LONG)GetTickCount();
        if (pendSince && now - pendSince > 3000) {               /* the script did not take the request (a mission without our script, e.g. a loaded save): use the console */
            char pl[40], cmd[64]; EnterCriticalSection(&L); strcpy(pl, g_pendLevel); g_pendLevel[0] = 0; LeaveCriticalSection(&L);
            pendSince = 0;
            if (pl[0]) { _snprintf(cmd, sizeof cmd, "map %s\n", pl); LOGF("follow: the script did not change the level: console command \"map %s\" %s", pl, CbufAdd(cmd) ? "queued" : "FAILED"); }
        }
        if (now - g_hostMapMs > 8000) return;
        if (!_stricmp(g_follow, "off")) return;                 /* g_follow follows the menu dvar (WIN thread) and is remembered between runs */
        char want[40]; EnterCriticalSection(&L); strcpy(want, g_hostMap); LeaveCriticalSection(&L);
        int run = 0; DWORD dm = FastDvar("mapname"); char cur[40] = "";
        DvarInt("sv_running", &run);
        if (run && dm) CvPeek(dm, cur, sizeof cur);
        if (run && !strcmp(cur, want)) return;                  /* already there */
        { static char lastTarget[40];                            /* the same target is not asked again within 25 s (it is loading); a NEW target is followed at once (after 4 s) */
          if (!strcmp(lastTarget, want) ? now - lastFollow < 25000 : now - lastFollow < 4000) return;
          strcpy(lastTarget, want); }
        lastFollow = now;
        if (run && g_txn > 0) {                                  /* a mission with our script: the script changes the level */
            EnterCriticalSection(&L); strcpy(g_pendLevel, want); LeaveCriticalSection(&L);
            pendSince = now;
            LOGF("follow: the host is in '%s', this game in '%s': changing the level by script", want, cur);
        } else {
            char cmd[64]; _snprintf(cmd, sizeof cmd, "map %s\n", want);
            LOGF("follow: the host is in '%s' (this game: %s): console command \"map %s\" %s", want, run ? cur : "no mission", want, CbufAdd(cmd) ? "queued" : "FAILED");
        }
    }
}

/* Ctrl+V in the CO-OP screen: the engine's edit field cannot paste. While the game window has the focus and Ctrl+V goes down, a clipboard text that is
   exactly an IPv4 address (spaces and line breaks around it are ignored) is written into the dvar coop_ip by the console command  set coop_ip "a.b.c.d"
   (the dvar exists once the CO-OP screen has been opened; elsewhere the key does nothing). The command is queued ~120 ms after the key so that it
   comes after the 'v' the edit field may have typed itself. */
static void PasteIpPoll(void) {
    static int wasDown = 0; static char pend[24]; static DWORD pendAt = 0;
    int down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState('V') & 0x8000);
    if (down && !wasDown) {
        wasDown = 1;
        HWND fg = GetForegroundWindow(); DWORD pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &pid);
        if (pid == GetCurrentProcessId() && FastDvar("coop_ip") && OpenClipboard(NULL)) {
            HANDLE h = GetClipboardData(CF_TEXT);
            if (h) {
                const char* s = (const char*)GlobalLock(h);
                if (s) {
                    char t[256]; size_t n = 0;
                    while (*s && n < sizeof t - 1) t[n++] = *s++;
                    t[n] = 0;
                    GlobalUnlock(h);
                    /* the first run of digits and dots that is a valid IPv4 address: "26.1.2.3", "26.1.2.3:27201", "Host IP: 26.1.2.3" all work */
                    char found[24]; found[0] = 0; size_t i = 0, tl = strlen(t);
                    while (i < tl && !found[0]) {
                        if (!((t[i] >= '0' && t[i] <= '9') || t[i] == '.')) { i++; continue; }
                        size_t j = i; while (j < tl && ((t[j] >= '0' && t[j] <= '9') || t[j] == '.')) j++;
                        size_t b = i, e = j; while (b < e && t[b] == '.') b++; while (e > b && t[e - 1] == '.') e--;
                        if (e > b && e - b < sizeof found) { memcpy(found, t + b, e - b); found[e - b] = 0; if (!ValidIPv4(found)) found[0] = 0; }
                        i = j;
                    }
                    if (found[0]) { strncpy(pend, found, sizeof pend - 1); pend[sizeof pend - 1] = 0; pendAt = GetTickCount() + 120; if (!pendAt) pendAt = 1; }
                    else LOGF("paste: no IPv4 address in the clipboard text (%d characters), ignored", (int)tl);
                }
            }
            CloseClipboard();
        }
    } else if (!down) wasDown = 0;
    if (pendAt && (LONG)(GetTickCount() - pendAt) >= 0) {
        char cmd[64]; _snprintf(cmd, sizeof cmd - 1, "set coop_ip \"%s\"\n", pend); cmd[sizeof cmd - 1] = 0;
        LOGF("paste: coop_ip <- %s (console command %s)", pend, CbufAdd(cmd) ? "queued" : "FAILED");
        pendAt = 0;
    }
}

/* Autostart (dev): coop_autostart.txt next to the exe holds a level name; the bridge queues the engine console
   command "map <name>" a few seconds after load, so a test level starts without touching the menu. This is the same
   route MissionFollow uses, and it works where "+map" on the command line does not: with the launch argument the level
   starts before the mod's builtins are registered and the co-op script stalls at its first publish. */
