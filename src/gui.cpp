// em4p-gui: Dear ImGui front end (Win32 + DirectX 11, both part of Windows).
//
// All patching logic lives in the C core (patcher.c); this file only draws the
// window and calls it. Pick or drop an executable, read its status, patch or
// restore.

#include <d3d11.h>
#include <shellapi.h>
#include <windows.h>
#include <commdlg.h>

#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

extern "C" {
#include "borderless.h"
#include "patcher.h"
#include "win.h"
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

#define WIDEN2(s) L##s
#define WIDEN(s) WIDEN2(s)
#define EM4P_VERSION_W WIDEN(EM4P_VERSION)

// ------------------------------------------------------------------ helpers

static std::string to_utf8(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? (size_t)n : 1, '\0');
    if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    s.resize(strlen(s.c_str()));
    return s;
}

// ------------------------------------------------------- Steam game detection

struct Install {
    std::string label; // "EMERGENCY 4 Deluxe (Steam)"
    std::string exe;   // UTF-8 path to Em4.exe
};

static std::string slashes(std::string s)
{
    for (auto &c : s)
        if (c == '/')
            c = '\\';
    return s;
}

// Steam library roots: SteamPath plus every "path" in libraryfolders.vdf.
static std::vector<std::string> steam_libraries()
{
    std::vector<std::string> libs;
    wchar_t steam[MAX_PATH];
    DWORD sz = sizeof(steam);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, steam,
                     &sz) != ERROR_SUCCESS)
        return libs;
    std::string root = slashes(to_utf8(steam));
    libs.push_back(root);

    uint8_t *d = nullptr;
    size_t n = 0;
    if (fio_read((root + "\\steamapps\\libraryfolders.vdf").c_str(), &d, &n) != FIO_OK)
        return libs;
    std::string vdf((const char *)d, n);
    free(d);
    // Lines look like:   "path"		"D:\\Steam"
    for (size_t at = vdf.find("\"path\""); at != std::string::npos; at = vdf.find("\"path\"", at + 6)) {
        size_t q1 = vdf.find('"', at + 6);
        size_t q2 = q1 == std::string::npos ? q1 : vdf.find('"', q1 + 1);
        if (q2 == std::string::npos)
            break;
        std::string p;
        for (size_t i = q1 + 1; i < q2; i++) {
            if (vdf[i] == '\\' && i + 1 < q2 && vdf[i + 1] == '\\')
                i++;
            p += vdf[i];
        }
        p = slashes(p);
        bool dup = false;
        for (auto &l : libs)
            dup = dup || lstrcmpiA(l.c_str(), p.c_str()) == 0;
        if (!dup)
            libs.push_back(p);
    }
    return libs;
}

static std::vector<Install> detect_installs()
{
    static const struct {
        const char *folder, *label;
    } GAMES[] = {
        {"EMERGENCY 4 Deluxe", "EMERGENCY 4 Deluxe (Steam)"},
        {"911 First Responders", "911: First Responders (Steam)"},
    };
    std::vector<Install> found;
    for (auto &lib : steam_libraries())
        for (auto &g : GAMES) {
            std::string exe = lib + "\\steamapps\\common\\" + g.folder + "\\Em4.exe";
            if (fio_exists(exe.c_str()))
                found.push_back({g.label, exe});
        }
    return found;
}

static std::vector<Install> g_installs;

static bool pick_exe(HWND owner, std::string &out)
{
    std::wstring dir;
    if (!g_installs.empty()) {
        std::string d = g_installs[0].exe.substr(0, g_installs[0].exe.find_last_of('\\'));
        int n = MultiByteToWideChar(CP_UTF8, 0, d.c_str(), -1, nullptr, 0);
        dir.resize(n > 0 ? (size_t)n : 1);
        MultiByteToWideChar(CP_UTF8, 0, d.c_str(), -1, &dir[0], n);
    }
    wchar_t path[MAX_PATH * 4] = L"";
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"EMERGENCY 4 / 911 executable (*.exe)\0*.exe\0All files\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = sizeof(path) / sizeof(path[0]);
    ofn.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
    ofn.lpstrTitle = L"Choose em4.exe / Em4Deluxe.exe (not the ModInstaller)";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn))
        return false;
    out = to_utf8(path);
    return true;
}

// -------------------------------------------------------------------- state

struct LogLine {
    std::string text;
    bool error;
};

