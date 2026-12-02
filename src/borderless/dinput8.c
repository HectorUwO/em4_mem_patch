/*
 * EM4P borderless: a dinput8.dll placed next to Em4.exe.
 *
 * EMERGENCY 4 loads dinput8.dll at start-up, and Windows looks in the game
 * folder first. This DLL forwards DirectInput to the real dinput8.dll and
 * turns the game's fullscreen window into a borderless one that you can
 * Alt+Tab out of. It changes nothing on disk and only touches the game's
 * import table in memory. To remove the patch, delete this file.
 *
 * Found by logging the game (EMERGENCY 4 Deluxe, Steam):
 *   - the main window is class BLWNDCLS; a hidden 1x1 'Edit' window comes first;
 *   - it always runs "fullscreen" (r_fullscreen is ignored) at r_xres x r_yres,
 *     which em4p sets to the monitor resolution;
 *   - the window is WS_EX_TOPMOST, and the game puts that back every time it
 *     gets focus, so other windows could never cover it;
 *   - on focus loss the game minimises itself (ShowWindow SW_MINIMIZE).
 */
#define DIRECTINPUT_VERSION 0x0800
#include <stdarg.h>
#include <windows.h>
#include <dinput.h>
#include <string.h>
#include <tlhelp32.h>

/* em4p looks for this string to recognise its own DLL. */
__attribute__((used)) static const char EM4P_MARKER[] = "EM4P-BORDERLESS-DLL v1";

/* ------------------------------------------------------- DirectInput proxy */

typedef HRESULT(WINAPI *create_fn)(HINSTANCE, DWORD, REFIID, LPVOID *, LPUNKNOWN);
typedef HRESULT(WINAPI *void_fn)(void);
typedef HRESULT(WINAPI *getclass_fn)(REFCLSID, REFIID, LPVOID *);

static HMODULE g_real;

static FARPROC real_proc(const char *name)
{
    if (!g_real) {
        wchar_t path[MAX_PATH];
        UINT n = GetSystemDirectoryW(path, MAX_PATH - 16);
        if (!n)
            return NULL;
        lstrcatW(path, L"\\dinput8.dll");
        g_real = LoadLibraryW(path);
        if (!g_real)
            return NULL;
    }
    return GetProcAddress(g_real, name);
}

static int g_opt_qe;
static void qe_hook_dinput(void *di); /* Q/E rotation and keyboard flags, below */
static void dbg(const char *fmt, ...);
static int g_opt_borderless; /* em4p.ini, below */
static void qe_hook_keys(void);
static void cam_install(void);
static void pivot_install(void);
static void night_install(void);
static void model_fix_install(void);
static void unit_log_install(void);
static int g_opt_debug; /* debug= in em4p.ini */
static void lights_install(void);
static int g_opt_lights = 100; /* night_lights= in em4p.ini, % of the lights' brightness at night */
static int g_opt_glow;        /* night_glow= in em4p.ini: extra additive passes at night */
static int g_opt_night = 100; /* night_light= in em4p.ini, % of the game's night ambient */
static int g_opt_angle;
static int g_opt_cam;       /* any of the two below */
static int g_opt_cam_inertia, g_opt_cam_speed;

HRESULT WINAPI DirectInput8Create(HINSTANCE inst, DWORD ver, REFIID riid, LPVOID *out, LPUNKNOWN outer)
{
    create_fn f = (create_fn)(void *)real_proc("DirectInput8Create");
    HRESULT hr = f ? f(inst, ver, riid, out, outer) : E_FAIL;
    if (SUCCEEDED(hr) && (g_opt_qe || g_opt_borderless) && out && *out)
        qe_hook_dinput(*out);
    return hr;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    void_fn f = (void_fn)(void *)real_proc("DllCanUnloadNow");
    return f ? f() : S_FALSE;
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID *out)
{
    getclass_fn f = (getclass_fn)(void *)real_proc("DllGetClassObject");
    return f ? f(clsid, riid, out) : E_FAIL;
}

HRESULT WINAPI DllRegisterServer(void)
{
    void_fn f = (void_fn)(void *)real_proc("DllRegisterServer");
    return f ? f() : E_FAIL;
}

HRESULT WINAPI DllUnregisterServer(void)
{
    void_fn f = (void_fn)(void *)real_proc("DllUnregisterServer");
    return f ? f() : E_FAIL;
}

/* -------------------------------------------------------------- borderless */

static HINSTANCE g_self;
static HHOOK g_hook;
static WNDPROC g_orig_proc;
static HWND g_wnd;

/* em4p.ini next to the game, written by em4p: which features are on. */
static int g_opt_borderless = 1;

/*
 * Import hooks (in memory). The game is told it never loses focus, so it keeps
 * running instead of minimising and waiting; these keep its own checks
 * consistent with that, and stop it trapping the mouse while you are in
 * another window.
 */
static int game_has_focus(void) { return g_wnd && GetForegroundWindow() == g_wnd; }

static HWND WINAPI hook_GetForegroundWindow(void) { return g_wnd ? g_wnd : GetForegroundWindow(); }

static BOOL WINAPI hook_ShowWindow(HWND w, int cmd)
{
    if (w == g_wnd && (cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_SHOWMINNOACTIVE ||
                       cmd == SW_FORCEMINIMIZE))
        return TRUE;
    return ShowWindow(w, cmd);
}

static BOOL WINAPI hook_ClipCursor(const RECT *r)
{
    if (r && g_wnd && !game_has_focus())
        return ClipCursor(NULL);
    return ClipCursor(r);
}

/* Point every import of `target` in module `base` at `repl`. */
static void patch_module(BYTE *base, void *target, void *repl)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress || !target)
        return;
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); d->Name; d++) {
        for (IMAGE_THUNK_DATA *t = (IMAGE_THUNK_DATA *)(base + d->FirstThunk); t->u1.Function; t++) {
            if ((void *)t->u1.Function != target)
                continue;
            DWORD old;
            if (VirtualProtect(&t->u1.Function, sizeof(t->u1.Function), PAGE_READWRITE, &old)) {
                t->u1.Function = (DWORD_PTR)repl;
                VirtualProtect(&t->u1.Function, sizeof(t->u1.Function), old, &old);
            }
        }
    }
}

/* Patch `dll`!`name` in Em4.exe and every DLL loaded from the game folder. */
static void hook_import(const char *dll, const char *name, void *repl)
{
    HMODULE m = GetModuleHandleA(dll);
    void *target = m ? (void *)GetProcAddress(m, name) : NULL;
    char dir[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, dir, MAX_PATH);
    while (n && dir[n - 1] != '\\')
        n--;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return;
    MODULEENTRY32 me;
    me.dwSize = sizeof(me);
    for (BOOL ok = Module32First(snap, &me); ok; ok = Module32Next(snap, &me))
        if (me.hModule != g_self && CompareStringA(LOCALE_INVARIANT, NORM_IGNORECASE, me.szExePath, (int)n, dir,
                                                   (int)n) == CSTR_EQUAL)
            patch_module(me.modBaseAddr, target, repl);
    CloseHandle(snap);
}

static void hook_everywhere(const char *name, void *repl) { hook_import("user32.dll", name, repl); }

#define FRAME_STYLES (WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)
#define FRAME_EXSTYLES (WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE)

static RECT monitor_rect(HWND w)
{
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    GetMonitorInfoA(MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY), &mi);
    return mi.rcMonitor;
}

