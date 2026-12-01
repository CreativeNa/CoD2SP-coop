static DWORD WINAPI AUTOSTART(LPVOID p) {
    (void)p;
    char path[MAX_PATH]; PathIn(path, sizeof path, "coop_autostart.txt");
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return 0;
    char map[48] = ""; int n = 0;
    FILE* f = fopen(path, "r");
    if (!f) return 0;
    int ch;
    while ((ch = fgetc(f)) != EOF && n < (int)sizeof map - 2) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_') map[n++] = (char)ch;
        else if (n) break;
    }
    fclose(f);
    map[n] = 0;
    if (!n) { LOGF("autostart: coop_autostart.txt is empty or has no level name"); return 0; }
    SleepQ(4000);
    for (int attempt = 0; attempt < 15 && !g_quit; attempt++) {
        char cmd[80];
        _snprintf(cmd, sizeof cmd, "map %s\n", map);
        if (CbufAdd(cmd)) { LOGF("autostart: console \"map %s\" queued", map); return 0; }
        SleepQ(1000);
    }
    LOGF("autostart: could not queue \"map %s\" (the console buffer is not ready)", map);
    return 0;
}

static DWORD WINAPI CTRL(LPVOID p) {
    (void)p;
    ThreadsStart(AUTOSTART, "autostart", LOGF);
    char lastCmd[40] = "", lastIp[80] = "";
    DWORD cmdC = 0, ipC = 0;
    for (int tick = 0;; tick++) {
        for (int k = 0; k < 5; k++) { SleepQ(20); PasteIpPoll(); }   // 100 ms in all; the key is polled every 20 ms so a short Ctrl+V is not missed
        if (g_quit) return 0;
        if (g_fileMode) return 0;                       // the launcher's files drive this instance instead
        if (!cmdC || !ipC) {                            // the engine's own lookup first: instant, no memory scan
            DWORD a = cmdC ? cmdC : FastDvar("coop_cmd"), b = ipC ? ipC : FastDvar("coop_ip");
            if (a && b && (!cmdC || !ipC)) LOGF("menu: dvars found by the engine lookup (coop_cmd %08lX, coop_ip %08lX)", a, b);
            cmdC = a; ipC = b;
        }
        if ((!cmdC || !ipC) && tick % 20 == 0) {                 // fallback: scan
            Collect();
            if (!cmdC) cmdC = ResolveCvar("coop_cmd", 3);
            if (!ipC) ipC = ResolveCvar("coop_ip", 3);
            if (cmdC && ipC) LOGF("menu: dvars found (coop_cmd %08lX, coop_ip %08lX)", cmdC, ipC);
        }
        if (!cmdC) continue;
        char cmd[40], ip[80];
        CvPeek(cmdC, cmd, sizeof cmd);
        if (ipC) CvPeek(ipC, ip, sizeof ip); else ip[0] = 0;
        for (char* e = cmd + strlen(cmd); e > cmd && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
        for (char* e = ip + strlen(ip); e > ip && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
        if (!strcmp(cmd, lastCmd) && !strcmp(ip, lastIp)) continue;
        strcpy(lastCmd, cmd); strcpy(lastIp, ip);
        LOGF("menu: coop_cmd='%s' coop_ip='%s'", cmd, ip);
        /* "idle" is what the menu puts there when it opens (so the dvar exists early): no change */
        if (!_stricmp(cmd, "host")) ApplyMode(1, NULL);
        else if (!_stricmp(cmd, "join")) ApplyMode(2, ip);
        else if (!_stricmp(cmd, "off")) ApplyMode(0, NULL);
    }
}

// Borderless window: the game's window (class "CoD2") of this process loses its frame and is centered on its monitor
// at the same client size. Menu dvar coop_borderless = "on" | "off"; the choice is remembered in coop_window.txt.
// Only Win32 window calls: no engine address is involved.
static HWND g_gameWnd;
static BOOL CALLBACK FindWnd(HWND h, LPARAM l) {
    DWORD pid = 0; char cls[32];
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    GetClassNameA(h, cls, sizeof cls);
    if (strcmp(cls, "CoD2")) return TRUE;
    *(HWND*)l = h; return FALSE;
}
static LONG g_origStyle, g_origEx; static RECT g_origRect; static int g_haveOrig;
static void ApplyBorderless(int on) {
    HWND h = NULL; EnumWindows(FindWnd, (LPARAM)&h);
    if (!h || IsIconic(h)) return;
    RECT r, c; GetWindowRect(h, &r); GetClientRect(h, &c);
    LONG st = GetWindowLongA(h, GWL_STYLE), ex = GetWindowLongA(h, GWL_EXSTYLE);
    LOGF("window: %s requested; now style %08lX rect %ld,%ld %ldx%ld client %ldx%ld", on ? "borderless" : "normal",
         st, r.left, r.top, r.right - r.left, r.bottom - r.top, c.right, c.bottom);
    if (on) {
        static int fsSwitched = 0;
        int fs = 0, run = 0;
        if (!fsSwitched && !(st & WS_CAPTION) && DvarInt("r_fullscreen", &fs) && fs != 0) {
            DvarInt("sv_running", &run);
            if (!run) {
                fsSwitched = 1;
                if (CbufAdd("seta r_fullscreen 0; vid_restart\n")) {
                    LOGF("window: switching r_fullscreen 1 -> 0 (vid_restart) for flicker-free borderless");
                    return;
                }
            }
        }
        if (st & WS_CAPTION) { g_origStyle = st; g_origEx = ex; g_origRect = r; g_haveOrig = 1; }
        else {
            MONITORINFO m2; m2.cbSize = sizeof m2;
            GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &m2);
            LOGF("window: already borderless, covering the whole monitor (HWND_NOTOPMOST)");
            SetWindowPos(h, HWND_NOTOPMOST, m2.rcMonitor.left, m2.rcMonitor.top, m2.rcMonitor.right - m2.rcMonitor.left,
                         m2.rcMonitor.bottom - m2.rcMonitor.top, SWP_NOACTIVATE);
            goto done;
        }
        MONITORINFO mi; mi.cbSize = sizeof mi;
        GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
        /* the whole monitor: D3D stretches the back buffer over the client area, so no strip is left */
        int cw = mi.rcMonitor.right - mi.rcMonitor.left, ch = mi.rcMonitor.bottom - mi.rcMonitor.top;
        int x = mi.rcMonitor.left, y = mi.rcMonitor.top;
        SetWindowLongA(h, GWL_STYLE, (st & ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_BORDER | WS_DLGFRAME)) | WS_POPUP | WS_VISIBLE);
        SetWindowLongA(h, GWL_EXSTYLE, ex & ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE));
        SetWindowPos(h, HWND_NOTOPMOST, x, y, cw, ch, SWP_FRAMECHANGED | SWP_SHOWWINDOW);   /* no TOPMOST: clean Alt-Tab without flicker */
    } else {
        if (st & WS_CAPTION) { LOGF("window: already normal"); return; }
        LONG nst = g_haveOrig ? g_origStyle : (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE);
        LONG nex = g_haveOrig ? g_origEx : ex;
        SetWindowLongA(h, GWL_STYLE, nst);
        SetWindowLongA(h, GWL_EXSTYLE, nex);
        RECT w = { 0, 0, c.right, c.bottom };
        AdjustWindowRectEx(&w, (DWORD)nst, FALSE, (DWORD)nex);
        int ww = w.right - w.left, wh = w.bottom - w.top;
        if (g_haveOrig) { ww = g_origRect.right - g_origRect.left; wh = g_origRect.bottom - g_origRect.top; }
        MONITORINFO mn; mn.cbSize = sizeof mn;
        GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mn);
        /* centered on its monitor: the framed window is a few pixels wider than the screen, so splitting the excess keeps
           it off the neighbouring monitor as far as possible */
        int x = mn.rcMonitor.left + ((mn.rcMonitor.right - mn.rcMonitor.left) - ww) / 2;
        int y = g_haveOrig ? g_origRect.top : mn.rcMonitor.top;
        SetWindowPos(h, HWND_NOTOPMOST, x, y, ww, wh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
done:
    GetWindowRect(h, &r); GetClientRect(h, &c);
    LOGF("window: after: style %08lX rect %ld,%ld %ldx%ld client %ldx%ld", GetWindowLongA(h, GWL_STYLE),
         r.left, r.top, r.right - r.left, r.bottom - r.top, c.right, c.bottom);
}
/* Menu status line: the menu creates the dvar coop_status as 40 blanks, this thread repaints it in place (same rule as every
   other write: heap string only, the length is kept). */
