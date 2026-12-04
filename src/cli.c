/* em4p: command line front end. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "borderless.h"
#include "movies.h"
#include "patcher.h"
#include "win.h"

static void usage(FILE *f)
{
    fprintf(f,
            "EM4 Memory Patcher %s\n"
            "\n"
            "usage: em4p [check|patch|restore|builds] [--force] <em4.exe>...\n"
            "       em4p borderless on|off <em4.exe>\n"
            "       em4p resolution native|<W>x<H> <em4.exe>\n"
            "       em4p movies skip|restore <em4.exe>\n"
            "       em4p camera on|off <em4.exe>\n"
            "       em4p qe on|off <em4.exe>\n"
            "       em4p camtune <inertia_ms> <near%%> <far%%> <em4.exe>   |   em4p camtune off <em4.exe>\n"
            "       em4p angle <min_deg> <max_deg> <em4.exe>\n"
            "       em4p lights on|off|<gain%%> <em4.exe>\n"
            "       em4p sun on|off|<strength%%> <em4.exe>\n"
            "       em4p fpsfix on|off <em4.exe>\n"
            "\n"
            "  check           show build, patch state and backup (default)\n"
            "  patch           rename the original to <exe>%s, write the patched exe\n"
            "  restore         rename <exe>%s back\n"
            "  builds          list the executables EM4P recognises\n"
            "  borderless on   borderless window with stable Alt+Tab (adds dinput8.dll\n"
            "                  next to the game); best at the native resolution\n"
            "  borderless off  turns it off (dinput8.dll goes if nothing else needs it)\n"
            "  resolution      sets r_xres/r_yres in em4.cfg (native = this monitor)\n"
            "  movies skip     skips the startup intro/logo movies (renamed to .bak);\n"
            "                  menu background and mission videos still play\n"
            "  camera on       W/A/S/D move the camera (keys.xml; arrows still work)\n"
            "  qe on           [experimental] Q/E rotate the camera (dinput8.dll)\n"
            "  inertia on      [experimental] camera starts and stops smoothly\n"
            "  zoomspeed on    [experimental] camera slower zoomed in, faster zoomed out\n"
            "  camtune on      both of the above (mouse at the edge and keyboard)\n"
            "  camtune <ms> <near%%> <far%%>  same with your values (default 200 30 150,\n"
            "                  game 100 100 100; 0 ms = no inertia)\n"
            "  angle           [experimental] angle unlocker: camera tilt limits in\n"
            "                  degrees above the horizon (game 47 74; e.g. angle 30 89;\n"
            "                  below 47 is unstable)\n"
            "  lights          dynamic lights: sirens, headlights and lamps light the\n"
            "                  street (dinput8.dll; intensity default 105%%)\n"
            "  sun             dynamic sun and moon that follow the game's clock\n"
            "                  (dinput8.dll; strength default 60%%)\n"
            "  fpsfix          [test] the game no longer waits for the graphics card when\n"
            "                  it reads back the picture (dinput8.dll); little difference\n"
            "                  in FPS\n"
            "  lights, sun and fpsfix are minimal: they only change how the game draws\n"
            "  --force         also patch an executable that is not a known build\n",
            EM4P_VERSION, EM4P_BACKUP_SUFFIX, EM4P_BACKUP_SUFFIX);
}

static int report(em4p_result r, const char *msg)
{
    int ok = r == EM4P_OK || r == EM4P_NOTHING_TO_DO;
    fprintf(ok ? stdout : stderr, "%s%s\n", ok ? "" : "error: ", msg);
    return ok ? 0 : 1;
}

#ifdef _WIN32
/* borderless / qe: both live in our dinput8.dll; change one, keep the other. */
static int dll_command(const char *what, int on, const char *exe)
{
    const uint8_t *dll;
    size_t n;
    if (!em4p_embedded_dll(&dll, &n)) {
        fprintf(stderr, "error: embedded DLL missing from this build\n");
        return 1;
    }
    dll_features f;
    em4p_dll_features(exe, &f);
    if (!strcmp(what, "borderless"))
        f.borderless = on;
    else if (!strcmp(what, "qe"))
        f.qe_rotate = on;
    else if (!strcmp(what, "inertia"))
        f.camera_inertia = on;
    else if (!strcmp(what, "zoomspeed"))
        f.camera_speed = on;
    else if (!strcmp(what, "lights")) {
        f.dynamic_lights = on > 0;
        if (on > 1)
            f.lights_gain = on;
    } else if (!strcmp(what, "sun")) {
        f.dynamic_sun = on > 0;
        if (on > 1)
            f.sun_strength = on;
    } else if (!strcmp(what, "fpsfix"))
        f.fps_fixes = on;
    else
        f.camera_inertia = f.camera_speed = on;
    char msg[2048];
    return report(em4p_dll_apply(exe, dll, n, &f, msg, sizeof(msg)), msg);
}

/* camtune <inertia_ms> <near%> <far%> <exe> */
static int camtune_command(int inertia, int near_pct, int far_pct, const char *exe)
{
    const uint8_t *dll;
    size_t n;
    if (!em4p_embedded_dll(&dll, &n)) {
        fprintf(stderr, "error: embedded DLL missing from this build\n");
        return 1;
    }
    dll_features f;
    em4p_dll_features(exe, &f);
    f.camera_inertia = f.camera_speed = 1;
    f.camera_inertia_ms = inertia;
    f.camera_speed_near = near_pct;
    f.camera_speed_far = far_pct;
    char msg[2048];
    return report(em4p_dll_apply(exe, dll, n, &f, msg, sizeof(msg)), msg);
}
#endif