static void make_borderless(HWND w)
{
    SetWindowLongA(w, GWL_STYLE, (LONG)(((DWORD)GetWindowLongA(w, GWL_STYLE) & ~FRAME_STYLES) | WS_POPUP));
    SetWindowLongA(w, GWL_EXSTYLE, (LONG)((DWORD)GetWindowLongA(w, GWL_EXSTYLE) & ~FRAME_EXSTYLES));
    RECT r = monitor_rect(w);
    SetWindowPos(w, HWND_NOTOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

static LRESULT CALLBACK game_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_STYLECHANGING:
        /* The game may set its own style later; keep it frameless. */
        if (wp == (WPARAM)GWL_STYLE) {
            STYLESTRUCT *ss = (STYLESTRUCT *)lp;
            ss->styleNew = (ss->styleNew & ~FRAME_STYLES) | WS_POPUP;
        }
        break;
    case WM_WINDOWPOSCHANGING: {
        /* Whatever size or position the game asks for, cover the monitor. */
        WINDOWPOS *pos = (WINDOWPOS *)lp;
        if (!IsIconic(w) && pos->x > -30000 &&
            (pos->flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE)) {
            RECT r = monitor_rect(w);
            pos->x = r.left;
            pos->y = r.top;
            pos->cx = r.right - r.left;
            pos->cy = r.bottom - r.top;
            pos->flags &= ~(UINT)(SWP_NOMOVE | SWP_NOSIZE);
        }
        break;
    }
    case WM_ACTIVATEAPP:
        if (!wp) {
            /* Let other windows cover the game and the mouse leave it... */
            if ((DWORD)GetWindowLongA(w, GWL_EXSTYLE) & WS_EX_TOPMOST)
                SetWindowPos(w, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            ClipCursor(NULL);
            return 0; /* ...but do not tell the game it lost focus */
        }
        break;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE)
            return 0;
        break;
    case WM_CREATE: {
        LRESULT res = CallWindowProcA(g_orig_proc, w, msg, wp, lp);
        if (res != -1)
            make_borderless(w);
        return res;
    }
    }
    return CallWindowProcA(g_orig_proc, w, msg, wp, lp);
}

/*
 * Is this the game's main window? Top level, at least 640x480, and not one of
 * Windows' own classes (the game first creates a hidden 1x1 'Edit' window).
 */
static int is_game_window(HWND w, const CREATESTRUCTA *cs)
{
    static const char *const SYSTEM[] = {"Edit", "Button", "Static", "ComboBox", "ListBox", "ScrollBar",
                                         "RichEdit20A", "RichEdit20W", "IME", "MSCTFIME UI", "tooltips_class32"};
    if (cs->hwndParent || (cs->style & WS_CHILD) || cs->cx < 640 || cs->cy < 480)
        return 0;
    char cls[64];
    if (!GetClassNameA(w, cls, sizeof(cls)) || cls[0] == '#')
        return 0;
    for (unsigned i = 0; i < sizeof(SYSTEM) / sizeof(SYSTEM[0]); i++)
        if (lstrcmpiA(cls, SYSTEM[i]) == 0)
            return 0;
    return 1;
}

static LRESULT CALLBACK cbt_proc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HCBT_CREATEWND && is_game_window((HWND)wp, ((CBT_CREATEWNDA *)lp)->lpcs)) {
        g_wnd = (HWND)wp;
        if (g_opt_qe)
            qe_hook_keys();
        if (g_opt_cam)
            cam_install(); /* the game's code is decrypted by now */
        if (g_opt_angle)
            pivot_install();
        model_fix_install(); /* a crash fix: always */
        if (g_opt_debug)
            unit_log_install();
        if (g_opt_night != 100)
            night_install();
        if (g_opt_lights != 100 || g_opt_glow > 0)
            lights_install();
        if (!g_opt_borderless) { /* only needed the window, for Q/E */
            UnhookWindowsHookEx(g_hook);
            g_hook = NULL;
            return CallNextHookEx(NULL, code, wp, lp);
        }
        /* The game's imports are resolved by the time it creates its window. */
        hook_everywhere("GetForegroundWindow", (void *)hook_GetForegroundWindow);
        hook_everywhere("ShowWindow", (void *)hook_ShowWindow);
        hook_everywhere("ClipCursor", (void *)hook_ClipCursor);
        g_orig_proc = (WNDPROC)SetWindowLongPtrA(g_wnd, GWLP_WNDPROC, (LONG_PTR)game_proc);
        UnhookWindowsHookEx(g_hook);
        g_hook = NULL;
    }
    return CallNextHookEx(NULL, code, wp, lp);
}

/* ------------------------------------------------------------ Q/E rotation */

/*
 * The game rotates the camera while left Alt is held and the mouse
 * moves. It reads keyboard and mouse through DirectInput, i.e. through this
 * DLL, so while Q or E is held we make its keyboard read "Alt down" and its
 * mouse read a sideways movement. The real cursor never moves.
 */
#define QE_SPEED 6 /* mouse units per 10 ms */