/* language of the menu texts: the engine's loc_language (0 en, 1 fr, 2 de, 3 it, 4 es, 6 ru) -> row of COOP_TXT; anything else English */
static int CoopLang(void) {
    static DWORD d = 0; static int last = -2;
    if (!d) d = FastDvar("loc_language");
    int row = 0;
    { char lp[MAX_PATH]; PathIn(lp, sizeof lp, "coop_lang.txt"); FILE* lf = fopen(lp, "r");   /* test aid: a row number 0..5 forces the text set */
      if (lf) { int v = -1; if (fscanf(lf, "%d", &v) == 1 && v >= 0 && v <= 5) { fclose(lf); static int shown = 0; if (!shown) { shown = 1; LOGF("menu language: FORCED text set %d by coop_lang.txt", v); } return v; } fclose(lf); } }
    if (d) {
        DWORD v = 0;
        if (SC(&v, (void*)(ULONG_PTR)(d + 8), 4)) { switch ((int)v) { case 1: row = 1; break; case 2: row = 2; break; case 3: row = 3; break; case 4: row = 4; break; case 6: row = 5; break; default: row = 0; } if ((int)v != last) { LOGF("menu language: loc_language=%d -> text set %d", (int)v, row); last = (int)v; } }
    }
    return row;
}
static void PaintStatus(DWORD dv) {
    char t[64];
    double now = NowMs(); EnterCriticalSection(&L); double lr = g_lastPeerMs; LeaveCriticalSection(&L);
    int live = lr > 0 && (now - lr) < 2000.0;
    LONG m = g_mode;
    int L = CoopLang();
    int verBad = VerMismatch();
    if (g_bHold) strcpy(t, COOP_TXT[L][CT_WAITING]);       /* the loading screen shows this line while the game is held for the partner */
    else if (verBad && m != 0) strcpy(t, "VERSION MISMATCH - update both PCs");
    else if (m == 0) strcpy(t, COOP_TXT[L][CT_IDLE]);
    else if (m == 1) {
        int hello = g_helloMs && (LONG)(GetTickCount() - (DWORD)g_helloMs) < 3000;
        strcpy(t, COOP_TXT[L][!g_peerKnown ? CT_HOST_WAIT : live ? CT_HOST_CONN : hello ? CT_HOST_FOUND : CT_HOST_SILENT]);
    }
    else if (!g_peerKnown) strcpy(t, COOP_TXT[L][CT_JOIN_LOOK]);
    else if (live) _snprintf(t, sizeof t - 1, COOP_TXT[L][CT_JOIN_LINK], g_peerIp);
    else if (g_txn == 0) strcpy(t, COOP_TXT[L][CT_JOIN_START]);   /* nothing is sent before a mission runs */
    else strcpy(t, COOP_TXT[L][CT_JOIN_NOANS]);
    t[sizeof t - 1] = 0;
    char* d = CvStr(dv, 40);
    if (!d) return;
    { static char lastT[64]; if (strcmp(lastT, t)) { LOGF("status text -> '%s'", t); strcpy(lastT, t); } }   /* latency measurement: compare with the "menu: coop_cmd" line */
    char out[41]; _snprintf(out, sizeof out, "%-40.40s", t); out[40] = 0;
    __try { if (memcmp(d, out, 40)) memcpy(d, out, 40); } __except (EXCEPTION_EXECUTE_HANDLER) { LOGF("status write fault"); }
}
// ---- Raw mouse input -------------------------------------------------------------------------------------------------------------------
// The engine polls the mouse once per frame (0x44F0A0): GetCursorPos, delta against the window centre (0x825BC4 x, 0x825BBC y), SetCursorPos back
// to the centre. Both API calls go through two function pointers in the exe's data (0x56A270 GetCursorPos, 0x56A274 SetCursorPos). With raw
// input on, those two pointers are swapped for ours: GetCursorPos returns "centre + the raw movement since the last call" (unaccelerated,
// independent of the cursor, the window size and the Windows pointer speed), SetCursorPos still recentres the OS cursor. Nothing in the game's
// code is patched; the pointers are only swapped when they hold exactly user32's functions, and they are restored on stop.
#define RAW_PTR_GET 0x0056A270u
#define RAW_PTR_SET 0x0056A274u
#define RAW_CENTRE_X 0x00825BC4u
#define RAW_CENTRE_Y 0x00825BBCu
static volatile LONG g_rawDx, g_rawDy, g_rawEvents, g_rawOn;
static DWORD g_rawOrigGet, g_rawOrigSet;
static HANDLE g_rawThread; static DWORD g_rawThreadId;