struct App {
    char path[EM4P_PATH_MAX] = "";
    bool loaded = false;       // `report` describes `path`
    em4p_report report = {};
    std::string load_error;
    bool force = false;        // allow unknown builds
    bool want_laa = true;
    bl_state borderless = BL_NOT_INSTALLED;
    bool want_borderless = false;
    char cfg_res[64] = "";     // r_xres x r_yres from em4.cfg, for display
    bool cfg_windowed = false; // em4.cfg has r_fullscreen 0
    std::vector<LogLine> log;
    bool scroll_log = false;

    void add_log(const std::string &s, bool err)
    {
        log.push_back({s, err});
        scroll_log = true;
    }

    void load(const std::string &p)
    {
        snprintf(path, sizeof(path), "%s", p.c_str());
        reload();
    }

    void reload()
    {
        char msg[2048];
        loaded = path[0] && em4p_inspect(path, &report, msg, sizeof(msg)) == EM4P_OK;
        load_error = (loaded || !path[0]) ? "" : msg;
        force = false;
        borderless = loaded ? em4p_borderless_state(path) : BL_NOT_INSTALLED;
        want_borderless = borderless == BL_INSTALLED;
        char x[16], y[16], fs[8];
        cfg_windowed = loaded && em4p_cfg_get(path, "r_fullscreen", fs, sizeof(fs)) && fs[0] == '0';
        if (loaded && em4p_cfg_get(path, "r_xres", x, sizeof(x)) && em4p_cfg_get(path, "r_yres", y, sizeof(y)))
            snprintf(cfg_res, sizeof(cfg_res), "%sx%s %s", x, y, cfg_windowed ? "windowed" : "fullscreen");
        else
            snprintf(cfg_res, sizeof(cfg_res), "em4.cfg not found");
    }
};

static App g_app;
static std::string g_dropped;

// --------------------------------------------------------------------- draw

static void row(const char *label, const char *value, ImVec4 color = ImVec4(0, 0, 0, 0))
{
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextDisabled("%s", label);
    ImGui::TableNextColumn();
    if (color.w > 0)
        ImGui::TextColored(color, "%s", value);
    else
        ImGui::TextUnformatted(value);
}