static const GUID QE_KEYBOARD = {0x6F1D2B61, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
static const GUID QE_MOUSE = {0x6F1D2B60, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

typedef HRESULT(WINAPI *create_device_fn)(void *, REFGUID, void **, void *);
typedef HRESULT(WINAPI *get_state_fn)(void *, DWORD, void *);
typedef HRESULT(WINAPI *get_data_fn)(void *, DWORD, DIDEVICEOBJECTDATA *, DWORD *, DWORD);

static create_device_fn g_create_device;
static get_state_fn g_get_state;
static get_data_fn g_get_data;
static void *g_kbd, *g_mouse;
static int g_alt_sent;     /* buffered keyboard: Alt press already reported */
static DWORD g_last_tick;

/*
 * Q/E state machine. Alt is reported a moment before the sideways movement
 * starts and released a moment after it stops, so the game never sees the
 * movement without Alt (which would move its cursor instead).
 */
enum { QE_IDLE, QE_START, QE_ROTATE, QE_END };
#define QE_SETTLE 25 /* ms: a bit more than one frame at 60 fps */

static int g_phase = QE_IDLE, g_dir;
static DWORD g_phase_since;

/* -1 = Q (left), +1 = E (right), 0 = neither, or the game is not in front. */
static int qe_keys(void)
{
    int q = (GetAsyncKeyState('Q') & 0x8000) != 0;
    int e = (GetAsyncKeyState('E') & 0x8000) != 0;
    return (game_has_focus() && q != e) ? (q ? -1 : 1) : 0;
}

static void qe_update(void)
{
    int d = qe_keys();
    DWORD now = GetTickCount();
    switch (g_phase) {
    case QE_IDLE:
        if (d) {
            g_phase = QE_START;
            g_phase_since = now;
        }
        break;
    case QE_START:
        if (!d) {
            g_phase = QE_END;
            g_phase_since = now;
        } else if (now - g_phase_since >= QE_SETTLE) {
            g_phase = QE_ROTATE;
            g_last_tick = now;
        }
        break;
    case QE_ROTATE:
        if (!d) {
            g_phase = QE_END;
            g_phase_since = now;
        }
        break;
    case QE_END:
        if (d) {
            g_phase = QE_ROTATE;
            g_last_tick = now;
        } else if (now - g_phase_since >= QE_SETTLE) {
            g_phase = QE_IDLE;
        }
        break;
    }
    if (d)
        g_dir = d;
}

/* Alt held (and the real mouse muted) for the whole sequence. */
static int qe_alt_on(void)
{
    qe_update();
    return g_phase != QE_IDLE;
}

/* Sideways movement since the last read, only while actually rotating. */
static LONG qe_delta(void)
{
    qe_update();
    if (g_phase != QE_ROTATE)
        return 0;
    DWORD now = GetTickCount(), dt = now - g_last_tick;
    g_last_tick = now;
    if (dt > 50)
        dt = 50;
    return g_dir * (LONG)(dt * QE_SPEED / 10);
}

static void *swap_vtbl(void *obj, int slot, void *fn)
{
    void **vt = *(void ***)obj;
    if (vt[slot] == fn)
        return NULL; /* already ours (shared vtable) */
    void *old = vt[slot];
    DWORD prot;
    if (VirtualProtect(&vt[slot], sizeof(void *), PAGE_READWRITE, &prot)) {
        vt[slot] = fn;
        VirtualProtect(&vt[slot], sizeof(void *), prot, &prot);
    }
    return old;
}

static HRESULT WINAPI qe_get_state(void *dev, DWORD size, void *data)
{
    HRESULT hr = g_get_state(dev, size, data);
    if (FAILED(hr) || !data || !qe_alt_on())
        return hr;
    if (dev == g_kbd && size > DIK_LMENU) {
        ((BYTE *)data)[DIK_LMENU] = 0x80;
    } else if (dev == g_mouse && size >= 2 * sizeof(LONG)) {
        DIMOUSESTATE *m = (DIMOUSESTATE *)data;
        m->lX = qe_delta(); /* only our rotation: the real mouse is muted */
        m->lY = 0;
    }
    return hr;
}

static HRESULT WINAPI qe_get_data(void *dev, DWORD objsize, DIDEVICEOBJECTDATA *buf, DWORD *count, DWORD flags)
{
    DWORD room = count ? *count : 0;
    HRESULT hr = g_get_data(dev, objsize, buf, count, flags);
    if (FAILED(hr) || !buf || !count || (flags & DIGDD_PEEK) || objsize < sizeof(DIDEVICEOBJECTDATA_DX3))
        return hr;
    int alt = qe_alt_on();
    BYTE *base = (BYTE *)buf;

    if (dev == g_mouse && alt) { /* mute the real mouse movement */
        DWORD kept = 0;
        for (DWORD i = 0; i < *count; i++) {
            DIDEVICEOBJECTDATA *e = (DIDEVICEOBJECTDATA *)(base + (size_t)i * objsize);
            if (e->dwOfs == DIMOFS_X || e->dwOfs == DIMOFS_Y)
                continue;
            if (kept != i)
                memmove(base + (size_t)kept * objsize, e, objsize);
            kept++;
        }
        *count = kept;
    }
    if (*count >= room)
        return hr;

    DIDEVICEOBJECTDATA *ev = (DIDEVICEOBJECTDATA *)(base + (size_t)*count * objsize);
    ZeroMemory(ev, objsize);
    ev->dwTimeStamp = GetTickCount();
    if (dev == g_kbd && alt != g_alt_sent) {
        g_alt_sent = alt;
        ev->dwOfs = DIK_LMENU;
        ev->dwData = alt ? 0x80 : 0;
        (*count)++;
    } else if (dev == g_mouse && alt) {
        LONG d = qe_delta();
        if (d) {
            ev->dwOfs = DIMOFS_X;
            ev->dwData = (DWORD)d;
            (*count)++;
        }
    }
    return hr;
}

/*
 * The game takes the keyboard with DISCL_NOWINKEY (and maybe exclusively),
 * which turns off the Windows key: no Win+Shift+S, Win+PrtSc or Game Bar
 * screenshots. With the borderless window it is asked for the keyboard
 * without those flags.
 */
typedef HRESULT(WINAPI *coop_fn)(void *, HWND, DWORD);
static coop_fn g_coop;

static HRESULT WINAPI kbd_set_coop(void *dev, HWND wnd, DWORD flags)
{
    DWORD want = flags;
    if (dev == g_kbd) {
        want &= ~(DWORD)(DISCL_NOWINKEY | DISCL_EXCLUSIVE);
        want |= DISCL_NONEXCLUSIVE;
        dbg("keyboard cooperative level %lx -> %lx", flags, want);
    }
    return g_coop(dev, wnd, want);
}

static HRESULT WINAPI qe_create_device(void *di, REFGUID guid, void **dev, void *outer)
{
    HRESULT hr = g_create_device(di, guid, dev, outer);
    if (FAILED(hr) || !dev || !*dev)
        return hr;
    int kbd = IsEqualGUID(guid, &QE_KEYBOARD), mouse = IsEqualGUID(guid, &QE_MOUSE);
    if (kbd && g_opt_borderless) {
        g_kbd = *dev;
        /* IDirectInputDevice8: SetCooperativeLevel = 13. */
        void *old = swap_vtbl(*dev, 13, (void *)kbd_set_coop);
        if (old && old != (void *)kbd_set_coop)
            g_coop = (coop_fn)old;
    }
    if (!g_opt_qe || (!kbd && !mouse))
        return hr;
    if (kbd)
        g_kbd = *dev;
    else
        g_mouse = *dev;
    /* IDirectInputDevice8: GetDeviceState = 9, GetDeviceData = 10. */
    void *old = swap_vtbl(*dev, 9, (void *)qe_get_state);
    if (old)
        g_get_state = (get_state_fn)old;
    old = swap_vtbl(*dev, 10, (void *)qe_get_data);
    if (old)
        g_get_data = (get_data_fn)old;
    return hr;
}

static void qe_hook_dinput(void *di)
{
    /* IDirectInput8: CreateDevice = 3. */
    void *old = swap_vtbl(di, 3, (void *)qe_create_device);
    if (old)
        g_create_device = (create_device_fn)old;
}

/* The Alt half of the rotation: the game asks Windows (not DirectInput) for it. */
static int qe_alt(int vk) { return (vk == VK_MENU || vk == VK_LMENU) && qe_alt_on(); }

static SHORT WINAPI qe_GetAsyncKeyState(int vk) { return qe_alt(vk) ? (SHORT)0x8001 : GetAsyncKeyState(vk); }

static SHORT WINAPI qe_GetKeyState(int vk) { return qe_alt(vk) ? (SHORT)0x8000 : GetKeyState(vk); }

static void qe_hook_keys(void)
{
    hook_everywhere("GetAsyncKeyState", (void *)qe_GetAsyncKeyState);
    hook_everywhere("GetKeyState", (void *)qe_GetKeyState);
}

/* ------------------------------------------------------------- debug log */

/* debug=1 in em4p.ini: write em4p_debug.log next to the game. */
static HANDLE g_dbg = INVALID_HANDLE_VALUE;

static void dbg(const char *fmt, ...)
{
    if (!g_opt_debug)
        return;
    if (g_dbg == INVALID_HANDLE_VALUE) {
        char p[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, p, MAX_PATH - 20);
        while (n && p[n - 1] != '\\')
            n--;
        lstrcpyA(p + n, "em4p_debug.log");
        g_dbg = CreateFileA(p, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = wvsprintfA(buf, fmt, ap);
    va_end(ap);
    buf[n++] = '\r';
    buf[n++] = '\n';
    DWORD w;
    WriteFile(g_dbg, buf, (DWORD)n, &w, NULL);
}

/* ---------------------------------------------------------- camera tuning */

/*
 * EMERGENCY 4 moves the camera like this, each frame (0x631a2d in EM4
 * Deluxe Steam, 0x6332ad in EM4 retail, 0x63234d in 911 retail):
 *
 *   target = input_direction * (cam.z - cam[0x44]) * 0.3      speed grows with height
 *   k      = 1 - 0.5^(10 * dt)                                inertia, half-life 0.1 s
 *   vel    = vel * (1 - k) + target * k
 *   move   = vel * dt * e4_scrollspeed
 *
 * The 10 and the 0.3 are constants shared with hundreds of other places, so
 * instead of changing them we point just these two instructions at our own
 * values. The code is found by its bytes (see cam_install), so the same DLL
 * works on every build; one we do not recognise is left alone.
 */
static float g_cam_rate = 10.0f;  /* inertia: 1 / half-life in seconds */
static float g_cam_zoomk = 0.3f;  /* speed per unit of height, updated live */
static float g_cam_kbmul = 1.0f;  /* keyboard speed multiplier, updated live */
static int g_cam_near = 30, g_cam_far = 150;

static DWORD g_cam_game;   /* where the pointer to the game object is (0xa95f18 on Steam) */
static DWORD g_cam_offset; /* game object -> camera (0x308e4) */

/* Safe read of the game's memory: fails instead of crashing on a bad pointer. */
static int peek(DWORD addr, void *out, SIZE_T n)
{
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(DWORD_PTR)addr, out, n, &got) && got == n;
}

/* Write a 32-bit value into the game's code. */
static void poke_code(DWORD at, DWORD value)
{
    DWORD prot;
    if (!VirtualProtect((void *)(DWORD_PTR)at, 4, PAGE_EXECUTE_READWRITE, &prot))
        return;
    *(DWORD *)(DWORD_PTR)at = value;
    VirtualProtect((void *)(DWORD_PTR)at, 4, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), (void *)(DWORD_PTR)at, 4);
}

static int hex_digit(char c) { return c <= '9' ? c - '0' : c - 'A' + 10; }

/*
 * Find `pat` (hex bytes, "??" = any byte, spaces ignored) in Em4.exe's code.
 * Returns its address only if it occurs exactly once.
 */
static DWORD find_code(const char *pat)
{
    BYTE want[128], any[128];
    SIZE_T n = 0;
    for (const char *p = pat; p[0] && p[1] && n < sizeof(want);) {
        if (*p == ' ') {
            p++;
            continue;
        }
        any[n] = p[0] == '?';
        want[n] = any[n] ? 0 : (BYTE)(hex_digit(p[0]) << 4 | hex_digit(p[1]));
        n++;
        p += 2;
    }
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    DWORD found = 0;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE))
            continue;
        BYTE *c = base + sec->VirtualAddress, *end = c + sec->Misc.VirtualSize;
        for (; c + n <= end; c++) {
            SIZE_T k = 0;
            while (k < n && (any[k] || c[k] == want[k]))
                k++;
            if (k < n)
                continue;
            if (found)
                return 0; /* more than once: not sure which */
            found = (DWORD)(DWORD_PTR)c;
        }
    }
    return found;
}