static LRESULT CALLBACK RawWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_INPUT) {
        UINT sz = 0;
        GetRawInputData((HRAWINPUT)l, RID_INPUT, NULL, &sz, sizeof(RAWINPUTHEADER));
        if (sz && sz <= 256) {
            BYTE buf[256];
            if (GetRawInputData((HRAWINPUT)l, RID_INPUT, buf, &sz, sizeof(RAWINPUTHEADER)) == sz) {
                RAWINPUT* ri = (RAWINPUT*)buf;
                if (ri->header.dwType == RIM_TYPEMOUSE && !(ri->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                    InterlockedExchangeAdd(&g_rawDx, ri->data.mouse.lLastX);
                    InterlockedExchangeAdd(&g_rawDy, ri->data.mouse.lLastY);
                    InterlockedIncrement(&g_rawEvents);
                }
            }
        }
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}
static DWORD WINAPI RAWTHREAD(LPVOID p) {
    (void)p;
    WNDCLASSA wc; memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = RawWndProc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "coop_rawmouse_sink";
    RegisterClassA(&wc);
    HWND h = CreateWindowExA(0, wc.lpszClassName, "", WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    if (!h) { LOGF("raw mouse: window creation failed (%lu)", GetLastError()); return 1; }
    RAWINPUTDEVICE rid; rid.usUsagePage = 1; rid.usUsage = 2; rid.dwFlags = RIDEV_INPUTSINK; rid.hwndTarget = h;
    if (!RegisterRawInputDevices(&rid, 1, sizeof rid)) { LOGF("raw mouse: RegisterRawInputDevices failed (%lu)", GetLastError()); DestroyWindow(h); return 1; }
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    rid.dwFlags = RIDEV_REMOVE; rid.hwndTarget = NULL; RegisterRawInputDevices(&rid, 1, sizeof rid);
    DestroyWindow(h); UnregisterClassA(wc.lpszClassName, wc.hInstance);
    return 0;
}
static BOOL WINAPI MyGetCursorPos(LPPOINT pt) {
    DWORD cx = 0, cy = 0;
    SC(&cx, (void*)(ULONG_PTR)RAW_CENTRE_X, 4); SC(&cy, (void*)(ULONG_PTR)RAW_CENTRE_Y, 4);
    LONG dx = InterlockedExchange(&g_rawDx, 0), dy = InterlockedExchange(&g_rawDy, 0);
    if (pt) { pt->x = (LONG)cx + dx; pt->y = (LONG)cy + dy; }
    return TRUE;
}
static BOOL WINAPI MySetCursorPos(int x, int y) { return SetCursorPos(x, y); }
static int RemoveRaw(void) {   /* 1 = the raw-input thread is gone (or was never there); 0 = it is still running */
    EnterCriticalSection(&L);
    if (!g_rawOn) { LeaveCriticalSection(&L); return 1; }
    DWORD old;
    if (VirtualProtect((void*)(ULONG_PTR)RAW_PTR_GET, 8, PAGE_READWRITE, &old)) {
        *(DWORD*)(ULONG_PTR)RAW_PTR_GET = g_rawOrigGet; *(DWORD*)(ULONG_PTR)RAW_PTR_SET = g_rawOrigSet;
        VirtualProtect((void*)(ULONG_PTR)RAW_PTR_GET, 8, old, &old);
    }
    g_rawOn = 0;
    HANDLE th = g_rawThread;
    DWORD tid = g_rawThreadId;
    g_rawThread = NULL;
    g_rawThreadId = 0;
    LeaveCriticalSection(&L);
    if (th) {
        PostThreadMessageA(tid, WM_QUIT, 0, 0);
        DWORD w = WaitForSingleObject(th, 2000);
        if (w != WAIT_OBJECT_0) {
            EnterCriticalSection(&L);
            g_rawThread = th; g_rawThreadId = tid;
            LeaveCriticalSection(&L);
            LOGF("raw mouse: the thread did not stop, the DLL must stay loaded");
            return 0;   /* never free the DLL under a running thread */
        }
        CloseHandle(th);
    }
    LOGF("raw mouse: off (pointers restored, %ld raw events seen)", (long)g_rawEvents);
    return 1;
}
static void InstallRaw(void) {
    EnterCriticalSection(&L);
    if (g_rawOn) { LeaveCriticalSection(&L); return; }
    HMODULE u = GetModuleHandleA("user32.dll");
    DWORD wantGet = (DWORD)(ULONG_PTR)GetProcAddress(u, "GetCursorPos"), wantSet = (DWORD)(ULONG_PTR)GetProcAddress(u, "SetCursorPos");
    DWORD curGet = 0, curSet = 0;
    if (!SC(&curGet, (void*)(ULONG_PTR)RAW_PTR_GET, 4) || !SC(&curSet, (void*)(ULONG_PTR)RAW_PTR_SET, 4)) {
        LeaveCriticalSection(&L);
        LOGF("raw mouse: engine pointers unreadable, not installed");
        return;
    }
    if (curGet != wantGet || curSet != wantSet) {
        LeaveCriticalSection(&L);
        LOGF("raw mouse: NOT installed, the engine pointers are not user32's functions (GetCursorPos engine %08lX user32 %08lX, SetCursorPos engine %08lX user32 %08lX)", curGet, wantGet, curSet, wantSet);
        return;
    }
    g_rawOrigGet = curGet; g_rawOrigSet = curSet; g_rawDx = g_rawDy = 0; g_rawEvents = 0;
    HANDLE th = CreateThread(0, 0, RAWTHREAD, 0, 0, &g_rawThreadId);
    if (!th) { LeaveCriticalSection(&L); LOGF("raw mouse: thread failed"); return; }
    DWORD old;
    if (!VirtualProtect((void*)(ULONG_PTR)RAW_PTR_GET, 8, PAGE_READWRITE, &old)) {
        DWORD tid = g_rawThreadId;
        g_rawThreadId = 0;
        LeaveCriticalSection(&L);
        LOGF("raw mouse: VirtualProtect failed (%lu)", GetLastError());
        PostThreadMessageA(tid, WM_QUIT, 0, 0);
        WaitForSingleObject(th, 1000);
        CloseHandle(th);
        return;
    }
    *(DWORD*)(ULONG_PTR)RAW_PTR_GET = (DWORD)(ULONG_PTR)MyGetCursorPos; *(DWORD*)(ULONG_PTR)RAW_PTR_SET = (DWORD)(ULONG_PTR)MySetCursorPos;
    VirtualProtect((void*)(ULONG_PTR)RAW_PTR_GET, 8, old, &old);
    g_rawThread = th;
    g_rawOn = 1;
    LeaveCriticalSection(&L);
    LOGF("raw mouse: ON (engine pointers swapped; raw input registered)");
}

/* ---- shared checkpoints (both directions) ----
   WHOEVER reaches a checkpoint first writes it: each PC watches its own autosave folder (main\players\<id>\save\autosave\*.svg, ~2 MB) and sends every
   new checkpoint to the other PC over TCP (port 27203); the receiver writes it to coopshared.svg, over the file its sv_lastSaveGame points to and over
   save\<map>.svg. A checkpoint older than the newest one this PC already knows (same map, lower number: "map.svg" = 0, "map-1.svg" = 1, ...) is ignored,
   and a file whose content is what was just received is never sent back (CRC). After a death both PCs load the newest known checkpoint by name. */
#define SAVE_PORT 27203
#define SAVE_MAX  (12 * 1024 * 1024)

static unsigned long Crc32Buf(const unsigned char* d, size_t n) {
    static unsigned long t[256]; static int init = 0;
    if (!init) { for (unsigned long i = 0; i < 256; i++) { unsigned long c = i; for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320UL ^ (c >> 1) : c >> 1; t[i] = c; } init = 1; }
    unsigned long c = 0xFFFFFFFFUL;
    for (size_t i = 0; i < n; i++) c = t[(c ^ d[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFUL;
}

static int SaveBase(char* out, size_t cap) {          /* <game>\main\players\<profile id>\ */
    char p[MAX_PATH], id[48] = ""; PathIn(p, sizeof p, "main\\players\\active.txt");
    FILE* f = fopen(p, "r"); if (!f) return 0;
    if (fgets(id, sizeof id, f)) { size_t n = strlen(id); while (n && (id[n - 1] == '\r' || id[n - 1] == '\n' || id[n - 1] == ' ')) id[--n] = 0; }
    fclose(f);
    if (!id[0]) return 0;
    for (const char* c = id; *c; c++) if (!((*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || *c == '_' || *c == '-')) return 0;
    _snprintf(out, cap, "%smain\\players\\%s\\", g_dir, id); out[cap - 1] = 0;
    return 1;
}

static void CkptParse(const char* nm, char* map, size_t cap, int* n) {   /* "newvillers-1" -> map "newvillers", n 1; "newvillers" -> n 0 */
    strncpy(map, nm, cap - 1); map[cap - 1] = 0; *n = 0;
    char* dash = strrchr(map, '-');
    if (dash && dash[1] >= '0' && dash[1] <= '9') { *n = atoi(dash + 1); *dash = 0; }
}

static int SaveSendBuf(const char* name, const char* buf, long sz) {   /* header line + bytes; 1 = written, 2 = receiver already has a newer one, 0 = retry */
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return 0;
    u_long nb = 1; ioctlsocket(s, FIONBIO, &nb);
    struct sockaddr_in to; memset(&to, 0, sizeof to);
    to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons(SAVE_PORT);
    connect(s, (struct sockaddr*)&to, sizeof to);
    fd_set w; FD_ZERO(&w); FD_SET(s, &w); struct timeval tv; tv.tv_sec = 5; tv.tv_usec = 0;
    int ok = select(0, NULL, &w, NULL, &tv) > 0;
    if (ok) {
        int err = 0, el = sizeof err;
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&err, &el);
        if (err) ok = 0;
    }
    unsigned long crc = Crc32Buf((const unsigned char*)buf, (size_t)sz);
    if (ok) {
        nb = 0; ioctlsocket(s, FIONBIO, &nb);
        DWORD tmo = 15000; setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tmo, sizeof tmo);
        /* The CRC is optional for older receivers: sscanf("%79s %ld") still accepts the extra field.
           A new receiver answers "OK <crc>" / "OK IGN" / "ERR ..."; an older one just closes. */
        char hdr[160]; int hl = _snprintf(hdr, sizeof hdr - 1, "COOPSAVE %s %ld %08lX\n", name, sz, crc);
        ok = hl > 0 && send(s, hdr, hl, 0) == hl;
        long sent = 0;
        while (ok && sent < sz) { int n = send(s, buf + sent, (int)(sz - sent > 32768 ? 32768 : sz - sent), 0); if (n <= 0) ok = 0; else sent += n; }
        if (ok) {
            DWORD rtmo = 5000; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&rtmo, sizeof rtmo);
            char ack[128]; int an = recv(s, ack, sizeof ack - 1, 0);
            if (an > 0) {
                ack[an] = 0;
                ok = SecSaveAck(ack, crc);                       /* 1 written / 2 ignored (newer here) / 0 retry */
            } else if (an == 0) {
                /* An older receiver has no ACK and closes after writing. The old protocol only
                   refused malformed files, so a clean close is treated as legacy success. */
                ok = 1;
            } else ok = 0;                                       /* timeout: retry */
        }
    }
    closesocket(s);
    return ok;
}

static void SaveReply(SOCKET c, int ok, unsigned long crc, const char* why) {   /* 0 = ERR, 1 = OK <crc>, 2 = OK IGN (a newer checkpoint exists here) */
    char r[128]; int n;
    if (ok == 2) n = _snprintf(r, sizeof r - 1, "OK IGN\n");
    else if (ok) n = _snprintf(r, sizeof r - 1, "OK %08lX\n", crc);
    else n = _snprintf(r, sizeof r - 1, "ERR %s\n", why && why[0] ? why : "refused");
    if (n > 0) send(c, r, n, 0);
}

/* F16: receiving a saved game is a trust decision. It stays enabled by default because the shared
   checkpoint is a core feature, but a player can set `coop_accept_saves off` (config or console)
   and then no received .svg is written into the save folder at all. */
static int AcceptSaves(void) {
    DWORD d = FastDvar("coop_accept_saves");
    if (!d) return 1;                                   /* an older config does not have the dvar */
    char v[16] = ""; CvPeek(d, v, sizeof v);
    for (char* e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'); ) *--e = 0;
    return !(!_stricmp(v, "off") || !strcmp(v, "0"));
}

static void SaveReceive(SOCKET c) {                    /* one incoming checkpoint; ACK only after a complete write */
    DWORD tmo = 10000; setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tmo, sizeof tmo);
    DWORD deadline = GetTickCount() + 30000;
    char hdr[160]; int hl = 0;
    while (hl < (int)sizeof hdr - 1) {
        if (g_quit || (LONG)(GetTickCount() - deadline) > 0) return;
        char ch; if (recv(c, &ch, 1, 0) != 1) return; if (ch == '\n') break; hdr[hl++] = ch;
    }
    hdr[hl] = 0;
    char nm[80]; long sz = 0; unsigned long hcrc = 0;
    int fields = sscanf(hdr, "COOPSAVE %79s %ld %lx", nm, &sz, &hcrc);
    if (fields < 2 || sz <= 0 || sz > SAVE_MAX) { LOGF("checkpoint refused: bad header"); SaveReply(c, 0, 0, "bad header"); return; }
    for (const char* q = nm; *q; q++) if (!((*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') || *q == '_' || *q == '-')) { SaveReply(c, 0, 0, "bad name"); return; }
    if (SecReservedName(nm)) { LOGF("checkpoint refused: %s is a Windows device name", nm); SaveReply(c, 0, 0, "device name"); return; }          /* audit F13 */
    if (!AcceptSaves()) { LOGF("checkpoint %s ignored: coop_accept_saves is off", nm); SaveReply(c, 2, 0, NULL); return; }
    char* buf = (char*)malloc((size_t)sz); if (!buf) { SaveReply(c, 0, 0, "out of memory"); return; }
    long got = 0;
    while (got < sz) {
        if (g_quit || (LONG)(GetTickCount() - deadline) > 0) break;
        int n = recv(c, buf + got, (int)(sz - got > 65536 ? 65536 : sz - got), 0);
        if (n <= 0) break;
        got += n;
    }
    if (got != sz) { LOGF("checkpoint %s: receive incomplete (%ld of %ld bytes)", nm, got, sz); free(buf); SaveReply(c, 0, 0, "short body"); return; }
    if (!SecSvgOk((const unsigned char*)buf, sz)) {                      /* audit F3: only what looks like a saved game of this game is written to the save folder */
        LOGF("checkpoint %s refused: it does not look like a saved game of this game (%ld bytes)", nm, sz); free(buf); SaveReply(c, 0, 0, "not a saved game"); return;
    }
    unsigned long crc = Crc32Buf((const unsigned char*)buf, (size_t)sz);
    if (fields >= 3 && hcrc != 0 && hcrc != crc) {
        LOGF("checkpoint %s refused: crc mismatch (header %08lX, body %08lX)", nm, hcrc, crc); free(buf); SaveReply(c, 0, 0, "crc mismatch"); return;
    }
    char rmap[96]; int rn; CkptParse(nm, rmap, sizeof rmap, &rn);
    {   /* F16: the mission inside the file must be the mission in its name (moscow-1 -> moscow) */
        char hmap[40] = "";
        if (!SecSvgMission((const unsigned char*)buf, sz, hmap, sizeof hmap) || !SecMapMatches(hmap, rmap)) {
            LOGF("checkpoint %s refused: file name map '%s' does not match the saved mission '%s'", nm, rmap, hmap);
            free(buf); SaveReply(c, 0, 0, "map mismatch"); return;
        }
    }
    /* the guest takes EVERY checkpoint of the host: the "-N" counters of the two PCs are not comparable (the guest numbered its own saves 1..12 while the host was at 9 far ahead,
       so the host's tankhunt-9 was thrown away and a death reloaded the guest's own early save) */
    if (g_mode != 2 && g_curMap[0] && !strcmp(rmap, g_curMap) && rn < g_curN) {      /* older than what this PC already has for this map */
        LOGF("checkpoint %s ignored: older than %s-%d that this PC already has", nm, g_curMap, g_curN); free(buf); SaveReply(c, 2, 0, NULL); return;
    }
    char base[MAX_PATH]; if (!SaveBase(base, sizeof base)) { LOGF("checkpoint %s: no profile folder", nm); free(buf); SaveReply(c, 0, 0, "no profile"); return; }
    char tmp[MAX_PATH], shared[MAX_PATH];
    _snprintf(tmp, sizeof tmp, "%ssave\\autosave\\coopshared.tmp", base); tmp[sizeof tmp - 1] = 0;
    _snprintf(shared, sizeof shared, "%ssave\\autosave\\coopshared.svg", base); shared[sizeof shared - 1] = 0;
    FILE* f = fopen(tmp, "wb");
    if (!f) { LOGF("checkpoint %s: cannot write %s", nm, tmp); free(buf); SaveReply(c, 0, 0, "cannot write"); return; }
    size_t wr = fwrite(buf, 1, (size_t)sz, f); fclose(f); free(buf);
    if (wr != (size_t)sz) { LOGF("checkpoint %s: write failed", nm); DeleteFileA(tmp); SaveReply(c, 0, 0, "write failed"); return; }
    /* every place the engine may reload from: coopshared.svg (loaded by name), the file sv_lastSaveGame points to, the profile save of the map */
    char last[96] = ""; DWORD dl = FastDvar("sv_lastSaveGame"); if (dl) CvPeek(dl, last, sizeof last);
    char target[MAX_PATH] = ""; int okTarget = 0;
    if (!strncmp(last, "players", 7) && (last[7] == '\\' || last[7] == '/') && !strstr(last, "..") && strlen(last) > 4 && !_stricmp(last + strlen(last) - 4, ".svg")) {
        okTarget = 1;
        for (const char* q = last; *q; q++) if (!((*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') || *q == '_' || *q == '-' || *q == '.' || *q == '\\' || *q == '/')) okTarget = 0;
        if (okTarget) { _snprintf(target, sizeof target, "%smain\\%s", g_dir, last); target[sizeof target - 1] = 0; for (char* q = target; *q; q++) if (*q == '/') *q = '\\'; }
    }
    char perMap[MAX_PATH]; _snprintf(perMap, sizeof perMap, "%ssave\\%s.svg", base, rmap); perMap[sizeof perMap - 1] = 0;
    char prev[MAX_PATH]; _snprintf(prev, sizeof prev, "%ssave\\autosave\\coopshared.prev.svg", base); prev[sizeof prev - 1] = 0;
    int backed = (GetFileAttributesA(shared) == INVALID_FILE_ATTRIBUTES) ? -1 : (CopyFileA(shared, prev, TRUE) ? 1 : 0);
    int a = MoveFileExA(tmp, shared, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) ? 1 : 0;
    if (!a) { LOGF("checkpoint %s: cannot replace coopshared.svg (error %lu)", nm, GetLastError()); DeleteFileA(tmp); SaveReply(c, 0, 0, "cannot replace"); return; }
    /* The shared file exists now. Only at this point is it safe to advertise it as the file
       loadgame/autosave may use. Copies below are best-effort for the engine's own reload. */
    g_lastRecvCrc = crc;                                /* set BEFORE the copies: the scanner must see these files as "received", never as new */
    int b2 = okTarget ? (CopyFileA(shared, target, FALSE) ? 1 : 0) : -1;
    int c2 = CopyFileA(shared, perMap, FALSE) ? 1 : 0;
    strncpy(g_curMap, rmap, sizeof g_curMap - 1); g_curMap[sizeof g_curMap - 1] = 0; g_curN = rn;
    strcpy(g_curLoadName, "coopshared");
    LOGF("checkpoint received: %s (%ld bytes, crc32 %08lX) -> coopshared.svg ok (previous %s); last save '%s' %s; save\\%s.svg %s", nm, sz, crc,
         backed < 0 ? "absent" : (backed ? "kept in coopshared.prev.svg" : "NOT backed up"),
         last[0] ? last : "(unknown)", b2 < 0 ? "left alone" : (b2 ? "replaced" : "NOT replaced"), rmap, c2 ? "replaced" : "NOT replaced");
    SaveReply(c, 1, crc, NULL);
}

static DWORD WINAPI SAVESYNC(LPVOID p) {
    (void)p;
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls != INVALID_SOCKET) {
        BOOL one = 1; setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
        struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = htons(SAVE_PORT);
        u_long nb = 1;
        if (bind(ls, (struct sockaddr*)&a, sizeof a) == 0 && listen(ls, 2) == 0) ioctlsocket(ls, FIONBIO, &nb);
        else { closesocket(ls); ls = INVALID_SOCKET; }
    }
    char lastName[96] = ""; FILETIME lastTime; memset(&lastTime, 0, sizeof lastTime);
    char pendName[96] = ""; FILETIME pendTime; memset(&pendTime, 0, sizeof pendTime); DWORD pendSize = 0;
    char retryName[96] = ""; DWORD retryAt = 0; int retryCount = 0;   /* a failed send is retried; it is never marked as handled */
    int first = 1, linkPrev = 0;
    for (int tick = 0;; tick++) {
        SleepQ(100);
        if (g_quit) break;
        if (ls != INVALID_SOCKET) {                         /* both PCs take what the other sends (not in the solo test unless a test file is sent) */
            struct sockaddr_in ra; int ral = sizeof ra; memset(&ra, 0, sizeof ra);
            SOCKET c = accept(ls, (struct sockaddr*)&ra, &ral);
            if (c != INVALID_SOCKET) {
                /* only the linked partner (or this PC itself in the solo test) may send a checkpoint: a file written into the save folder must never come from a stranger */
                int fromPeer = g_peerKnown && ra.sin_addr.s_addr == g_peerAddr;
                int fromSelf = ra.sin_addr.s_addr == htonl(INADDR_LOOPBACK) && (TestMode() || LOOPBACK_OK);   /* audit F12 */
                if (g_mode == 1 && fromPeer && !fromSelf) LOGF("checkpoint from the guest ignored (checkpoints are host-authoritative)");
                else if ((g_mode == 1 || g_mode == 2) && (fromPeer || fromSelf)) { u_long b = 0; ioctlsocket(c, FIONBIO, &b); SaveReceive(c); }
                else LOGF("checkpoint connection from %s refused (not the linked partner)", inet_ntoa(ra.sin_addr));
                closesocket(c);
            }
        }
        int linked = ((g_mode == 1 || g_mode == 2) && g_peerKnown && !SoloMirror());
        if (!linked) { linkPrev = 0; first = 1; continue; }
        if (!linkPrev) { linkPrev = 1; first = 1; }
        if (tick % 10 != 0) continue;                       /* look at the own autosave folder once a second */
        char base[MAX_PATH], pat[MAX_PATH];
        if (!SaveBase(base, sizeof base)) continue;
        _snprintf(pat, sizeof pat, "%ssave\\autosave\\*.svg", base); pat[sizeof pat - 1] = 0;
        WIN32_FIND_DATAA fd; HANDLE h = FindFirstFileA(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        char bestName[96] = ""; FILETIME bestTime; memset(&bestTime, 0, sizeof bestTime); DWORD bestSize = 0;
        do {
            if (!_stricmp(fd.cFileName, "coopshared.svg") || !_stricmp(fd.cFileName, "coopshared.prev.svg")) continue;   /* our files, never send back */
            if (CompareFileTime(&fd.ftLastWriteTime, &bestTime) > 0) { bestTime = fd.ftLastWriteTime; bestSize = fd.nFileSizeLow; strncpy(bestName, fd.cFileName, sizeof bestName - 1); bestName[sizeof bestName - 1] = 0; }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
        if (!bestName[0]) continue;
        if (!strcmp(bestName, lastName) && CompareFileTime(&bestTime, &lastTime) == 0) continue;     /* already acknowledged */
        if (!strcmp(bestName, retryName) && (LONG)(GetTickCount() - retryAt) < 0) continue;           /* wait before the next attempt */
        /* checkpoints are HOST-authoritative: the guest never sends its own autosaves. With the trigger/flag mirror the guest's script autosaves at the guest's place
           (e.g. its spawn) and that save used to replace the host's progress, so a death sent both PCs back to the start of the mission */
        if (g_mode == 2 && !SoloMirror()) { strcpy(lastName, bestName); lastTime = bestTime; continue; }
        if (first) {                                                                                   /* at the link: only the HOST offers its newest, and only if it belongs to the running mission */
            first = 0;
            int send = 0; DWORD dm = FastDvar("mapname"); char mp[40] = "";
            if (g_mode == 1 && dm) { CvPeek(dm, mp, sizeof mp); if (mp[0] && !_strnicmp(bestName, mp, strlen(mp))) send = 1; }
            if (!send) { strcpy(lastName, bestName); lastTime = bestTime; continue; }
        }
        if (!(!strcmp(bestName, pendName) && CompareFileTime(&bestTime, &pendTime) == 0 && bestSize == pendSize)) {   /* wait until it has been unchanged for a full second */
            strcpy(pendName, bestName); pendTime = bestTime; pendSize = bestSize; continue;
        }
        char path[MAX_PATH]; _snprintf(path, sizeof path, "%ssave\\autosave\\%s", base, bestName); path[sizeof path - 1] = 0;
        char nm[96]; strncpy(nm, bestName, sizeof nm - 1); nm[sizeof nm - 1] = 0; char* dot = strrchr(nm, '.'); if (dot) *dot = 0;
        FILE* f = fopen(path, "rb"); if (!f) continue;
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        char* buf = (sz > 0 && sz <= SAVE_MAX) ? (char*)malloc((size_t)sz) : NULL;
        size_t got = buf ? fread(buf, 1, (size_t)sz, f) : 0; fclose(f);
        if (!buf || got != (size_t)sz) { free(buf); continue; }
        unsigned long crc = Crc32Buf((const unsigned char*)buf, (size_t)sz);
        char smap[96]; int sn; CkptParse(nm, smap, sizeof smap, &sn);
        if (crc == g_lastRecvCrc) { strcpy(lastName, bestName); lastTime = bestTime; free(buf); continue; }   /* this is the file we just received (echo) */
        if (g_curMap[0] && !strcmp(smap, g_curMap) && sn < g_curN) { LOGF("checkpoint %s not sent: older than %s-%d that this PC already has", nm, g_curMap, g_curN); strcpy(lastName, bestName); lastTime = bestTime; free(buf); continue; }
        int okS = SaveSendBuf(nm, buf, sz);
        free(buf);
        if (okS == 2) {
            /* The other PC already has a newer checkpoint for this map; do not regress our own
               load name or the replay list because of this older file. */
            LOGF("checkpoint %s ignored by the other PC (it already has a newer one)", nm);
            strcpy(lastName, bestName); lastTime = bestTime; retryName[0] = 0; retryCount = 0;
            continue;
        }
        if (!okS) {
            /* Do not mark it as sent. The next tick retries the same file; a newer autosave still wins. */
            if (strcmp(retryName, bestName)) { strcpy(retryName, bestName); retryCount = 0; }
            retryCount++;
            retryAt = GetTickCount() + (retryCount >= 3 ? 30000 : 5000);
            LOGF("checkpoint %s NOT sent (no ACK; other PC offline or firewall blocks TCP 27203), retry #%d in %d s", nm, retryCount, retryCount >= 3 ? 30 : 5);
            continue;
        }
        strcpy(lastName, bestName); lastTime = bestTime; retryName[0] = 0; retryCount = 0;
        LOGF("checkpoint sent: %s (%ld bytes, crc32 %08lX) acknowledged", nm, sz, crc);
        if (g_mode == 1) { InterlockedExchange(&g_hostFN, 0); InterlockedExchange(&g_replayIdx, -1); }   /* what was sent before is inside this checkpoint now */
        strncpy(g_curMap, smap, sizeof g_curMap - 1); g_curMap[sizeof g_curMap - 1] = 0; g_curN = sn;
        strncpy(g_curLoadName, nm, sizeof g_curLoadName - 1); g_curLoadName[sizeof g_curLoadName - 1] = 0;
        {   /* this PC reloads the same checkpoint after its own death: its per-map save gets it too */
            char pm[MAX_PATH]; _snprintf(pm, sizeof pm, "%ssave\\%s.svg", base, smap); pm[sizeof pm - 1] = 0;
            CopyFileA(path, pm, FALSE);
        }
    }
    if (ls != INVALID_SOCKET) closesocket(ls);
    return 0;
}

// ---- The "waiting for the other player" notice: a small top-most window of OUR OWN above the game window. The game draws nothing of its own on the loading
// screen and while it is held, so the engine cannot show this; a Win32 window does not depend on the engine. Click-through, never takes the focus.
static HWND g_ovl;
static int g_ovlReg = 0;
static LRESULT CALLBACK OvlProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT r; GetClientRect(h, &r);
        HBRUSH br = CreateSolidBrush(RGB(6, 6, 6)); FillRect(dc, &r, br); DeleteObject(br);
        const COLORREF gold = RGB(214, 158, 38);
        HBRUSH gb = CreateSolidBrush(gold);
        RECT top = { 0, 0, r.right, 2 }, bot = { 0, r.bottom - 2, r.right, r.bottom }, sep = { 36, 40, r.right - 36, 42 };
        FillRect(dc, &top, gb); FillRect(dc, &bot, gb); FillRect(dc, &sep, gb); DeleteObject(gb);
        int L = CoopLang(); DWORD cs = (L == 5) ? RUSSIAN_CHARSET : ANSI_CHARSET;
        HFONT f1 = CreateFontA(-24, 0, 0, 0, FW_NORMAL, 0, 0, 0, cs, 0, 0, CLEARTYPE_QUALITY, 0, "Palatino Linotype");
        HFONT f2 = CreateFontA(-22, 0, 0, 0, FW_NORMAL, 0, 0, 0, cs, 0, 0, CLEARTYPE_QUALITY, 0, "Palatino Linotype");
        SetBkMode(dc, TRANSPARENT);
        HGDIOBJ old = SelectObject(dc, f1);
        RECT hr = { 0, 8, r.right, 38 }; SetTextColor(dc, gold); DrawTextA(dc, "CO-OP", -1, &hr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, f2);
        RECT tr = { 12, 46, r.right - 12, r.bottom - 6 }; SetTextColor(dc, RGB(244, 244, 244));
        DrawTextA(dc, COOP_TXT[L][CT_WAITING], -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, old); DeleteObject(f1); DeleteObject(f2);
        EndPaint(h, &ps); return 0;
    }
    return DefWindowProcA(h, m, w, l);
}
static void OverlayTick(void) {          /* called by the WIN thread every 100 ms; it owns the window, so it also pumps its messages */
    int want = g_bHold ? 1 : 0;
    if (want && !g_ovl) {
        HWND gw = NULL; EnumWindows(FindWnd, (LPARAM)&gw);
        if (!gw) return;
        if (!g_ovlReg) { WNDCLASSA wc; memset(&wc, 0, sizeof wc); wc.lpfnWndProc = OvlProc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "CoopWaitOvl"; wc.hCursor = LoadCursor(NULL, IDC_ARROW); RegisterClassA(&wc); g_ovlReg = 1; }
        RECT r; GetWindowRect(gw, &r);
        int w = 560, h = 96, x = r.left + ((r.right - r.left) - w) / 2, y = r.top + (int)((r.bottom - r.top) * 0.78) - h / 2;
        g_ovl = CreateWindowExA(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, "CoopWaitOvl", "", WS_POPUP, x, y, w, h, NULL, NULL, GetModuleHandleA(NULL), NULL);
        if (g_ovl) { SetLayeredWindowAttributes(g_ovl, 0, 225, LWA_ALPHA); ShowWindow(g_ovl, SW_SHOWNOACTIVATE); UpdateWindow(g_ovl); LOGF("barrier: notice window shown"); }
        else LOGF("barrier: notice window could not be created (error %lu)", GetLastError());
    } else if (!want && g_ovl) {
        DestroyWindow(g_ovl); g_ovl = NULL; LOGF("barrier: notice window removed");
    }
    if (g_ovl) { MSG msg; while (PeekMessageA(&msg, g_ovl, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); } }
}
static DWORD WINAPI WIN(LPVOID p) {
    (void)p;
    char path[MAX_PATH], want[8] = "off", lastDv[8] = "", applied[8] = "";
    PathIn(path, sizeof path, "coop_window.txt");
    FILE* f = fopen(path, "r");
    if (f) { char b[16] = ""; if (fgets(b, sizeof b, f) && !_strnicmp(b, "on", 2)) strcpy(want, "on"); fclose(f); }
    char mpath[MAX_PATH], mwant[8] = "off", mlast[8] = "", mapplied[8] = "off";
    PathIn(mpath, sizeof mpath, "coop_mouse.txt");
    FILE* mf = fopen(mpath, "r");
    if (mf) { char b[16] = ""; if (fgets(b, sizeof b, mf) && !_strnicmp(b, "on", 2)) strcpy(mwant, "on"); fclose(mf); }
    DWORD dv = 0, dst = 0, dmouse = 0, dfollow = 0;
    int g_f8Down = 0, g_f7Down = 0, g_f5Down = 0, g_f9Down = 0;
    PrefsLoad();
    for (int tick = 0;; tick++) {
        SleepQ(100);
        OverlayTick();
        if (g_quit) {
            if (g_ovl) { DestroyWindow(g_ovl); g_ovl = NULL; }
            if (g_ovlReg) { UnregisterClassA("CoopWaitOvl", GetModuleHandleA(NULL)); g_ovlReg = 0; }
            RemoveRaw();
            return 0;
        }
        if ((GetAsyncKeyState(VK_F8) & 0x8000) && !g_f8Down) {   /* F8: go to the partner (only while the game window is in front) */
            HWND gw = NULL; EnumWindows(FindWnd, (LPARAM)&gw);
            if (gw && GetForegroundWindow() == gw) { g_tpPending = 1; LOGF("teleport: F8 pressed, going to the partner"); }
            g_f8Down = 1;
        } else if (!(GetAsyncKeyState(VK_F8) & 0x8000)) g_f8Down = 0;
        /* F7 (guest only): take the host's world. The host's latest checkpoint (coopshared.svg, written whenever the host autosaves) is loaded exactly as after a death:
           the whole world, objectives and mission chapter of the host come over; the guest appears where the host saved. Only while the game window is in front. */
        if ((GetAsyncKeyState(VK_F7) & 0x8000) && !g_f7Down) {
            g_f7Down = 1;
            HWND gw = NULL; EnumWindows(FindWnd, (LPARAM)&gw);
            if (GetTickCount() - g_f7Last < 6000) { /* a load is under way: no second one (a held key repeated it every 0.2 s) */ }
            else if (gw && GetForegroundWindow() == gw) {
                int run = 0; DvarInt("sv_running", &run);
                char base[MAX_PATH], cp[MAX_PATH];
                if (g_mode != 2) { /* guest-only key: ignore silently on host to avoid log spam */ }
                else if (!run) LOGF("resync: F7 pressed, but no mission is running here");
                else if (!SaveBase(base, sizeof base)) LOGF("resync: F7 pressed, the save folder is unknown");
                else {
                    _snprintf(cp, sizeof cp, "%ssave\\autosave\\coopshared.svg", base); cp[sizeof cp - 1] = 0;
                    if (GetFileAttributesA(cp) == INVALID_FILE_ATTRIBUTES) LOGF("resync: F7 pressed, but the host has not sent a checkpoint yet");
                    else {
                        int q = CbufAdd("loadgame autosave/coopshared\n");
                        LOGF("resync: F7 pressed, loading the host's latest checkpoint: %s", q ? "queued" : "FAILED");
                        if (q) { g_f7Last = GetTickCount(); g_qAt[0] = g_f7Last + 8000; g_qAt[1] = g_f7Last + 16000; if (!g_qAt[0]) g_qAt[0] = 1; }
                    }
                }
            }
        } else if (!(GetAsyncKeyState(VK_F7) & 0x8000)) g_f7Down = 0;
        /* F5: save the game now. The engine has no manual save of its own in this campaign; the mod does it with the stock
           savegamenocommit/commitsave pair, so the request only has to reach the script: a console command sets the cvar it polls. */
        if ((GetAsyncKeyState(VK_F5) & 0x8000) && !g_f5Down) {
            g_f5Down = 1;
            HWND gw5 = NULL; EnumWindows(FindWnd, (LPARAM)&gw5);
            int run5 = 0; DvarInt("sv_running", &run5);
            if (gw5 && GetForegroundWindow() == gw5 && run5) {
                if (g_mode != 1) LOGF("save: F5 pressed, but this PC is the guest: only the host saves in co-op");
                else {
                    int q5 = CbufAdd("set coop_save 1\n");
                    LOGF("save: F5 pressed, the mod is asked to save the game: %s", q5 ? "queued" : "FAILED");
                }
            }
        } else if (!(GetAsyncKeyState(VK_F5) & 0x8000)) g_f5Down = 0;
        /* F9: both PCs go back to the last checkpoint. It reuses the death path that is already proven: this PC raises its own
           g_deathPending (host loads its newest checkpoint, guest loads coopshared), and the partner is told with a tiny "RR"
           packet so its parser raises the same flag. */
        if ((GetAsyncKeyState(VK_F9) & 0x8000) && !g_f9Down) {
            g_f9Down = 1;
            HWND gw9 = NULL; EnumWindows(FindWnd, (LPARAM)&gw9);
            int run9 = 0; DvarInt("sv_running", &run9);
            if (gw9 && GetForegroundWindow() == gw9 && run9) {
                if (g_mode != 1) LOGF("reload: F9 pressed, but this PC is not the host: nothing to do");
                else if (!g_curLoadName[0]) LOGF("reload: F9 pressed, but this PC knows no checkpoint yet");
                else {
                    InterlockedExchange(&g_deathPending, 1);
                    LOGF("reload: F9 pressed, both PCs go back to the checkpoint %s", g_curLoadName);
                    if (g_peerKnown && g_udpSock != INVALID_SOCKET) {
                        struct sockaddr_in to9; memset(&to9, 0, sizeof to9);
                        to9.sin_family = AF_INET; to9.sin_addr.s_addr = g_peerAddr; to9.sin_port = htons((u_short)g_peerPort);
                        SendPeer(g_udpSock, "RR", 2, &to9);
                        SendPeer(g_udpSock, "RR", 2, &to9);
                    }
                }
            }
        } else if (!(GetAsyncKeyState(VK_F9) & 0x8000)) g_f9Down = 0;
        {   /* Alt+F4: clean exit when the game window is in front (the engine swallows Alt+F4 in borderless/fullscreen) */
            static int altF4Down = 0;
            SHORT f4 = GetAsyncKeyState(VK_F4);
            int alt = (GetAsyncKeyState(VK_MENU) & 0x8001) != 0;
            if (alt && (f4 & 0x8001) && !altF4Down) {
                altF4Down = 1;
                HWND gw = NULL; EnumWindows(FindWnd, (LPARAM)&gw);
                if (gw && GetForegroundWindow() == gw) {
                    LOGF("window: Alt+F4 pressed, quitting cleanly");
                    CbufAdd("quit\n");
                    PostMessageA(gw, WM_CLOSE, 0, 0);
                }
            } else if (!(f4 & 0x8000)) altF4Down = 0;
        }
        for (int qi = 0; qi < 2; qi++) {                                  /* guest: after the load, ask the host to send the keys it sent after that checkpoint */
            if (g_qAt[qi] && (LONG)(GetTickCount() - g_qAt[qi]) >= 0) {
                g_qAt[qi] = 0;
                if (g_peerKnown && g_udpSock != INVALID_SOCKET) {
                    struct sockaddr_in to; memset(&to, 0, sizeof to);
                    to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
                    SendPeer(g_udpSock, "Q", 1, &to);
                    SendPeer(g_udpSock, "Q", 1, &to);
                    LOGF("resync: asked the host to re-send the keys sent after its checkpoint");
                }
            }
        }
        if (g_mode == 1 && g_replayIdx >= 0 && (LONG)(GetTickCount() - g_replayNext) >= 0) {   /* host: re-send one key every 0.3 s (the script takes one per 0.25 s) */
            LONG i = g_replayIdx;
            if (i >= g_hostFN) InterlockedExchange(&g_replayIdx, -1);
            else {
                char pkt[64]; int len = _snprintf(pkt, sizeof pkt - 1, "F %s", g_hostFlags[i]);
                if (len > 0 && g_peerKnown && g_udpSock != INVALID_SOCKET) {
                    struct sockaddr_in to; memset(&to, 0, sizeof to);
                    to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
                    SendPeer(g_udpSock, pkt, len, &to);
                    SendPeer(g_udpSock, pkt, len, &to);
                    LOGF("replay: flag re-sent: %s", g_hostFlags[i]);
                }
                InterlockedExchange(&g_replayIdx, i + 1); g_replayNext = GetTickCount() + 300;
            }
        }
        if (!dfollow) dfollow = FastDvar("coop_follow");
        if (dfollow) {
            char v[16]; CvPeek(dfollow, v, sizeof v);
            for (char* e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '	'); ) *--e = 0;
            if ((!_stricmp(v, "on") || !_stricmp(v, "off")) && _stricmp(v, g_follow)) strcpy(g_follow, _stricmp(v, "on") ? "off" : "on");
        }
        if (tick % 5 == 0) PrefsSave(want, mwant);
        if (!dmouse) dmouse = FastDvar("coop_rawmouse");
        if (dmouse) {
            char v[16]; CvPeek(dmouse, v, sizeof v);
            for (char* e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
            if ((!_stricmp(v, "on") || !_stricmp(v, "off")) && _stricmp(v, mlast)) {
                strcpy(mlast, v); strcpy(mwant, _stricmp(v, "on") ? "off" : "on");
                FILE* o = fopen(mpath, "w"); if (o) { fputs(mwant, o); fclose(o); }
            }
        }
        if (strcmp(mwant, mapplied)) {
            if (!strcmp(mwant, "on")) InstallRaw(); else RemoveRaw();
            strcpy(mapplied, mwant);
        }
        if (g_rawOn && tick % 99 == 0) LOGF("raw mouse: %ld raw events so far", (long)g_rawEvents);
        { char mp[MAX_PATH]; PathIn(mp, sizeof mp, "coop_mute.txt"); LONG m = GetFileAttributesA(mp) != INVALID_FILE_ATTRIBUTES;
          if (m != g_mute) { g_mute = m; LOGF("debug: coop_mute.txt %s, peer state is %s for the script", m ? "present" : "removed", m ? "frozen" : "live"); } }
        if (!strcmp(applied, "on")) {   /* topmost only while the game is the active window, so Alt+Tab / other monitors work */
            HWND gw = NULL; EnumWindows(FindWnd, (LPARAM)&gw);
            if (gw && !(GetWindowLongA(gw, GWL_STYLE) & WS_CAPTION)) {
                int fg = GetForegroundWindow() == gw;
                int top = (GetWindowLongA(gw, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
                if (fg && !top) SetWindowPos(gw, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                else if (!fg && top) SetWindowPos(gw, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }
        if (!dst) {
            dst = FastDvar("coop_status");
            if (dst) {
                LOGF("menu: status dvar found by the engine lookup (%08lX)", dst);
                if (g_mode == 0) CbufAdd("set coop_status \"                                        \"\n");
            }
        }
        if (!dst && tick % 9 == 1) { Collect(); dst = ResolveCvar("coop_status", 3); if (dst) LOGF("menu: status dvar found (%08lX)", dst); }
        if (dst) PaintStatus(dst);
        if ((g_mode == 1 || g_mode == 2) && g_peerKnown && g_udpSock != INVALID_SOCKET && tick % 18 == 3) {   /* tell the partner which release this is (it warns on a mismatch) */
            struct sockaddr_in to; memset(&to, 0, sizeof to);
            to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
            const char* v = strchr(BRIDGE_VERSION, ' '); v = v ? v + 1 : BRIDGE_VERSION;
            char vp[40]; int vl = _snprintf(vp, sizeof vp - 1, "V %.*s", (int)strcspn(v, " "), v);
            if (vl > 0) SendPeer(g_udpSock, vp, vl, &to);
        }
        if (g_rdySet && (g_mode == 1 || g_mode == 2) && g_peerKnown && g_udpSock != INVALID_SOCKET) {   /* repeat "I am ready" (a lost packet must not hold the partner) */
            struct sockaddr_in to; memset(&to, 0, sizeof to);
            to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
            char rp[80]; EnterCriticalSection(&L); int rl = _snprintf(rp, sizeof rp - 1, "R %s %ld", g_rdyMap, (long)g_rdySkill); LeaveCriticalSection(&L);
            if (rl > 0) SendPeer(g_udpSock, rp, rl, &to);
        }
        if (g_mode == 2 && g_peerKnown && g_txn == 0 && g_udpSock != INVALID_SOCKET && tick % 9 == 0) {   /* guest, no mission yet: tell the host we are here */
            struct sockaddr_in to; memset(&to, 0, sizeof to);
            to.sin_family = AF_INET; to.sin_addr.s_addr = g_peerAddr; to.sin_port = htons((u_short)g_peerPort);
            char hp[48]; int hl = _snprintf(hp, sizeof hp - 1, "H 1 T%I64u", MyTok()); if (hl < 0) hl = 0;
            if (SendPeer(g_udpSock, hp, hl, &to) < 0) { static DWORD lastSE; if (GetTickCount() - lastSE > 5000) { lastSE = GetTickCount(); LOGF("send to the host FAILED, error %d", WSAGetLastError()); } }
        }
        BarrierTick();
        ProbeTick();
        MissionFollow(tick);
        if (!dv) { dv = FastDvar("coop_borderless"); if (dv) LOGF("window: dvar found by the engine lookup (%08lX)", dv); }
        if (!dv && tick % 9 == 0) { Collect(); dv = ResolveCvar("coop_borderless", 3); if (dv) LOGF("window: dvar found (%08lX)", dv); }
        if (dv) {
            char v[16]; CvPeek(dv, v, sizeof v);
            for (char* e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
            if ((!_stricmp(v, "on") || !_stricmp(v, "off")) && _stricmp(v, lastDv)) {
                strcpy(lastDv, v); strcpy(want, _stricmp(v, "on") ? "off" : "on");
                FILE* o = fopen(path, "w"); if (o) { fputs(want, o); fclose(o); }
            }
        }
        if (strcmp(want, applied)) {
            HWND h = NULL; EnumWindows(FindWnd, (LPARAM)&h);
            if (!h || IsIconic(h)) continue;
            if (!strcmp(want, "on") || *applied) ApplyBorderless(!strcmp(want, "on"));
            strcpy(applied, want);
        } else if (!strcmp(want, "on") && tick % 5 == 0) {
            HWND h = NULL; EnumWindows(FindWnd, (LPARAM)&h);
            if (h && !IsIconic(h) && (GetWindowLongA(h, GWL_STYLE) & (WS_CAPTION | WS_THICKFRAME))) {
                ApplyBorderless(1);
            }
        }
    }
}

static HMODULE g_selfMod = NULL;

static DWORD WINAPI BridgeBoot(LPVOID p) {
    (void)p;
    if (g_quit) return 0;
    { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); }
    char cp[MAX_PATH]; PathIn(cp, sizeof cp, "coop_net.csv");
    long csvsize = 0;
    { FILE* t0 = fopen(cp, "rb"); if (t0) { fseek(t0, 0, SEEK_END); csvsize = ftell(t0); fclose(t0); } }
    if (csvsize > 4L * 1024 * 1024) csvsize = 0;                  /* an old file above 4 MB is started again */
    CSVF = fopen(cp, csvsize == 0 ? "w" : "a");
    if (CSVF && csvsize == 0) fprintf(CSVF, "wall,t_ms,dir,seq,x,y,z,yaw,note\n");
    {   char wp[MAX_PATH]; PathIn(wp, sizeof wp, "coop_world.csv");   /* a measurement, not a log: a fresh file per game start */
        WLOGF = fopen(wp, "w");
        if (WLOGF) fprintf(WLOGF, "wall,t_ms,role,map,side,key,idx,alive,hp,x,y,z,wid,ent\n"); }
    BU = (unsigned char*)malloc(CH);

    {
        WIN32_FILE_ATTRIBUTE_DATA fa; DWORD sz = 0;
        char ex[MAX_PATH]; GetModuleFileNameA(NULL, ex, MAX_PATH);   // only the size is logged, never the path
        if (GetFileAttributesExA(ex, GetFileExInfoStandard, &fa)) sz = fa.nFileSizeLow;
        unsigned long gcrc = 0; int gcrcOk = 0;                      // CRC-32 of the exe (identifies the build in a log; the installer checks SHA-256)
        if (sz && sz < 40u * 1024u * 1024u) {
            FILE* gf = fopen(ex, "rb");
            unsigned char* gb = gf ? (unsigned char*)malloc(sz) : NULL;
            if (gb && fread(gb, 1, sz, gf) == sz) { gcrc = Crc32Buf(gb, sz); gcrcOk = 1; }
            free(gb); if (gf) fclose(gf);
        }
        g_buildKnown = ((sz == 662528 && gcrcOk && gcrc == 0xB274602Eul) || (sz == 25980416)) ? 1 : 0;
        const char* gtag = (sz == 662528 && gcrcOk && gcrc == 0xB274602Eul) ? "the Steam build" : (sz == 25980416) ? "size of the retail 1.3 build" : "NOT a build we know: the engine hooks may not apply (see the proxy's 'script hooks' lines)";
        LOGF("=== %s, built %s %s, game exe %lu bytes, crc32 %08lX (%s), pid %lu ===", BRIDGE_VERSION, __DATE__, __TIME__, sz, gcrc, gtag, GetCurrentProcessId());
    }
    if (g_quit) return 0;
    ReadPeer();
    int pf = ReadPort();
    // Who loaded us decides the mode. The d3d9 proxy loads "cod2net5.dll" (autoload: the in-game menu drives us); the
    // launcher's injected copies are named cod2net5_<n>.dll (files drive us). Leftover coop_port.txt / coop_peer.txt
    // from an earlier launcher run must not override the menu: that cost a test (the menu was ignored).
    char self[MAX_PATH]; DWORD sn = GetModuleFileNameA(g_selfMod, self, MAX_PATH);
    const char* selfBase = strrchr(self, '\\'); selfBase = selfBase ? selfBase + 1 : self;
    // "cod2net5.dll" (loaded directly) or "cod2net5_live_<n>.dll" (the proxy's reloadable copy) = autoload; the launcher's
    // injected copies are "cod2net5_<digits>.dll" and do NOT match the second form
    int autoloaded = sn && (!_stricmp(selfBase, "cod2net5.dll") || !_strnicmp(selfBase, "cod2net5_live_", 14));
    if (autoloaded && (g_hasPeer || pf > 0)) {
        LOGF("autoloaded: ignoring leftover coop_port.txt / coop_peer.txt (the in-game menu decides; 'uninstall' removes them)");
        g_hasPeer = 0; g_peerAuto = 0; g_peerKnown = 0; g_peerTok = 0; g_logPort = 0; pf = 0;
    }
    g_fileMode = (g_hasPeer || pf > 0);
    if (g_fileMode) {
        g_listenPort = pf ? pf : PORT; g_tag = g_listenPort;
        if (g_hasPeer && g_logPort && !g_peerAuto) OpenLogSink(g_peerIp, g_logPort);
        InterlockedExchange(&g_enabled, 1);
        LOGF("mode: files (coop_port.txt / coop_peer.txt), listen %d", g_listenPort);
    } else {
        LOGF("mode: in-game menu (open Co-op in the main menu and click Host or Join); nothing listens until then");
    }
    ReadLastHost();
    if (g_quit) return 0;
    // the thread handles are kept: CoopStop waits for them before the DLL can be freed
    ThreadsStart(UDP, "udp", LOGF);
    ThreadsStart(WORK, "work", LOGF);
    ThreadsStart(STACKSAMP, "stacksamp", LOGF);
    ThreadsStart(CTRL, "ctrl", LOGF);
    if (!g_fileMode) ThreadsStart(WIN, "win", LOGF);
    ThreadsStart(SAVESYNC, "savesync", LOGF);
    if (!g_fileMode) {   // menu mode only: both are idle until Host / Join-auto is chosen
        ThreadsStart(BEACON, "beacon", LOGF);
        ThreadsStart(DISC, "discover", LOGF);
    }
    return 0;
}

BOOL APIENTRY DllMain(HMODULE m, DWORD r, LPVOID x) {
    (void)x;
    if (r == DLL_PROCESS_ATTACH) {
        // Only ever active in the single-player exe. The d3d9 proxy loads this DLL from the game folder and the
        // multiplayer exe (PunkBuster) shares that folder: there this DLL must do nothing at all.
        char exe[MAX_PATH];
        DWORD en = GetModuleFileNameA(NULL, exe, MAX_PATH);
        const char* base = strrchr(exe, '\\');
        base = base ? base + 1 : exe;
        if (!en || _stricmp(base, "CoD2SP_s.exe") != 0) return TRUE;
        DisableThreadLibraryCalls(m);
        g_selfMod = m;
        InitializeCriticalSection(&L);
        InitializeCriticalSection(&LSCAN);
        QueryPerformanceFrequency(&g_qf);
        InitDir();
        // opened before the threads start: otherwise the first lines are dropped
        char lp[MAX_PATH]; PathIn(lp, sizeof lp, "coop5.log"); strncpy(g_logPath, lp, sizeof g_logPath - 1); g_logPath[sizeof g_logPath - 1] = 0;
        {   /* coop5.log would grow without limit: above 3 MB the old one becomes coop5.1.log (one generation is kept) */
            WIN32_FILE_ATTRIBUTE_DATA fa; char lp1[MAX_PATH];
            if (GetFileAttributesExA(lp, GetFileExInfoStandard, &fa) && fa.nFileSizeHigh == 0 && fa.nFileSizeLow > 3u * 1024u * 1024u) {
                PathIn(lp1, sizeof lp1, "coop5.1.log"); DeleteFileA(lp1); MoveFileA(lp, lp1);
            }
        }
        F = fopen(lp, "a");
        // one bridge per game process: a second one (an old injected copy, the launcher on top of the autoload)
        // would fight for the port. It says so in the log and exits; a new version needs a game restart.
        // per PROCESS (the pid is in the name): a named mutex is shared by the whole Windows session, so a fixed name also blocked a
        // second game process or a test run next to the game
        char mxname[64]; _snprintf(mxname, sizeof mxname - 1, "Local\\cod2coop_bridge_v1_%lu", GetCurrentProcessId()); mxname[sizeof mxname - 1] = 0;
        HANDLE mx = CreateMutexA(NULL, TRUE, mxname);
        g_mutex = mx;
        if (mx && GetLastError() == ERROR_ALREADY_EXISTS) {
            LOGF("another bridge is already running in this game process: this copy (%s) does nothing. Restart the game to load a new version.", BRIDGE_VERSION);
            CloseHandle(mx); g_mutex = NULL;
            if (F) { FILE* f = F; F = NULL; fclose(f); }
            return TRUE;
        }
        ThreadsStart(BridgeBoot, "boot", LOGF);
    }
    return TRUE;
}

