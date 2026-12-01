/*
 * EM4P borderless: a dinput8.dll placed next to Em4.exe.
 *
 * EMERGENCY 4 loads dinput8.dll at start-up, and Windows looks in the game
 * folder first. This DLL:
 *   - forwards DirectInput to the real dinput8.dll in the system folder;
 *   - makes the game DPI aware, so it is not scaled (and blurred) by Windows;
 *   - turns the game window into a borderless window covering its monitor;
 *   - releases the mouse clip when the game loses focus, so Alt+Tab works.
 *
 * It does not touch the game's code or files. The game must run windowed
 * (r_fullscreen 0) at the monitor resolution; em4p sets that in em4.cfg.
 * To remove the patch, delete this file.
 */
#include <windows.h>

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

HRESULT WINAPI DirectInput8Create(HINSTANCE inst, DWORD ver, REFIID riid, LPVOID *out, LPUNKNOWN outer)
{
    create_fn f = (create_fn)(void *)real_proc("DirectInput8Create");
    return f ? f(inst, ver, riid, out, outer) : E_FAIL;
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

static HHOOK g_hook;
static WNDPROC g_orig_proc;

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
    SetWindowPos(w, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

static LRESULT CALLBACK game_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_STYLECHANGING:
        /* The game may set its own style later; keep it frameless. */
        if (wp == (WPARAM)GWL_STYLE) {
            STYLESTRUCT *ss = (STYLESTRUCT *)lp;
            ss->styleNew = (ss->styleNew & ~FRAME_STYLES) | WS_POPUP;
        } else if (wp == (WPARAM)GWL_EXSTYLE) {
            ((STYLESTRUCT *)lp)->styleNew &= ~FRAME_EXSTYLES;
        }
        break;
    case WM_WINDOWPOSCHANGING: {
        /* Whatever size or position the game asks for, cover the monitor. */
        WINDOWPOS *pos = (WINDOWPOS *)lp;
        if (!IsIconic(w) && (pos->flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE)) {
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
        if (!wp)
            ClipCursor(NULL); /* let the mouse leave when Alt+Tabbing out */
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

/* Is this the game's main window? Top level, and not a system class. */
static int is_game_window(HWND w, const CREATESTRUCTA *cs)
{
    if (cs->hwndParent || (cs->style & WS_CHILD))
        return 0;
    char cls[64];
    if (!GetClassNameA(w, cls, sizeof(cls)))
        return 0;
    return cls[0] != '#' && lstrcmpiA(cls, "IME") != 0 && lstrcmpiA(cls, "MSCTFIME UI") != 0;
}

static LRESULT CALLBACK cbt_proc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HCBT_CREATEWND) {
        HWND w = (HWND)wp;
        CBT_CREATEWNDA *cw = (CBT_CREATEWNDA *)lp;
        if (is_game_window(w, cw->lpcs)) {
            g_orig_proc = (WNDPROC)SetWindowLongPtrA(w, GWLP_WNDPROC, (LONG_PTR)game_proc);
            UnhookWindowsHookEx(g_hook); /* only the first (main) window */
            g_hook = NULL;
        }
    }
    return CallNextHookEx(NULL, code, wp, lp);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        (void)EM4P_MARKER;
        SetProcessDPIAware();
        /* Loaded with the game's imports, so this runs on the thread that
         * will create the window. */
        g_hook = SetWindowsHookExA(WH_CBT, cbt_proc, NULL, GetCurrentThreadId());
    }
    return TRUE;
}