/* Is the float that the address operand at `operand` points to `value`? */
static int operand_is(DWORD operand, float value)
{
    DWORD addr;
    float f;
    return peek(operand, &addr, 4) && peek(addr, &f, 4) && f == value;
}

/* Every 10 ms: speed factor from the current height between the zoom limits. */
/*
 * Height above the terrain is cam+0x40 (eye z) - cam+0x44 (ground z), the
 * same value the game multiplies by 0.3. It is not on the scale of the zoom
 * limits, so its range is learnt from the lowest and highest values seen.
 * Arrow keys and WASD go through the same formula as edge scrolling.
 */
/*
 * debug: hardware breakpoints on the camera's pitch (+0x34) and x (+0x20) in
 * the game's main thread. Each write logs the instruction that made it and
 * the code addresses on the stack (who called it), so we can see which code
 * moves the camera.
 */
static DWORD g_main_tid, g_watch_cam;
static float g_watch_pitch, g_watch_x;
static int g_watch_logged;

/* debug=1: log serious exceptions (where, registers, stack) to find crashes. */
static void dbg_where(const char *what, DWORD addr)
{
    HMODULE m = NULL;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(DWORD_PTR)addr, &m) &&
        m) {
        GetModuleFileNameA(m, name, sizeof(name));
        char *b = strrchr(name, '\\');
        dbg("  %s %x = %s+%x", what, (int)addr, b ? b + 1 : name, (int)(addr - (DWORD)(DWORD_PTR)m));
    } else {
        dbg("  %s %x", what, (int)addr);
    }
}

static LONG CALLBACK crash_handler(EXCEPTION_POINTERS *ep)
{
    static LONG count;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_PRIV_INSTRUCTION && code != 0xC0000374 /* heap */)
        return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedIncrement(&count) > 20)
        return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT *c = ep->ContextRecord;
    dbg("EXCEPTION %lx thread %lu, %s %x", code, GetCurrentThreadId(),
        ep->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
        (int)ep->ExceptionRecord->ExceptionInformation[1]);
    dbg_where("eip", c->Eip);
    dbg("  eax=%lx ebx=%lx ecx=%lx edx=%lx esi=%lx edi=%lx ebp=%lx esp=%lx", c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi,
        c->Edi, c->Ebp, c->Esp);
    DWORD stack[64];
    if (peek(c->Esp, stack, sizeof(stack)))
        for (int i = 0, n = 0; i < 64 && n < 12; i++) {
            MEMORY_BASIC_INFORMATION mi;
            if (stack[i] > 0x10000 && VirtualQuery((void *)(DWORD_PTR)stack[i], &mi, sizeof(mi)) &&
                (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) {
                dbg_where("stack", stack[i]);
                n++;
            }
        }
    return EXCEPTION_CONTINUE_SEARCH;
}

static LONG CALLBACK watch_handler(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
        return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT *c = ep->ContextRecord;
    if (!(c->Dr6 & 3))
        return EXCEPTION_CONTINUE_SEARCH;
    float pitch = 0, x = 0;
    peek(g_watch_cam + 0x34, &pitch, 4);
    peek(g_watch_cam + 0x20, &x, 4);
    float dp = pitch - g_watch_pitch, dx = x - g_watch_x;
    int big = dp > 2.0f || dp < -2.0f || dx > 1000.0f || dx < -1000.0f;
    if (g_watch_logged < 400 && (big || g_watch_logged < 60)) {
        g_watch_logged++;
        char line[400];
        int n = wsprintfA(line, "watch %s eip=%x pitch %d->%d x %d->%d stack:", (c->Dr6 & 1) ? "pitch" : "x",
                          (int)c->Eip, (int)(g_watch_pitch * 10), (int)(pitch * 10), (int)g_watch_x, (int)x);
        DWORD *sp = (DWORD *)(DWORD_PTR)c->Esp;
        int found = 0;
        for (int i = 0; i < 160 && found < 8; i++) {
            DWORD v;
            if (peek((DWORD)(DWORD_PTR)(sp + i), &v, 4) && v > 0x401000 && v < 0x9d3000) {
                n += wsprintfA(line + n, " %x", (int)v);
                found++;
            }
        }
        dbg("%s", line);
    }
    g_watch_pitch = pitch;
    g_watch_x = x;
    c->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void watch_camera(DWORD cam)
{
    HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, g_main_tid);
    if (!t)
        return;
    g_watch_cam = cam;
    peek(cam + 0x34, &g_watch_pitch, 4);
    peek(cam + 0x20, &g_watch_x, 4);
    SuspendThread(t);
    CONTEXT c;
    ZeroMemory(&c, sizeof(c));
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (GetThreadContext(t, &c)) {
        c.Dr0 = cam + 0x34;
        c.Dr1 = cam + 0x20;
        c.Dr7 = 0x00DD0005; /* Dr0, Dr1: on write, 4 bytes */
        SetThreadContext(t, &c);
    }
    ResumeThread(t);
    CloseHandle(t);
    dbg("watch: camera %x", (int)cam);
}

static DWORD WINAPI cam_thread(LPVOID unused)
{
    (void)unused;
    float lo = 0, hi = 0;
    DWORD last_cam = 0;
    for (;;) {
        Sleep(10);
        DWORD game = 0, cam = 0;
        float eye, ground;
        if (!peek(g_cam_game, &game, 4) || !game || !peek(game + g_cam_offset, &cam, 4) || !cam ||
            !peek(cam + 0x40, &eye, 4) || !peek(cam + 0x44, &ground, 4))
            continue;
        float z = eye - ground;
        if (cam != last_cam) { /* new map: start learning again */
            last_cam = cam;
            if (g_opt_debug)
                watch_camera(cam);
            lo = hi = z;
        }
        if (z < lo)
            lo = z;
        if (z > hi)
            hi = z;
        float t = hi - lo > 200.0f ? (z - lo) / (hi - lo) : 0.5f;
        float pct = (float)g_cam_near + (float)(g_cam_far - g_cam_near) * t;
        g_cam_zoomk = 0.3f * pct / 100.0f;
        g_cam_kbmul = pct / 100.0f;
        static DWORD last_log;
        if (g_opt_debug && GetTickCount() - last_log >= 1000) {
            last_log = GetTickCount();
            dbg("height=%d range=%d..%d speed=%d%%", (int)z, (int)lo, (int)hi, (int)pct);
        }
        /* debug: camera fields +0x00..+0x5c as float x10, whenever they change */
        static float prev[24];
        float f[24];
        static DWORD last_dump;
        if (g_opt_debug && GetTickCount() - last_dump >= 150 && peek(cam, f, sizeof(f)) &&
            memcmp(f, prev, sizeof(f)) != 0) {
            last_dump = GetTickCount();
            memcpy(prev, f, sizeof(f));
            char line[400];
            int n = 0;
            for (int i = 0; i < 24; i++) {
                float v = f[i] * 10.0f;
                n += wsprintfA(line + n, " %x=%d", i * 4, (v > 2e9f || v < -2e9f || v != v) ? -1 : (int)v);
            }
            dbg("cam%s", line);
        }
    }
    return 0;
}