static void draw(HWND hwnd)
{
    App &a = g_app;
    const ImVec4 green(0.45f, 0.85f, 0.45f, 1), yellow(0.95f, 0.80f, 0.35f, 1), red(0.95f, 0.45f, 0.40f, 1);

    const ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("main", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);

    // Executable
    ImGui::SeparatorText("Executable");
    if (!g_installs.empty()) {
        const char *preview = "Choose an installed game...";
        for (auto &in : g_installs)
            if (lstrcmpiA(in.exe.c_str(), slashes(a.path).c_str()) == 0)
                preview = in.label.c_str();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##installs", preview)) {
            for (auto &in : g_installs) {
                bool sel = lstrcmpiA(in.exe.c_str(), slashes(a.path).c_str()) == 0;
                std::string item = in.label + "    " + in.exe;
                if (ImGui::Selectable(item.c_str(), sel))
                    a.load(in.exe);
            }
            ImGui::EndCombo();
        }
    }
    float browse_w = ImGui::CalcTextSize("Browse...").x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SetNextItemWidth(-browse_w - ImGui::GetStyle().ItemSpacing.x);
    if (ImGui::InputTextWithHint("##path", "Pick or drop em4.exe here", a.path, sizeof(a.path),
                                 ImGuiInputTextFlags_EnterReturnsTrue))
        a.reload();
    ImGui::SameLine();
    std::string picked;
    if (ImGui::Button("Browse...") && pick_exe(hwnd, picked))
        a.load(picked);

    // Status
    ImGui::SeparatorText("Status");
    if (!a.loaded) {
        if (a.load_error.empty())
            ImGui::TextDisabled("No executable selected.");
        else
            ImGui::TextColored(red, "%s", a.load_error.c_str());
    } else if (ImGui::BeginTable("status", 2, ImGuiTableFlags_SizingFixedFit)) {
        const em4p_report &r = a.report;
        char buf[256];
        if (r.build)
            row("Build", r.build->name, green);
        else {
            snprintf(buf, sizeof(buf), "Unknown (timestamp 0x%08X, %zu bytes)", (unsigned)r.pe.timestamp,
                     r.file_size);
            row("Build", buf, yellow);
        }
        row("Steam DRM stub", r.steamstub ? "yes (.bind section)" : "no");
        row("Memory", r.laa ? "up to 4 GB (large address aware)" : "2 GB (not patched)", r.laa ? green : yellow);
        if (r.win32_version_bad) {
            snprintf(buf, sizeof(buf), "Win32VersionValue = 0x%08X, damaged by the old mempatch.c",
                     (unsigned)r.pe.win32_version_value);
            row("Header", buf, red);
        }
        row("Checksum", !r.checksum_set ? "not used" : r.checksum_valid ? "valid" : "INVALID",
            r.checksum_set && !r.checksum_valid ? red : ImVec4(0, 0, 0, 0));
        row("Display (em4.cfg)", a.cfg_res);
        snprintf(buf, sizeof(buf), "%s", r.backup_exists ? "present" : "none");
        row("Backup", buf);
        if (r.backup_exists) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", r.backup_path);
        }
        ImGui::EndTable();
    }

    // Patches
    ImGui::SeparatorText("Patches");
    ImGui::BeginDisabled(!a.loaded);
    ImGui::Checkbox("Large address aware (up to 4 GB on 64-bit Windows)", &a.want_laa);
    if (a.loaded) {
        ImGui::SameLine();
        if (a.report.laa)
            ImGui::TextColored(green, "applied");
        else
            ImGui::TextDisabled("not applied");
    }
    int sw = 0, sh = 0;
    em4p_screen_size(&sw, &sh);
    char bl_label[128];
    snprintf(bl_label, sizeof(bl_label), "Borderless window at %dx%d (stable Alt+Tab)", sw, sh);
    ImGui::BeginDisabled(a.borderless == BL_FOREIGN);
    ImGui::Checkbox(bl_label, &a.want_borderless);
    ImGui::EndDisabled();
    if (a.loaded) {
        ImGui::SameLine();
        if (a.borderless == BL_INSTALLED && !a.cfg_windowed)
            ImGui::TextColored(yellow, "em4.cfg was set back to fullscreen; Apply fixes it");
        else if (a.borderless == BL_INSTALLED)
            ImGui::TextColored(green, "applied");
        else if (a.borderless == BL_FOREIGN)
            ImGui::TextColored(yellow, "another dinput8.dll is installed");
        else
            ImGui::TextDisabled("not applied");
    }
    if (a.loaded && !a.report.build)
        ImGui::Checkbox("Patch anyway: I am sure this is the game executable", &a.force);
    ImGui::EndDisabled();

    // Actions: make the game match the checkboxes.
    ImGui::Spacing();
    bool laa_todo = a.loaded && a.want_laa && (!a.report.laa || a.report.win32_version_bad) &&
                    (a.report.build || a.force);
    bool bl_applied = a.borderless == BL_INSTALLED && a.cfg_windowed;
    bool bl_todo = a.loaded && a.borderless != BL_FOREIGN &&
                   (a.want_borderless ? !bl_applied : a.borderless == BL_INSTALLED);
    ImGui::BeginDisabled(!laa_todo && !bl_todo);
    if (ImGui::Button("Apply")) {
        char msg[2048];
        em4p_result r;
        if (laa_todo) {
            r = em4p_patch(a.path, a.force ? EM4P_FLAG_FORCE : 0, msg, sizeof(msg));
            a.add_log(msg, r != EM4P_OK && r != EM4P_NOTHING_TO_DO);
        }
        if (bl_todo) {
            const uint8_t *dll;
            size_t n;
            if (!a.want_borderless)
                r = em4p_borderless_remove(a.path, msg, sizeof(msg));
            else if (em4p_embedded_dll(&dll, &n))
                r = em4p_borderless_install(a.path, dll, n, sw, sh, msg, sizeof(msg));
            else {
                r = EM4P_ERR_IO;
                snprintf(msg, sizeof(msg), "The borderless DLL is missing from this build of em4p.");
            }
            a.add_log(msg, r != EM4P_OK && r != EM4P_NOTHING_TO_DO);
        }
        a.reload();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!(a.loaded && a.report.backup_exists));
    if (ImGui::Button("Restore original")) {
        char msg[2048];
        em4p_result r = em4p_restore(a.path, msg, sizeof(msg));
        a.add_log(msg, r != EM4P_OK && r != EM4P_NOTHING_TO_DO);
        a.reload();
    }
    ImGui::EndDisabled();
    if (a.loaded && !a.report.backup_exists && a.report.laa) {
        ImGui::SameLine();
        ImGui::TextDisabled("(no backup; on Steam, \"Verify integrity of game files\" restores it)");
    }

    // Log
    ImGui::SeparatorText("Log");
    if (ImGui::BeginChild("log", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        for (const LogLine &l : a.log) {
            ImGui::PushStyleColor(ImGuiCol_Text, l.error ? red : ImGui::GetStyleColorVec4(ImGuiCol_Text));
            ImGui::TextWrapped("%s", l.text.c_str());
            ImGui::PopStyleColor();
        }
        if (a.scroll_log) {
            ImGui::SetScrollHereY(1.0f);
            a.scroll_log = false;
        }
    }
    ImGui::EndChild();

    ImGui::End();
}

