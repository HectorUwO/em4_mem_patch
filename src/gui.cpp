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
#include "movies.h"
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
    dll_features dll = {};       // our dinput8.dll and its em4p.ini options
    bool want_borderless = false;
    int wasd = -1;               // keys.xml: 1 on, 0 off, -1 not found
    bool want_wasd = false;      // W/A/S/D in keys.xml
    bool want_qe = false;        // Q/E rotation in the DLL (experimental)
    bool want_inertia = false;   // camera inertia in the DLL (experimental)
    bool want_speed = false;     // camera speed by zoom in the DLL (experimental)
    bool want_angle = false;     // angle unlocker (em4.cfg)
    int cam_inertia = EM4P_CAM_INERTIA_MS, cam_near = EM4P_CAM_SPEED_NEAR, cam_far = EM4P_CAM_SPEED_FAR;
    bool want_lights = false;    // dynamic lights in the DLL
    bool want_sun = false;       // dynamic sun and moon in the DLL
    bool want_fps = false;       // FPS fixes in the DLL
    int lights_gain = EM4P_LIGHTS_GAIN, sun_strength = EM4P_SUN_STRENGTH;
    int pitch_min = EM4P_PITCH_MIN_GAME, pitch_max = EM4P_PITCH_MAX_GAME; // degrees in em4.cfg now
    int want_pitch_min = EM4P_PITCH_MIN_GAME, want_pitch_max = EM4P_PITCH_MAX_GAME;
    movies_state movies = MOVIES_NONE;
    bool want_skip_movies = false;
    char cfg_res[64] = "";     // r_xres x r_yres from em4.cfg, for display
    int cfg_w = 0, cfg_h = 0;  // resolution in em4.cfg (0 = no em4.cfg)
    int sel_w = 0, sel_h = 0;  // resolution chosen in the combo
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
        dll = {};
        if (loaded)
            em4p_dll_features(path, &dll);
        want_borderless = dll.installed && dll.borderless;
        wasd = loaded ? em4p_wasd_state(path) : -1;
        want_wasd = wasd == 1;
        want_qe = dll.installed && dll.qe_rotate;
        want_inertia = dll.installed && dll.camera_inertia;
        want_speed = dll.installed && dll.camera_speed;
        cam_inertia = dll.camera_inertia_ms;
        cam_near = dll.camera_speed_near;
        cam_far = dll.camera_speed_far;
        want_lights = dll.installed && dll.dynamic_lights;
        want_sun = dll.installed && dll.dynamic_sun;
        want_fps = dll.installed && dll.fps_fixes;
        lights_gain = dll.lights_gain;
        sun_strength = dll.sun_strength;
        if (loaded)
            em4p_get_pitch_limits(path, &pitch_min, &pitch_max);
        want_pitch_min = pitch_min;
        want_pitch_max = pitch_max;
        want_angle = pitch_min != EM4P_PITCH_MIN_GAME || pitch_max != EM4P_PITCH_MAX_GAME;
        movies = loaded ? em4p_movies_state(path) : MOVIES_NONE;
        want_skip_movies = movies == MOVIES_SKIPPED;
        char x[16], y[16];
        cfg_w = cfg_h = 0;
        if (loaded && em4p_cfg_get(path, "r_xres", x, sizeof(x)) && em4p_cfg_get(path, "r_yres", y, sizeof(y))) {
            cfg_w = atoi(x);
            cfg_h = atoi(y);
            snprintf(cfg_res, sizeof(cfg_res), "%dx%d", cfg_w, cfg_h);
        } else {
            snprintf(cfg_res, sizeof(cfg_res), "em4.cfg not found (start the game once)");
        }
        sel_w = cfg_w;
        sel_h = cfg_h;
    }
};

static App g_app;
static std::string g_dropped;

// --------------------------------------------------------------------- draw

static const ImVec4 COL_GREEN(0.45f, 0.85f, 0.45f, 1), COL_YELLOW(0.95f, 0.80f, 0.35f, 1),
    COL_RED(0.95f, 0.45f, 0.40f, 1), COL_DIM(0.60f, 0.60f, 0.65f, 1);