/*
 * Arrow keys / WASD (addresses from EM4 Deluxe Steam): their handlers add
 * +-3000 to accumulators (0xb5fa4c, 0xb5fa50; 0xb5fa54 for keyboard zoom) and
 * 0x630a50 moves the camera with `call 0x625040(x*dt, y*dt, z*dt)` (thiscall,
 * ret 0xc), which multiplies by
 * 2 * e4_scrollspeed: no height factor, no inertia.
 *
 * To make it behave like edge scrolling we sit in that call: x/y are scaled
 * by the zoom percentage and smoothed with the same half-life as the edge
 * scrolling inertia, on start and on stop. The game only makes the call while
 * a key is held (length of the accumulators > 0x9d4358), so that one compare
 * is pointed at -1: we are called every frame, and do nothing once at rest.
 * Keyboard zoom (z) is passed through untouched.
 */
typedef void(__attribute__((thiscall)) * kb_move_fn)(void *, float, float, float);
static kb_move_fn g_kb_move;
static float g_kb_always = -1.0f; /* threshold the length is compared with */
static float g_kb_vx, g_kb_vy;    /* smoothed per-frame movement */
static LARGE_INTEGER g_kb_qpf, g_kb_last;

/* 0.5^e for e >= 0, without libm: halvings plus a linear tail. */
static float half_pow(float e)
{
    float r = 1.0f;
    for (; e >= 1.0f && r > 1e-6f; e -= 1.0f)
        r *= 0.5f;
    return r * (1.0f - 0.5f * e);
}

static void __attribute__((thiscall)) cam_kb_move(void *self, float x, float y, float z)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!g_kb_qpf.QuadPart)
        QueryPerformanceFrequency(&g_kb_qpf);
    float dt = g_kb_last.QuadPart ? (float)(now.QuadPart - g_kb_last.QuadPart) / (float)g_kb_qpf.QuadPart : 0.016f;
    g_kb_last = now;
    if (dt > 0.1f)
        dt = 0.1f;

    float m = g_opt_cam_speed ? g_cam_kbmul : 1.0f;
    float keep = g_opt_cam_inertia && g_cam_rate < 999.0f ? half_pow(dt * g_cam_rate) : 0.0f; /* inertia */
    g_kb_vx = g_kb_vx * keep + x * m * (1.0f - keep);
    g_kb_vy = g_kb_vy * keep + y * m * (1.0f - keep);

    if (x == 0.0f && y == 0.0f && z == 0.0f) {
        float rest = g_kb_vx * g_kb_vx + g_kb_vy * g_kb_vy;
        if (rest < 1e-4f) { /* at rest: do not touch the camera at all */
            g_kb_vx = g_kb_vy = 0.0f;
            return;
        }
    }
    g_kb_move(self, g_kb_vx, g_kb_vy, z);
}

/*
 * The code we change, the same in EM4 Deluxe Steam, EM4 retail and 911
 * retail except for addresses and stack offsets (the "??" bytes).
 *
 * Edge scrolling (0x631a2d on Steam):
 *   +0  mov edx,[game]           +12 mov eax,[edx+camera]
 *   +30 fmul [10.0]  inertia     +41 mulss xmm0,[0.3]  height factor
 */
#define CAM_EDGE_CODE                                                                                              \
    "8B15???????? DD05???????? 8B82???????? D98424???????? F30F104040 D80D???????? F30F5C4044 F30F5905????????"
/* Keyboard (0x630bd9 on Steam): +2 fld [0.01] threshold, +77 call move. */
#define CAM_KB_CODE                                                                                                \
    "D9FA D905???????? D9C9 DFF1 DDD8 76?? F30F108424???????? F30F104C24?? F30F59C8 83EC0C F30F114C2408 "           \
    "F30F104C24?? F30F59C8 F30F114C2404 F30F104C24?? F30F59C8 8BCE F30F110C24 E8????????"

/* ------------------------------------------------------------ night light */

/*
 * Day/night (0x4674b0 on Steam): from the hour in [[game+0x30968]+0x70] it
 * interpolates three 24-entry tables (one value per hour) times e4_lightfactor:
 *   0x9d6fc0 -> +0x74 (0..255): artificial lights (headlights, sirens, street
 *            lamps), 1.0 at night, 0.2 from 9 to 14 h;
 *   0x9d6f60 -> +0x78 (0..255): the opposite, for lights flagged at +0xb0;
 *   0xa896e8 -> +0x7c (0..1): sun / ambient, 0.33 at night, 1.0 at noon.
 * night_light=200 makes the darkest ambient twice as bright: every hour gets
 * at least that, the day curve above it does not change.
 */
#define NIGHT_CODE "894B78 F30F1004B5???????? F30F59C1 F30F100CBD" /* +5 ambient table */

static void night_install(void)
{
    DWORD at = find_code(NIGHT_CODE);
    float t[24];
    DWORD table = 0;
    if (!at || !peek(at + 5, &table, 4) || !peek(table, t, sizeof(t))) {
        dbg("night: code NOT FOUND");
        return;
    }
    float low = t[0];
    for (int i = 1; i < 24; i++)
        if (t[i] < low)
            low = t[i];
    float floor = low * (float)g_opt_night / 100.0f;
    if (floor > 1.0f)
        floor = 1.0f;
    for (int i = 0; i < 24; i++)
        if (t[i] < floor)
            t[i] = floor;
    DWORD prot;
    if (VirtualProtect((void *)(DWORD_PTR)table, sizeof(t), PAGE_READWRITE, &prot)) {
        memcpy((void *)(DWORD_PTR)table, t, sizeof(t));
        VirtualProtect((void *)(DWORD_PTR)table, sizeof(t), prot, &prot);
    }
    dbg("night: ambient table %x, darkest %.2f -> %.2f", (int)table, low, floor);
}

/* ----------------------------------------------------------- night lights */

/*
 * Headlights, sirens and street lamps are not engine lights (the game makes
 * only one, the sun): they are glows and cones drawn with a colour per
 * vertex, one byte per channel. Each channel is
 *     colour * (time-of-day value [[game+0x30968]+0x74] * intensity / 255) / 255
 * with the time-of-day value at 255 at night (51 by day), so at night they are
 * already at the table's top. To make them brighter, at every place that
 * divides a channel by 255 (the `shr r,7` after the multiply by 0x80808081)
 * the result is scaled by up to night_lights% at night (100% by day, in
 * between at dusk) and capped at 255. Pure white cannot get brighter: it is
 * already 255.
 */
static DWORD g_lights_game, g_lights_offset; /* &game pointer, offset of the day/night object */
static unsigned g_lights_max = 256;          /* x128: 256 = twice at night */

__attribute__((used)) unsigned __cdecl em4p_light_boost(unsigned x)
{
    unsigned r = x >> 7, mul = 128, n = 255;
    DWORD game = g_lights_game ? *(DWORD *)(DWORD_PTR)g_lights_game : 0;
    DWORD obj = game ? *(DWORD *)(DWORD_PTR)(game + g_lights_offset) : 0;
    if (obj)
        n = *(unsigned *)(DWORD_PTR)(obj + 0x74);
    if (n > 51)
        mul = 128 + (n - 51) * (g_lights_max - 128) / 204;
    r = r * mul / 128;
    return r > 255 ? 255 : r;
}

/* Called in place of the game's `shr` (+ the instruction after it). */
void lb_a1(void), lb_a2(void), lb_b2(void), lb_c1(void), lb_c2(void), lb_c3(void);
__asm__(".text\n"
        "lb_edx: push %eax\n push %ecx\n push %edx\n call _em4p_light_boost\n add $4,%esp\n"
        "  mov %eax,%edx\n pop %ecx\n pop %eax\n ret\n"
        "lb_ecx: push %eax\n push %edx\n push %ecx\n call _em4p_light_boost\n add $4,%esp\n"
        "  mov %eax,%ecx\n pop %edx\n pop %eax\n ret\n"
        "lb_ebx: push %eax\n push %ecx\n push %edx\n push %ebx\n call _em4p_light_boost\n add $4,%esp\n"
        "  mov %eax,%ebx\n pop %edx\n pop %ecx\n pop %eax\n ret\n"
        /* shr edx,7 ; mov [esp+0x14],edx */
        "_lb_a1: call lb_edx\n mov %edx,0x18(%esp)\n ret\n"
        /* shr edx,7 ; shr ebx,7 */
        "_lb_a2: call lb_edx\n call lb_ebx\n ret\n"
        /* mov al,[esp+0x14] ; shr ecx,7 ; shr edx,7 */
        "_lb_b2: mov 0x18(%esp),%al\n call lb_ecx\n call lb_edx\n ret\n"
        /* shr edx,7 ; mov [esp+0x18],edx */
        "_lb_c1: call lb_edx\n mov %edx,0x1c(%esp)\n ret\n"
        /* shr edx,7 ; mov [esp+0x100],edx */
        "_lb_c2: call lb_edx\n mov %edx,0x104(%esp)\n ret\n"
        /* shr edx,7 ; divss xmm2,[esp+0x14] */
        "_lb_c3: call lb_edx\n divss 0x18(%esp),%xmm2\n ret\n");