// ------------------------------------------------------------ D3D11 plumbing

static ID3D11Device *g_device;
static ID3D11DeviceContext *g_context;
static IDXGISwapChain *g_swapchain;
static ID3D11RenderTargetView *g_rtv;
static UINT g_resize_w, g_resize_h;

static void create_rtv()
{
    ID3D11Texture2D *back = nullptr;
    g_swapchain->GetBuffer(0, IID_PPV_ARGS(&back));
    g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
}

static void release_rtv()
{
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
}

static bool create_device(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                               D3D11_SDK_VERSION, &sd, &g_swapchain, &g_device, &got, &g_context);
    if (hr == DXGI_ERROR_UNSUPPORTED) // no GPU driver: software renderer
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
                                           &sd, &g_swapchain, &g_device, &got, &g_context);
    if (hr != S_OK)
        return false;
    create_rtv();
    return true;
}

static void release_device()
{
    release_rtv();
    if (g_swapchain) g_swapchain->Release();
    if (g_context) g_context->Release();
    if (g_device) g_device->Release();
}

static LRESULT WINAPI wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
        return true;
    switch (msg) {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            g_resize_w = LOWORD(lp);
            g_resize_h = HIWORD(lp);
        }
        return 0;
    case WM_DROPFILES: {
        wchar_t file[MAX_PATH * 4];
        if (DragQueryFileW((HDROP)wp, 0, file, sizeof(file) / sizeof(file[0])))
            g_dropped = to_utf8(file);
        DragFinish((HDROP)wp);
        return 0;
    }
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_KEYMENU)
            return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// --------------------------------------------------------------------- main

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    ImGui_ImplWin32_EnableDpiAwareness();
    float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));

    WNDCLASSEXW wc = {sizeof(wc), CS_CLASSDC, wnd_proc, 0, 0, inst, nullptr,
                      LoadCursorW(nullptr, MAKEINTRESOURCEW(32512) /* IDC_ARROW */), nullptr, nullptr, L"EM4P",
                      nullptr};
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"EM4 Memory Patcher " EM4P_VERSION_W, WS_OVERLAPPEDWINDOW,
                              CW_USEDEFAULT, CW_USEDEFAULT, (int)(680 * scale), (int)(560 * scale), nullptr, nullptr,
                              inst, nullptr);
    if (!create_device(hwnd)) {
        release_device();
        MessageBoxW(nullptr, L"Could not initialise Direct3D 11.", L"EM4 Memory Patcher", MB_ICONERROR);
        return 1;
    }
    DragAcceptFiles(hwnd, TRUE);
    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr; // write nothing next to the exe
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGuiStyle &style = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    style.FontSizeBase = 16.0f;
    style.FrameRounding = 3.0f;
    style.GrabRounding = 3.0f;
    style.WindowPadding = ImVec2(12, 12);
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;

    // Segoe UI ships with Windows; fall back to ImGui's built-in font.
    wchar_t windir[MAX_PATH];
    if (GetWindowsDirectoryW(windir, MAX_PATH)) {
        std::string font = to_utf8(windir) + "\\Fonts\\segoeui.ttf";
        if (GetFileAttributesA(font.c_str()) != INVALID_FILE_ATTRIBUTES)
            io.Fonts->AddFontFromFileTTF(font.c_str());
    }

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    // Find EM4 / 911 in the Steam libraries and show the first one (read only).
    g_installs = detect_installs();
    if (!g_installs.empty())
        g_app.load(g_installs[0].exe);

    bool done = false;
    int busy_frames = 3;
    while (!done) {
        // Sleep until there is input instead of redrawing at 60 fps; after any
        // event draw a few more frames so ImGui can settle (hover, clicks).
        if (busy_frames == 0)
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 500, QS_ALLINPUT);
        else
            busy_frames--;
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT)
                done = true;
            busy_frames = 3;
        }
        if (done)
            break;

        if (g_resize_w && g_resize_h) {
            release_rtv();
            g_swapchain->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
            g_resize_w = g_resize_h = 0;
            create_rtv();
        }
        if (!g_dropped.empty()) {
            g_app.load(g_dropped);
            g_dropped.clear();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        draw(hwnd);
        ImGui::Render();

        const float clear[4] = {0.1f, 0.1f, 0.1f, 1.0f};
        g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_context->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swapchain->Present(1, 0);
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    release_device();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}