static int run(int argc, char **argv)
{
    const char *cmd = "check";
    int flags = 0, i = 1, failed = 0, done = 0;

    if (argc > 1 && (!strcmp(argv[1], "check") || !strcmp(argv[1], "patch") || !strcmp(argv[1], "restore") ||
                     !strcmp(argv[1], "builds")))
        cmd = argv[i++];

#ifdef _WIN32
    if (argc == 6 && !strcmp(argv[1], "camtune"))
        return camtune_command(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), argv[5]);

    if (argc == 5 && !strcmp(argv[1], "angle")) {
        char msg[2048];
        int mn = atoi(argv[2]), mx = atoi(argv[3]);
        int bad = report(em4p_set_pitch_limits(argv[4], mn, mx, msg, sizeof(msg)), msg);
        const uint8_t *dll;
        size_t n;
        dll_features f;
        em4p_dll_features(argv[4], &f);
        int fix = mn < EM4P_PITCH_MIN_GAME; /* flatter than the game: the DLL keeps the pivot close */
        if (bad || f.foreign || f.angle_fix == fix || !em4p_embedded_dll(&dll, &n))
            return bad;
        f.angle_fix = fix;
        return report(em4p_dll_apply(argv[4], dll, n, &f, msg, sizeof(msg)), msg);
    }

    if (argc == 4) {
        const char *what = argv[1], *arg = argv[2], *exe = argv[3];
        int on = !strcmp(arg, "on"), off = !strcmp(arg, "off");
        char msg[2048];

        if ((!strcmp(what, "borderless") || !strcmp(what, "qe") || !strcmp(what, "camtune") ||
             !strcmp(what, "inertia") || !strcmp(what, "zoomspeed") || !strcmp(what, "fpsfix")) &&
            (on || off))
            return dll_command(what, on, exe);
        if ((!strcmp(what, "lights") || !strcmp(what, "sun")) && (on || off || atoi(arg) > 1))
            return dll_command(what, on ? 1 : off ? 0 : atoi(arg), exe);

        if (!strcmp(what, "camera") && (on || off))
            return report(em4p_wasd_apply(exe, on, msg, sizeof(msg)), msg);

        if (!strcmp(what, "movies") && (!strcmp(arg, "skip") || !strcmp(arg, "restore")))
            return report(!strcmp(arg, "skip") ? em4p_movies_skip(exe, msg, sizeof(msg))
                                               : em4p_movies_restore(exe, msg, sizeof(msg)),
                          msg);

        if (!strcmp(what, "resolution")) {
            int w = 0, h = 0;
            if (!strcmp(arg, "native") ? !em4p_screen_size(&w, &h)
                                       : sscanf(arg, "%dx%d", &w, &h) != 2 || w < 640 || h < 480) {
                usage(stderr);
                return 2;
            }
            if (!em4p_mode_supported(w, h))
                fprintf(stderr,
                        "warning: this monitor does not list %dx%d at 32 bpp; the game may show a black screen\n",
                        w, h);
            return report(em4p_set_resolution(exe, w, h, msg, sizeof(msg)), msg);
        }
    }
#endif

    if (!strcmp(cmd, "builds")) {
        for (size_t b = 0; b < em4_build_count(); b++) {
            const em4_build *e = em4_build_at(b);
            printf("0x%08X  %9zu bytes  %s\n", (unsigned)e->timestamp, e->file_size, e->name);
        }
        return 0;
    }

    for (int j = i; j < argc; j++) {
        if (!strcmp(argv[j], "--force") || !strcmp(argv[j], "-f"))
            flags |= EM4P_FLAG_FORCE;
        else if (argv[j][0] == '-') {
            usage(argv[j][1] == 'h' || !strcmp(argv[j], "--help") ? stdout : stderr);
            return argv[j][1] == 'h' || !strcmp(argv[j], "--help") ? 0 : 2;
        }
    }

    for (; i < argc; i++) {
        if (argv[i][0] == '-')
            continue;
        done++;
        char msg[2048];
        em4p_result r;
        if (!strcmp(cmd, "check")) {
            em4p_report rep;
            r = em4p_inspect(argv[i], &rep, msg, sizeof(msg));
            if (r == EM4P_OK) {
                em4p_format_report(&rep, msg, sizeof(msg));
                printf("%s\n", msg);
                continue;
            }
        } else if (!strcmp(cmd, "patch")) {
            r = em4p_patch(argv[i], flags, msg, sizeof(msg));
        } else {
            r = em4p_restore(argv[i], msg, sizeof(msg));
        }

        if (r == EM4P_OK || r == EM4P_NOTHING_TO_DO) {
            printf("%s\n", msg);
        } else {
            fprintf(stderr, "error: %s\n", msg);
            failed = 1;
        }
    }

    if (!done) {
        usage(stderr);
        return 2;
    }
    return failed;
}

#ifdef _WIN32
#include <windows.h>

/* Receive arguments as UTF-16 and hand them on as UTF-8. */
int wmain(int argc, wchar_t **wargv)
{
    SetConsoleOutputCP(CP_UTF8);
    char **argv = calloc((size_t)argc + 1, sizeof(*argv));
    if (!argv)
        return 1;
    for (int i = 0; i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0, NULL, NULL);
        argv[i] = calloc(n > 0 ? (size_t)n : 1, 1);
        if (!argv[i])
            return 1;
        WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, argv[i], n, NULL, NULL);
    }
    return run(argc, argv);
}
#else
int main(int argc, char **argv) { return run(argc, argv); }
#endif