/* Replace `len` bytes at `at` with `call fn` and nops. */
static void patch_call(DWORD at, int len, void (*fn)(void))
{
    DWORD prot;
    if (!VirtualProtect((void *)(DWORD_PTR)at, (SIZE_T)len, PAGE_EXECUTE_READWRITE, &prot))
        return;
    BYTE *b = (BYTE *)(DWORD_PTR)at;
    b[0] = 0xE8;
    *(DWORD *)(b + 1) = (DWORD)(DWORD_PTR)fn - (at + 5);
    for (int i = 5; i < len; i++)
        b[i] = 0x90;
    VirtualProtect((void *)(DWORD_PTR)at, (SIZE_T)len, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), b, (SIZE_T)len);
}

/*
 * White cannot go above 255 in a vertex colour, but the glows are drawn with
 * additive blending (glBlendFunc(..., GL_ONE)): drawing them again adds their
 * light once more, white included. night_glow=N draws every additive draw
 * call N extra times when it is night (time-of-day value >= 153). This also
 * brightens anything else additive at night (fire, sparks).
 */
static int g_blend_on, g_blend_add;
typedef void(WINAPI *gl_cap_fn)(unsigned);
typedef void(WINAPI *gl_blend_fn)(unsigned, unsigned);
typedef void(WINAPI *gl_arrays_fn)(unsigned, int, int);
typedef void(WINAPI *gl_elements_fn)(unsigned, int, unsigned, const void *);
static gl_cap_fn g_glEnable, g_glDisable;
static gl_blend_fn g_glBlendFunc;
static gl_arrays_fn g_glDrawArrays;
static gl_elements_fn g_glDrawElements;
#define GL_BLEND_CAP 0x0BE2
#define GL_ONE_FACTOR 1

static int glow_passes(void)
{
    if (!g_blend_on || !g_blend_add)
        return 0;
    DWORD game = *(DWORD *)(DWORD_PTR)g_lights_game;
    DWORD obj = game ? *(DWORD *)(DWORD_PTR)(game + g_lights_offset) : 0;
    return obj && *(unsigned *)(DWORD_PTR)(obj + 0x74) >= 153 ? g_opt_glow : 0;
}

static void WINAPI glow_glEnable(unsigned cap)
{
    if (cap == GL_BLEND_CAP)
        g_blend_on = 1;
    g_glEnable(cap);
}

static void WINAPI glow_glDisable(unsigned cap)
{
    if (cap == GL_BLEND_CAP)
        g_blend_on = 0;
    g_glDisable(cap);
}

static void WINAPI glow_glBlendFunc(unsigned src, unsigned dst)
{
    g_blend_add = dst == GL_ONE_FACTOR;
    g_glBlendFunc(src, dst);
}

static void WINAPI glow_glDrawArrays(unsigned mode, int first, int count)
{
    for (int i = glow_passes(); i >= 0; i--)
        g_glDrawArrays(mode, first, count);
}

static void WINAPI glow_glDrawElements(unsigned mode, int count, unsigned type, const void *idx)
{
    for (int i = glow_passes(); i >= 0; i--)
        g_glDrawElements(mode, count, type, idx);
}

static void glow_install(void)
{
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (!gl || !g_lights_game)
        return;
    g_glEnable = (gl_cap_fn)(void *)GetProcAddress(gl, "glEnable");
    g_glDisable = (gl_cap_fn)(void *)GetProcAddress(gl, "glDisable");
    g_glBlendFunc = (gl_blend_fn)(void *)GetProcAddress(gl, "glBlendFunc");
    g_glDrawArrays = (gl_arrays_fn)(void *)GetProcAddress(gl, "glDrawArrays");
    g_glDrawElements = (gl_elements_fn)(void *)GetProcAddress(gl, "glDrawElements");
    if (!g_glEnable || !g_glDisable || !g_glBlendFunc || !g_glDrawArrays || !g_glDrawElements)
        return;
    hook_import("opengl32.dll", "glEnable", (void *)glow_glEnable);
    hook_import("opengl32.dll", "glDisable", (void *)glow_glDisable);
    hook_import("opengl32.dll", "glBlendFunc", (void *)glow_glBlendFunc);
    hook_import("opengl32.dll", "glDrawArrays", (void *)glow_glDrawArrays);
    hook_import("opengl32.dll", "glDrawElements", (void *)glow_glDrawElements);
    dbg("glow: %d extra additive passes at night", g_opt_glow);
}

static void lights_install(void)
{
    static const struct {
        const char *pat;
        int at, len;
        void (*fn)(void);
    } SITES[] = {
        /* glows (0x46be7e on Steam) */
        {"B881808080 F7E2 C1EA07 89542414 8B5714 81E2FF000000 0FAFD6 8B7134", 7, 7, lb_a1},
        {"F7E2 C1EA07 C1EB07 85F6 89542418 7E", 2, 6, lb_a2},
        /* quads (0x46dff3) */
        {"F7E2 0F57C0 C1EA07 89542414 8B5714", 5, 7, lb_a1},
        {"F7E2 8A442414 C1E907 C1EA07", 2, 10, lb_b2},
        /* cones (0x46e86c); Steam build only */
        {"F7E2 D9FA C1EA07 89542418 0FB65615", 4, 7, lb_c1},
        {"0FAFD1 F7E2 C1EA07 89942400010000 8B5614", 5, 10, lb_c2},
        {"F7E2 D95C2414 C1EA07 F30F5E542414", 6, 9, lb_c3},
    };
    DWORD game = find_code("8B15???????? 8B82???????? 8B7074 0FAF750C");
    if (!game || !peek(game + 2, &g_lights_game, 4) || !peek(game + 8, &g_lights_offset, 4)) {
        dbg("lights: code NOT FOUND");
        return;
    }
    g_lights_max = (unsigned)(128 * g_opt_lights / 100);
    DWORD at[7];
    for (int i = 0; i < 7; i++)
        at[i] = find_code(SITES[i].pat);
    for (int i = 0; i < 4; i++)
        if (!at[i]) {
            dbg("lights: site %d NOT FOUND", i);
            return;
        }
    int cones = at[4] && at[5] && at[6];
    for (int i = 0; i < (cones ? 7 : 4); i++)
        patch_call(at[i] + (DWORD)SITES[i].at, SITES[i].len, SITES[i].fn);
    if (g_opt_glow > 0)
        glow_install();
    dbg("lights: x%d%% at night, game %x+%x, %d places", g_opt_lights, (int)g_lights_game, (int)g_lights_offset,
        cones ? 7 : 4);
}

/* ------------------------------------------------------ bad model indices */

/*
 * Some mod models (the LA mod's helicopter rotors) have triangles whose
 * vertex indices go past the model's last vertex: 225 vertices, indices up to
 * 372. vision71.dll never checks them, so every loop over the triangles while
 * preparing the model (0x10093a30 in EM4 Deluxe and 911) reads and writes past
 * its arrays: heap corruption and a crash while loading, at a different place
 * each time. On the way into that function, every such index is set to 1 (the
 * first vertex: indices are 1-based), so the triangle becomes harmless.
 * Model: vertex count [m+0x14] (arrays [m+8] and [m+0xc] have count+1
 * entries), triangles [m+0x18], 16 bytes each (u16 group, a, b, c), count
 * [m+0x1c].
 */
#define VIS_PREPARE_CODE "81ECDC000000 53 55 8BAC24E8000000 56 57 8D4D40 E8"

DWORD g_vis_prepare_back; /* the function, after the 6 bytes we replace (used from asm) */