// Text at the right edge of the current line.
static void right_text(ImVec4 color, const char *text)
{
    ImGui::SameLine();
    float w = ImGui::CalcTextSize(text).x;
    float avail = ImGui::GetContentRegionAvail().x;
    if (avail > w)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - w);
    ImGui::TextColored(color, "%s", text);
}

// "(?)" that shows `text` on hover.
static void help(const char *text)
{
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

/*
 * One patch: checkbox, optional [experimental] tag, help and, on the right,
 * its state in the game: on / off, "pending" if Apply would change it, or
 * `note` when it cannot be used.
 */
static void feature(const char *label, bool *want, bool loaded, bool applied, bool pending, const char *tip,
                    bool experimental = false, bool usable = true, const char *note = nullptr)
{
    ImGui::BeginDisabled(!usable);
    ImGui::Checkbox(label, want);
    ImGui::EndDisabled();
    if (experimental) {
        ImGui::SameLine();
        ImGui::TextColored(COL_YELLOW, "[experimental]");
    }
    help(tip);
    if (!loaded)
        return;
    if (!usable && note)
        right_text(COL_DIM, note);
    else if (pending)
        right_text(COL_YELLOW, "pending");
    else if (applied)
        right_text(COL_GREEN, "on");
    else
        right_text(COL_DIM, "off");
}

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
    const ImGuiStyle &st = ImGui::GetStyle();

    const ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("main", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);

    // ------------------------------------------------------------ executable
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
    float browse_w = ImGui::CalcTextSize("Browse...").x + st.FramePadding.x * 2;
    ImGui::SetNextItemWidth(-browse_w - st.ItemSpacing.x);
    if (ImGui::InputTextWithHint("##path", "Pick or drop em4.exe here", a.path, sizeof(a.path),
                                 ImGuiInputTextFlags_EnterReturnsTrue))
        a.reload();
    ImGui::SameLine();
    std::string picked;
    if (ImGui::Button("Browse...") && pick_exe(hwnd, picked))
        a.load(picked);

    // ---------------------------------------------------------- status line
    const em4p_report &r = a.report;
    char buf[256];
    if (!a.loaded) {
        if (a.load_error.empty())
            ImGui::TextDisabled("No executable selected.");
        else
            ImGui::TextColored(COL_RED, "%s", a.load_error.c_str());
    } else {
        if (r.build)
            ImGui::TextColored(COL_GREEN, "%s", r.build->name);
        else
            ImGui::TextColored(COL_YELLOW, "Unknown build (timestamp 0x%08X, %zu bytes)", (unsigned)r.pe.timestamp,
                               r.file_size);
        if (ImGui::TreeNode("Details")) {
            if (ImGui::BeginTable("status", 2, ImGuiTableFlags_SizingFixedFit)) {
                row("Steam DRM stub", r.steamstub ? "yes (.bind section)" : "no");
                row("Memory", r.laa ? "up to 4 GB (large address aware)" : "2 GB (not patched)",
                    r.laa ? COL_GREEN : COL_YELLOW);
                if (r.win32_version_bad) {
                    snprintf(buf, sizeof(buf), "Win32VersionValue = 0x%08X, damaged by the old mempatch.c",
                             (unsigned)r.pe.win32_version_value);
                    row("Header", buf, COL_RED);
                }
                row("Checksum", !r.checksum_set ? "not used" : r.checksum_valid ? "valid" : "INVALID",
                    r.checksum_set && !r.checksum_valid ? COL_RED : ImVec4(0, 0, 0, 0));
                row("Resolution (em4.cfg)", a.cfg_res);
                row("Backup", r.backup_exists ? r.backup_path : "none");
                ImGui::EndTable();
            }
            ImGui::TreePop();
        }
    }

    // ------------------------------------------- what Apply would change
    int sw = 0, sh = 0;
    em4p_screen_size(&sw, &sh);
    bool laa_todo = a.loaded && a.want_laa && (!r.laa || r.win32_version_bad) && (r.build || a.force);
    bool have_bl = a.dll.installed && a.dll.borderless;
    bool have_qe = a.dll.installed && a.dll.qe_rotate;
    bool have_inertia = a.dll.installed && a.dll.camera_inertia;
    bool have_speed = a.dll.installed && a.dll.camera_speed;
    bool inertia_changed = a.want_inertia && a.cam_inertia != a.dll.camera_inertia_ms;
    bool speed_changed =
        a.want_speed && (a.cam_near != a.dll.camera_speed_near || a.cam_far != a.dll.camera_speed_far);
    int pitch_min = a.want_angle ? a.want_pitch_min : EM4P_PITCH_MIN_GAME; // unticked = the game's own
    int pitch_max = a.want_angle ? a.want_pitch_max : EM4P_PITCH_MAX_GAME;
    bool want_fix = pitch_min < EM4P_PITCH_MIN_GAME; // flatter than the game: the DLL keeps the pivot close
    bool have_fix = a.dll.installed && a.dll.angle_fix;
    bool have_lights = a.dll.installed && a.dll.dynamic_lights;
    bool have_sun = a.dll.installed && a.dll.dynamic_sun;
    bool have_fps = a.dll.installed && a.dll.fps_fixes;
    bool gain_changed = a.want_lights && a.lights_gain != a.dll.lights_gain;
    bool sun_changed = a.want_sun && a.sun_strength != a.dll.sun_strength;
    bool have_angle = a.pitch_min != EM4P_PITCH_MIN_GAME || a.pitch_max != EM4P_PITCH_MAX_GAME;
    bool pitch_todo = a.loaded && a.cfg_w && (pitch_min != a.pitch_min || pitch_max != a.pitch_max);
    bool dll_ok = a.loaded && !a.dll.foreign;
    bool bl_todo = dll_ok && (a.want_borderless != have_bl || a.want_qe != have_qe ||
                              a.want_inertia != have_inertia || a.want_speed != have_speed || inertia_changed ||
                              speed_changed || want_fix != have_fix || a.want_lights != have_lights ||
                              a.want_sun != have_sun || a.want_fps != have_fps || gain_changed || sun_changed);
    bool wasd_todo = a.loaded && a.wasd >= 0 && a.want_wasd != (a.wasd == 1);
    bool res_todo = a.loaded && a.cfg_w && (a.sel_w != a.cfg_w || a.sel_h != a.cfg_h);
    bool mv_todo = a.loaded && a.movies != MOVIES_NONE && a.want_skip_movies != (a.movies == MOVIES_SKIPPED);

    // ------------------------------------------------------------------ tabs
    // The footer (Apply, last message) stays at the bottom; the tabs scroll.
    float footer_h = ImGui::GetFrameHeightWithSpacing() * 2 + st.ItemSpacing.y * 2;
    ImGui::BeginDisabled(!a.loaded);
    if (ImGui::BeginTabBar("tabs")) {
        const char *no_dll = a.dll.foreign ? "another dinput8.dll" : nullptr;

        if (ImGui::BeginTabItem("Game")) {
            ImGui::BeginChild("game", ImVec2(0, -footer_h));
            ImGui::Spacing();
            feature("Large address aware (up to 4 GB)", &a.want_laa, a.loaded, r.laa && !r.win32_version_bad,
                    laa_todo,
                    "Lets the game use up to 4 GB of memory on 64-bit Windows instead of 2 GB, so big maps and "
                    "mods crash less. Changes Em4.exe; the original is kept as a backup.",
                    false, true);
            feature("Borderless window", &a.want_borderless, a.loaded, have_bl,
                    dll_ok && a.want_borderless != have_bl,
                    "Runs the game in a window without borders that covers the screen, so Alt+Tab is instant "
                    "and the game keeps running behind other windows. Adds dinput8.dll next to the game.",
                    false, !a.dll.foreign, no_dll);
            feature("Skip startup movies", &a.want_skip_movies, a.loaded, a.movies == MOVIES_SKIPPED, mv_todo,
                    "Skips the intro and logo movies when the game starts. The menu background and mission "
                    "videos still play.",
                    false, a.movies != MOVIES_NONE, "no movies found");

            // Resolution: native first, then the usual sizes this monitor supports.
            ImGui::Spacing();
            ImGui::BeginDisabled(a.cfg_w == 0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Resolution");
            ImGui::SameLine();
            static const int COMMON[][2] = {{3840, 2160}, {2560, 1440}, {1920, 1200}, {1920, 1080}, {1680, 1050},
                                            {1600, 900},  {1440, 900},  {1366, 768},  {1280, 1024}, {1280, 800},
                                            {1280, 720},  {1024, 768},  {800, 600}};
            std::vector<std::pair<int, int>> modes;
            modes.push_back({sw, sh});
            for (auto &m : COMMON)
                if ((m[0] != sw || m[1] != sh) && em4p_mode_supported(m[0], m[1]))
                    modes.push_back({m[0], m[1]});
            bool listed = false;
            for (auto &m : modes)
                listed = listed || (m.first == a.cfg_w && m.second == a.cfg_h);
            if (a.cfg_w && !listed)
                modes.push_back({a.cfg_w, a.cfg_h}); // whatever em4.cfg has now
            auto label = [&](int w, int h) {
                char b[48];
                snprintf(b, sizeof(b), "%dx%d%s", w, h, (w == sw && h == sh) ? " (native)" : "");
                return std::string(b);
            };
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            if (ImGui::BeginCombo("##res", a.cfg_w ? label(a.sel_w, a.sel_h).c_str() : "-")) {
                for (auto &m : modes) {
                    bool sel = m.first == a.sel_w && m.second == a.sel_h;
                    if (ImGui::Selectable(label(m.first, m.second).c_str(), sel)) {
                        a.sel_w = m.first;
                        a.sel_h = m.second;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            help("Written to em4.cfg. Changing the resolution or display options in the game's own menu, or "
                 "editing em4.cfg by hand, might undo this: open EM4P and press Apply again.");
            if (a.loaded) {
                if (a.cfg_w == 0)
                    right_text(COL_DIM, "start the game once");
                else if (res_todo)
                    right_text(COL_YELLOW, "pending");
                else
                    right_text(COL_GREEN, a.cfg_res);
            }
            if (a.want_borderless && a.cfg_w && (a.sel_w != sw || a.sel_h != sh))
                ImGui::TextColored(COL_YELLOW, "Borderless works best at the native resolution: other sizes "
                                               "switch the display mode.");


            if (a.loaded && !r.build) {
                ImGui::Spacing();
                ImGui::Checkbox("Patch anyway: I am sure this is the game executable", &a.force);
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Camera")) {
            ImGui::BeginChild("camera", ImVec2(0, -footer_h));
            ImGui::Spacing();
            float w = ImGui::GetFontSize() * 14;
            feature("WASD moves the camera", &a.want_wasd, a.loaded, a.wasd == 1, wasd_todo,
                    "Adds W/A/S/D to keys.xml as camera keys. The arrow keys still work.", false, a.wasd >= 0,
                    "keys.xml not found");
            feature("Q/E rotate the camera", &a.want_qe, a.loaded, have_qe, dll_ok && a.want_qe != have_qe,
                    "Hold Q or E to turn the camera left or right, like Alt + mouse. Uses dinput8.dll.", true,
                    !a.dll.foreign, no_dll);

            ImGui::SeparatorText("Movement");
            feature("Inertia: starts and stops smoothly", &a.want_inertia, a.loaded, have_inertia,
                    dll_ok && (a.want_inertia != have_inertia || inertia_changed),
                    "The camera speeds up and slows down smoothly instead of stopping at once, with the mouse "
                    "at the edge of the screen and with the keys. Uses dinput8.dll.",
                    true, !a.dll.foreign, no_dll);
            if (a.want_inertia) {
                ImGui::Indent();
                ImGui::SetNextItemWidth(w);
                ImGui::SliderInt("##inertia", &a.cam_inertia, 0, 400, "%d ms");
                ImGui::SameLine();
                ImGui::TextDisabled("default 200, game 100, 0 = none");
                ImGui::SameLine();
                if (ImGui::SmallButton("Default##inertia"))
                    a.cam_inertia = EM4P_CAM_INERTIA_MS;
                ImGui::Unindent();
            }
            feature("Speed by zoom: slower close up, faster far away", &a.want_speed, a.loaded, have_speed,
                    dll_ok && (a.want_speed != have_speed || speed_changed),
                    "The camera moves slower when zoomed in and faster when zoomed out, with the mouse at the "
                    "edge of the screen and with the keys. Uses dinput8.dll.",
                    true, !a.dll.foreign, no_dll);
            if (a.want_speed) {
                ImGui::Indent();
                ImGui::SetNextItemWidth(w);
                ImGui::SliderInt("##near", &a.cam_near, 20, 100, "%d%%");
                ImGui::SameLine();
                ImGui::TextDisabled("zoomed in (default 30, game 100)");
                ImGui::SetNextItemWidth(w);
                ImGui::SliderInt("##far", &a.cam_far, 100, 300, "%d%%");
                ImGui::SameLine();
                ImGui::TextDisabled("zoomed out (default 150, game 100)");
                if (ImGui::SmallButton("Defaults##speed")) {
                    a.cam_near = EM4P_CAM_SPEED_NEAR;
                    a.cam_far = EM4P_CAM_SPEED_FAR;
                }
                ImGui::Unindent();
            }

            ImGui::SeparatorText("Angle");
            feature("Angle unlocker: tilt beyond the game's limits", &a.want_angle, a.loaded, have_angle,
                    pitch_todo || (dll_ok && want_fix != have_fix),
                    "Changes how far the camera can tilt, in degrees above the horizon (the game allows 47 to "
                    "74). Written to em4.cfg; below 47 it also uses dinput8.dll.",
                    true, a.cfg_w != 0, "start the game once");
            if (a.want_angle) {
                ImGui::Indent();
                ImGui::TextDisabled("Lower than 30 deg is");
                ImGui::SameLine(0, 4);
                ImGui::TextColored(COL_RED, "unstable.");
                ImGui::SameLine(0, 4);
                ImGui::TextDisabled("Includes a patch so the camera stays playable");
                ImGui::TextDisabled("around the edges of the map, which is also");
                ImGui::SameLine(0, 4);
                ImGui::TextColored(COL_RED, "unstable:");
                ImGui::SameLine(0, 4);
                ImGui::TextDisabled("it does not crash the game,");
                ImGui::TextDisabled("but the camera does not feel good.");
                ImGui::SetNextItemWidth(w);
                ImGui::SliderInt("##flat", &a.want_pitch_min, 5, EM4P_PITCH_MIN_GAME, "%d deg");
                ImGui::SameLine();
                ImGui::TextDisabled("flattest (game 47)");
                if (a.want_pitch_min < 30) {
                    ImGui::SameLine();
                    ImGui::TextColored(COL_RED, "unstable");
                }
                ImGui::SetNextItemWidth(w);
                ImGui::SliderInt("##top", &a.want_pitch_max, EM4P_PITCH_MAX_GAME, 90, "%d deg");
                ImGui::SameLine();
                ImGui::TextDisabled("most top-down (game 74)");
                ImGui::Unindent();
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Lights")) {
            ImGui::BeginChild("lights", ImVec2(0, -footer_h));
            ImGui::Spacing();
            float w = ImGui::GetFontSize() * 14;
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(COL_DIM, "Minimal patches: they only change how the game draws the scene. Maps, "
                                        "mods and saves are not touched, and they cost very little FPS.");
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            feature("Dynamic lights: sirens, headlights and lamps light the street", &a.want_lights, a.loaded,
                    have_lights, dll_ok && (a.want_lights != have_lights || gain_changed),
                    "The game's lights really light what is around them, also when the light itself is off "
                    "screen, by day and by night. Uses dinput8.dll.",
                    false, !a.dll.foreign, no_dll);
            if (a.want_lights) {
                ImGui::Indent();
                ImGui::SetNextItemWidth(w);
                ImGui::SliderInt("##gain", &a.lights_gain, 50, 200, "%d%%");
                ImGui::SameLine();
                ImGui::TextDisabled("intensity (default 105)");
                ImGui::SameLine();
                if (ImGui::SmallButton("Default##gain"))
                    a.lights_gain = EM4P_LIGHTS_GAIN;
                ImGui::Unindent();
            }
            feature("Dynamic sun and moon: follow the game's clock", &a.want_sun, a.loaded, have_sun,
                    dll_ok && (a.want_sun != have_sun || sun_changed),
                    "The sun rises in the morning, is highest at noon and sets in the evening, warm near the "
                    "horizon and white at midday; at night a dim moon. Surfaces get more or less light by where "
                    "they face. Uses dinput8.dll.",
                    false, !a.dll.foreign, no_dll);
            if (a.want_sun) {
                ImGui::Indent();
                ImGui::SetNextItemWidth(w);
                ImGui::SliderInt("##sun", &a.sun_strength, 10, 100, "%d%%");
                ImGui::SameLine();
                ImGui::TextDisabled("strength (default 60)");
                ImGui::SameLine();
                if (ImGui::SmallButton("Default##sun"))
                    a.sun_strength = EM4P_SUN_STRENGTH;
                ImGui::Unindent();
            }
            feature("FPS fixes: no waiting for the graphics card", &a.want_fps, a.loaded, have_fps,
                    dll_ok && a.want_fps != have_fps,
                    "The game reads back small parts of the picture to see whether the sun and the light "
                    "coronas are hidden, and each read makes it wait for the graphics card. Here the reads are "
                    "made without waiting. This is a test: the difference in FPS is small. Uses dinput8.dll.",
                    false, !a.dll.foreign, no_dll);
            ImGui::Indent();
            ImGui::TextColored(COL_YELLOW, "Test: little difference in FPS.");
            ImGui::Unindent();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }

        snprintf(buf, sizeof(buf), "Log (%d)###log", (int)a.log.size());
        if (ImGui::BeginTabItem(buf)) {
            if (ImGui::BeginChild("log", ImVec2(0, -footer_h), ImGuiChildFlags_Borders)) {
                for (const LogLine &l : a.log) {
                    ImGui::PushStyleColor(ImGuiCol_Text, l.error ? COL_RED : ImGui::GetStyleColorVec4(ImGuiCol_Text));
                    ImGui::TextWrapped("%s", l.text.c_str());
                    ImGui::PopStyleColor();
                }
                if (a.scroll_log) {
                    ImGui::SetScrollHereY(1.0f);
                    a.scroll_log = false;
                }
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndDisabled();

    // ---------------------------------------------------------------- footer
    ImGui::Separator();
    int todo = laa_todo + bl_todo + wasd_todo + res_todo + mv_todo + pitch_todo;
    ImGui::BeginDisabled(todo == 0);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.45f, 0.75f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.53f, 0.86f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.16f, 0.38f, 0.66f, 1));
    if (todo)
        snprintf(buf, sizeof(buf), "Apply (%d)###apply", todo);
    else
        snprintf(buf, sizeof(buf), "Apply###apply");
    bool apply = ImGui::Button(buf, ImVec2(ImGui::GetFontSize() * 7, 0));
    ImGui::PopStyleColor(3);
    ImGui::EndDisabled();
    if (apply) {
        char msg[2048];
        em4p_result res;
        if (laa_todo) {
            res = em4p_patch(a.path, a.force ? EM4P_FLAG_FORCE : 0, msg, sizeof(msg));
            a.add_log(msg, res != EM4P_OK && res != EM4P_NOTHING_TO_DO);
        }
        if (wasd_todo) {
            res = em4p_wasd_apply(a.path, a.want_wasd, msg, sizeof(msg));
            a.add_log(msg, res != EM4P_OK && res != EM4P_NOTHING_TO_DO);
        }
        if (bl_todo) {
            const uint8_t *dll;
            size_t n;
            if (em4p_embedded_dll(&dll, &n)) {
                dll_features want = a.dll;
                want.borderless = a.want_borderless;
                want.qe_rotate = a.want_qe;
                want.camera_inertia = a.want_inertia;
                want.camera_speed = a.want_speed;
                want.angle_fix = want_fix;
                want.camera_inertia_ms = a.cam_inertia;
                want.camera_speed_near = a.cam_near;
                want.camera_speed_far = a.cam_far;
                want.dynamic_lights = a.want_lights;
                want.lights_gain = a.lights_gain;
                want.dynamic_sun = a.want_sun;
                want.sun_strength = a.sun_strength;
                want.fps_fixes = a.want_fps;
                res = em4p_dll_apply(a.path, dll, n, &want, msg, sizeof(msg));
            } else {
                res = EM4P_ERR_IO;
                snprintf(msg, sizeof(msg), "The DLL is missing from this build of em4p.");
            }
            a.add_log(msg, res != EM4P_OK && res != EM4P_NOTHING_TO_DO);
        }
        if (mv_todo) {
            res = a.want_skip_movies ? em4p_movies_skip(a.path, msg, sizeof(msg))
                                     : em4p_movies_restore(a.path, msg, sizeof(msg));
            a.add_log(msg, res != EM4P_OK && res != EM4P_NOTHING_TO_DO);
        }
        if (pitch_todo) {
            res = em4p_set_pitch_limits(a.path, pitch_min, pitch_max, msg, sizeof(msg));
            a.add_log(msg, res != EM4P_OK);
        }
        if (res_todo) {
            res = em4p_set_resolution(a.path, a.sel_w, a.sel_h, msg, sizeof(msg));
            a.add_log(msg, res != EM4P_OK);
        }
        a.reload();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!(a.loaded && r.backup_exists));
    if (ImGui::Button("Restore original")) {
        char msg[2048];
        em4p_result res = em4p_restore(a.path, msg, sizeof(msg));
        a.add_log(msg, res != EM4P_OK && res != EM4P_NOTHING_TO_DO);
        a.reload();
    }
    ImGui::EndDisabled();
    help("Puts back the original Em4.exe from the backup made by the memory patch. The other patches are "
         "turned off with their checkboxes. Without a backup, Steam's \"Verify integrity of game files\" "
         "restores the original.");
    if (todo)
        right_text(COL_YELLOW, "changes not applied yet");

    // Last message, full log in its tab.
    if (a.log.empty())
        ImGui::TextDisabled("Choose the patches, then press Apply. The game must be closed.");
    else
        ImGui::TextColored(a.log.back().error ? COL_RED : COL_DIM, "%s", a.log.back().text.c_str());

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
                              CW_USEDEFAULT, CW_USEDEFAULT, (int)(780 * scale), (int)(740 * scale), nullptr, nullptr,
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
    style.FrameRounding = 5.0f;
    style.GrabRounding = 5.0f;
    style.ChildRounding = 5.0f;
    style.PopupRounding = 5.0f;
    style.TabRounding = 5.0f;
    style.WindowPadding = ImVec2(14, 12);
    style.FramePadding = ImVec2(8, 5);
    style.ItemSpacing = ImVec2(8, 7);
    style.Colors[ImGuiCol_CheckMark] = ImVec4(0.40f, 0.70f, 1.00f, 1);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.30f, 0.58f, 0.92f, 1);
    style.Colors[ImGuiCol_SliderGrabActive] = ImVec4(0.40f, 0.70f, 1.00f, 1);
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