__attribute__((used)) void __cdecl em4p_fix_tris(BYTE *m)
{
    if (!m)
        return;
    WORD *t = *(WORD **)(m + 0x18);
    DWORD n = *(DWORD *)(m + 0x1c), nv = *(DWORD *)(m + 0x14), bad = 0;
    if (!t || !nv)
        return;
    for (DWORD i = 0; i < n; i++, t += 8)
        for (int k = 1; k <= 3; k++)
            if (t[k] == 0 || t[k] > nv) {
                t[k] = 1;
                bad++;
            }
    if (bad)
        dbg("model: %lu triangle indices past its %lu vertices set to the first one (%lu triangles)", bad, nv, n);
}

void vis_prepare(void);
__asm__(".text\n"
        "_vis_prepare: push 4(%esp)\n call _em4p_fix_tris\n add $4,%esp\n"
        "  sub $0xdc,%esp\n jmp *_g_vis_prepare_back\n");

/* Find `pat` (hex, ?? = any) once in the module `dll`; 0 if not exactly once. */
static DWORD find_in_module(const char *dll, const char *pat)
{
    BYTE *base = (BYTE *)GetModuleHandleA(dll);
    if (!base)
        return 0;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    BYTE want[64], any[64];
    int n = 0;
    for (const char *c = pat; c[0] && c[1] && n < 64;) {
        if (*c == ' ') {
            c++;
            continue;
        }
        any[n] = c[0] == '?';
        want[n] = any[n] ? 0 : (BYTE)(hex_digit(c[0]) * 16 + hex_digit(c[1]));
        n++;
        c += 2;
    }
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    DWORD found = 0;
    int hits = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE))
            continue;
        BYTE *p = base + sec[i].VirtualAddress, *end = p + sec[i].Misc.VirtualSize - n;
        for (; p < end; p++) {
            int j = 0;
            while (j < n && (any[j] || p[j] == want[j]))
                j++;
            if (j == n) {
                found = (DWORD)(DWORD_PTR)p;
                hits++;
            }
        }
    }
    return hits == 1 ? found : 0;
}

static void model_fix_install(void)
{
    DWORD at = find_in_module("vision71.dll", VIS_PREPARE_CODE);
    if (!at) {
        dbg("model fix: vision71 code NOT FOUND");
        return;
    }
    g_vis_prepare_back = at + 6;
    DWORD prot;
    if (VirtualProtect((void *)(DWORD_PTR)at, 6, PAGE_EXECUTE_READWRITE, &prot)) {
        BYTE *b = (BYTE *)(DWORD_PTR)at;
        b[0] = 0xE9; /* jmp vis_prepare; nop */
        *(DWORD *)(b + 1) = (DWORD)(DWORD_PTR)vis_prepare - (at + 5);
        b[5] = 0x90;
        VirtualProtect(b, 6, prot, &prot);
        FlushInstructionCache(GetCurrentProcess(), b, 6);
    }
    dbg("model fix: triangle indices checked at %x", (int)at);
}

/* --------------------------------------------- debug: unit availability */

/*
 * debug=1: log which mission numbers the game asks a unit's lists for
 * (0x64dd80 / 0x64ddc0 on Steam: unit->missioninfo(mission, freeplay_list)),
 * once per (mission, list), with whether the unit had an entry.
 */
#define UNIT_INFO_CODE "56 33F6 807C240C00 74?? 8D442408 50 83C12C EB?? 8D542408 52 83C11C E8"
DWORD g_unit_info_back[2];

__attribute__((used)) void __cdecl em4p_unit_info(DWORD unit, DWORD mission, DWORD freeplay, DWORD ret)
{
    static DWORD seen[64];
    static int n;
    DWORD key = mission * 2 + (freeplay & 0xff ? 1 : 0);
    for (int i = 0; i < n; i++)
        if (seen[i] == key)
            return;
    if (n < 64)
        seen[n++] = key;
    dbg("unit lookup: mission %lu in the %s list (called from %lx, unit %lx)", mission,
        freeplay & 0xff ? "freeplay" : "campaign", ret, unit);
}

void unit_info_a(void), unit_info_b(void);
__asm__(".text\n"
        "_unit_info_a: pushal\n push 32(%esp)\n push 44(%esp)\n push 44(%esp)\n push %ecx\n"
        "  call _em4p_unit_info\n add $16,%esp\n popal\n"
        "  push %esi\n xor %esi,%esi\n cmpb $0,0xc(%esp)\n jmp *_g_unit_info_back\n"
        "_unit_info_b: pushal\n push 32(%esp)\n push 44(%esp)\n push 44(%esp)\n push %ecx\n"
        "  call _em4p_unit_info\n add $16,%esp\n popal\n"
        "  push %esi\n xor %esi,%esi\n cmpb $0,0xc(%esp)\n jmp *_g_unit_info_back+4\n");

static void unit_log_install(void)
{
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int found = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections && found < 2; i++) {
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE))
            continue;
        BYTE *p = base + sec[i].VirtualAddress, *end = p + sec[i].Misc.VirtualSize - 32;
        for (; p < end && found < 2; p++)
            if (p[0] == 0x56 && p[1] == 0x33 && p[2] == 0xF6 && p[3] == 0x80 && p[4] == 0x7C && p[5] == 0x24 &&
                p[6] == 0x0C && p[7] == 0x00 && p[8] == 0x74 && p[10] == 0x8D && p[11] == 0x44 && p[14] == 0x50 &&
                p[15] == 0x83 && p[16] == 0xC1 && p[17] == 0x2C) {
                DWORD at = (DWORD)(DWORD_PTR)p;
                g_unit_info_back[found] = at + 8;
                DWORD prot;
                if (VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &prot)) {
                    p[0] = 0xE9;
                    *(DWORD *)(p + 1) =
                        (DWORD)(DWORD_PTR)(found ? unit_info_b : unit_info_a) - (at + 5);
                    p[5] = p[6] = p[7] = 0x90;
                    VirtualProtect(p, 8, prot, &prot);
                    FlushInstructionCache(GetCurrentProcess(), p, 8);
                }
                dbg("unit lookup %d hooked at %x", found, (int)at);
                found++;
                p += 8;
            }
    }
}

static void cam_install(void)
{
    DWORD edge = find_code(CAM_EDGE_CODE);
    if (!edge || !operand_is(edge + 32, 10.0f) || !operand_is(edge + 45, 0.3f)) {
        dbg("camera: edge scrolling code NOT FOUND (unknown build)");
        return;
    }
    peek(edge + 2, &g_cam_game, 4);
    peek(edge + 14, &g_cam_offset, 4);
    if (g_opt_cam_inertia)
        poke_code(edge + 32, (DWORD)(DWORD_PTR)&g_cam_rate);
    if (g_opt_cam_speed)
        poke_code(edge + 45, (DWORD)(DWORD_PTR)&g_cam_zoomk);
    dbg("camera: edge scrolling at %x, game %x, camera +%x", (int)edge, (int)g_cam_game, (int)g_cam_offset);

    DWORD kb = find_code(CAM_KB_CODE);
    if (kb && operand_is(kb + 4, 0.01f)) {
        DWORD call = kb + 77;
        LONG rel = 0;
        peek(call + 1, &rel, 4);
        g_kb_move = (kb_move_fn)(DWORD_PTR)(call + 5 + (DWORD)rel);
        poke_code(call + 1, (DWORD)(DWORD_PTR)cam_kb_move - (call + 5));
        poke_code(kb + 4, (DWORD)(DWORD_PTR)&g_kb_always);
        dbg("camera: keyboard at %x", (int)kb);
    } else {
        dbg("camera: keyboard code NOT FOUND");
    }
    CloseHandle(CreateThread(NULL, 0, cam_thread, NULL, 0, NULL));
}

/* ----------------------------------------------------- flatter camera angle */

/*
 * With the angle unlocker letting the camera look flatter than the game's 47
 * degrees, two things the game does with "the point of the ground under this
 * spot of the screen" (0x558b10 on Steam) go wrong, because that point gets
 * very far away or off the map:
 *
 *   - every frame it checks the four corners of the screen (0x631ebd) and,
 *     if one is off the map, pushes the camera back in: at a flat angle the
 *     top corners are always off the map and the camera is thrown across it;
 *   - tilting / turning (0x624930, and every frame in 0x630a50) orbits
 *     around the point in the middle of the screen;
 *   - the minimap (0x715fc9) takes that same point as where the camera looks,
 *     and a click puts it on the clicked spot: the camera lands far away.
 *
 * For those calls only, a far point is brought to `max` x the camera's
 * height from the camera, in the same direction, and a corner that does not
 * hit the ground counts as the ground under the camera. At the game's angles
 * the points are nearer than that and nothing changes.
 */
#define PIVOT_MAX 1.5f  /* middle of the screen */
#define CORNER_MAX 3.0f /* corners of the screen */

typedef char(__cdecl *pick_fn)(const float *screen, float *out);
static pick_fn g_pick;

static char pick_near(const float *screen, float *out, float factor, int miss_under_camera)
{
    char hit = g_pick(screen, out);
    DWORD game = 0, cam = 0;
    float c[3], ground;
    if (!peek(g_cam_game, &game, 4) || !game || !peek(game + g_cam_offset, &cam, 4) || !cam ||
        !peek(cam + 0x20, c, 8) || !peek(cam + 0x40, &c[2], 4) || !peek(cam + 0x44, &ground, 4))
        return hit;
    if (!hit) {
        if (!miss_under_camera)
            return hit;
        out[0] = c[0];
        out[1] = c[1];
        out[2] = ground;
        return 1;
    }
    float h = c[2] - ground;
    if (h < 100.0f)
        h = 100.0f;
    float d[3] = {out[0] - c[0], out[1] - c[1], out[2] - c[2]};
    float len = __builtin_sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    float max = h * factor;
    if (len > max) {
        for (int i = 0; i < 3; i++)
            out[i] = c[i] + d[i] * (max / len);
    }
    return hit;
}

static char __cdecl cam_pick(const float *screen, float *out) { return pick_near(screen, out, PIVOT_MAX, 0); }

/*
 * Below 30 degrees the corners are not checked at all: each one counts
 * as the ground under the camera, so the camera can go up to the edge of the
 * map and look out over it without being pushed back. Above that the game's
 * own check applies (with far corners brought nearer).
 */
#define CORNER_FREE_PITCH 29.95f /* below 30; at 30 the game's check applies */
static char __cdecl corner_pick(const float *screen, float *out)
{
    DWORD game = 0, cam = 0;
    float pitch = 90.0f, c[2], ground;
    if (peek(g_cam_game, &game, 4) && game && peek(game + g_cam_offset, &cam, 4) && cam &&
        peek(cam + 0x34, &pitch, 4) && pitch < CORNER_FREE_PITCH && peek(cam + 0x20, c, 8) && peek(cam + 0x44, &ground, 4)) {
        out[0] = c[0];
        out[1] = c[1];
        out[2] = ground;
        return 1;
    }
    return pick_near(screen, out, CORNER_MAX, 1);
}

/* Screen corners kept on the map (0x631ebd on Steam): +10 call pick(corner, out). */
#define CORNER_CODE "8D4424?? 50 8D4C24?? 51 E8???????? 83C408 84C0 75?? 8D5424?? 52 8D4424?? 68000043C4 50 E8"

/* Tilt / turn every frame (0x630d66 on Steam): +71 call pick(screen centre, out). */
#define PIVOT2_CODE                                                                                                    "8D4C24?? F30F59C8 0F57C0 51 8D9424???????? 52 F30F118C24???????? F30F118424???????? F30F118424???????? "        "F30F114424?? F30F114424?? F30F114424?? F30F114424?? E8"

/* Minimap (0x715fa2 on Steam): +39 call pick(screen centre, out). */
#define MINIMAP_CODE "8D86???????? F30F59C1 8DBE???????? F30F114004 0F57C0 57 F30F59D1 50 F30F1110 F30F114008 E8"

/* Point the `call rel32` at `call` to `fn`; returns the old target. */
static DWORD hook_call(DWORD call, void *fn)
{
    LONG rel = 0;
    peek(call + 1, &rel, 4);
    poke_code(call + 1, (DWORD)(DWORD_PTR)fn - (call + 5));
    return call + 5 + (DWORD)rel;
}

/* Tilt / turn (0x62495b on Steam): +72 call pick(screen centre, out). */
#define PIVOT_CODE                                                                                                 \
    "8D4424?? F30F59C8 0F57C0 50 8D8C24???????? 51 F30F118C24???????? F30F118424???????? F30F118424???????? "    \
    "F30F114424?? F30F114424?? F30F114424?? F30F114424?? E8????????"

static void pivot_install(void)
{
    if (!g_cam_game) { /* found by cam_install; without it, find it here */
        DWORD edge = find_code(CAM_EDGE_CODE);
        if (edge) {
            peek(edge + 2, &g_cam_game, 4);
            peek(edge + 14, &g_cam_offset, 4);
        }
    }
    DWORD tilt = find_code(PIVOT_CODE), corner = find_code(CORNER_CODE), minimap = find_code(MINIMAP_CODE);
    DWORD tilt2 = find_code(PIVOT2_CODE);
    if (!tilt || !tilt2 || !corner || !minimap || !g_cam_game) {
        dbg("angle: code NOT FOUND (tilt %x/%x, corners %x, minimap %x)", (int)tilt, (int)tilt2, (int)corner,
            (int)minimap);
        return;
    }
    g_pick = (pick_fn)(DWORD_PTR)hook_call(tilt + 71, (void *)cam_pick);
    hook_call(corner + 10, (void *)corner_pick); /* all three call the same function */
    hook_call(tilt2 + 71, (void *)cam_pick);
    hook_call(minimap + 39, (void *)cam_pick);
    dbg("angle: tilt pivot at %x and %x, screen corners at %x, minimap at %x", (int)(tilt + 71), (int)(tilt2 + 71), (int)(corner + 10),
        (int)(minimap + 39));
}

/* -------------------------------------------------------------- options */

static void read_options(void)
{
    char ini[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, ini, MAX_PATH - 16);
    while (n && ini[n - 1] != '\\')
        n--;
    lstrcpyA(ini + n, "em4p.ini");
    g_opt_borderless = (int)GetPrivateProfileIntA("em4p", "borderless", 1, ini);
    g_opt_qe = (int)GetPrivateProfileIntA("em4p", "qe_rotate", 0, ini);
    /* camera_tuning: older em4p.ini, both at once */
    int both = (int)GetPrivateProfileIntA("em4p", "camera_tuning", 0, ini);
    g_opt_cam_inertia = (int)GetPrivateProfileIntA("em4p", "camera_inertia", both, ini);
    g_opt_cam_speed = (int)GetPrivateProfileIntA("em4p", "camera_speed", both, ini);
    g_opt_cam = g_opt_cam_inertia || g_opt_cam_speed;
    g_opt_angle = (int)GetPrivateProfileIntA("em4p", "angle_fix", 0, ini);
    int inertia = (int)GetPrivateProfileIntA("em4p", "camera_inertia_ms", 200, ini);
    g_cam_rate = inertia > 0 ? 1000.0f / (float)inertia : 1000.0f;
    g_cam_near = (int)GetPrivateProfileIntA("em4p", "camera_speed_near", 30, ini);
    g_cam_far = (int)GetPrivateProfileIntA("em4p", "camera_speed_far", 150, ini);
    g_opt_debug = (int)GetPrivateProfileIntA("em4p", "debug", 0, ini);
    g_opt_night = (int)GetPrivateProfileIntA("em4p", "night_light", 100, ini);
    g_opt_lights = (int)GetPrivateProfileIntA("em4p", "night_lights", 100, ini);
    g_opt_glow = (int)GetPrivateProfileIntA("em4p", "night_glow", 0, ini);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        g_self = inst;
        (void)EM4P_MARKER;
        read_options();
        if (g_opt_borderless)
            SetProcessDPIAware(); /* no blurry Windows scaling */
        /* Loaded with the game's imports, so this runs on the thread that
         * will create the window. */
        g_hook = SetWindowsHookExA(WH_CBT, cbt_proc, NULL, GetCurrentThreadId());
        g_main_tid = GetCurrentThreadId();
        if (g_opt_debug)
            AddVectoredExceptionHandler(1, watch_handler);
        if (g_opt_debug)
            AddVectoredExceptionHandler(1, crash_handler);
    }
    return TRUE;
}
