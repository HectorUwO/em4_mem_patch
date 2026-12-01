/* em4p: command line front end. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "borderless.h"
#include "patcher.h"
#include "win.h"

static void usage(FILE *f)
{
    fprintf(f,
            "EM4 Memory Patcher %s\n"
            "\n"
            "usage: em4p [check|patch|restore|builds] [--force] <em4.exe>...\n"
            "       em4p borderless on|off <em4.exe>\n"
            "\n"
            "  check           show build, patch state and backup (default)\n"
            "  patch           rename the original to <exe>%s, write the patched exe\n"
            "  restore         rename <exe>%s back\n"
            "  builds          list the executables EM4P recognises\n"
            "  borderless on   borderless window at monitor resolution (stable Alt+Tab):\n"
            "                  adds dinput8.dll next to the game, em4.cfg -> windowed\n"
            "  borderless off  removes it, em4.cfg -> fullscreen\n"
            "  --force         also patch an executable that is not a known build\n",
            EM4P_VERSION, EM4P_BACKUP_SUFFIX, EM4P_BACKUP_SUFFIX);
}

static int run(int argc, char **argv)
{
    const char *cmd = "check";
    int flags = 0, i = 1, failed = 0, done = 0;

    if (argc > 1 && (!strcmp(argv[1], "check") || !strcmp(argv[1], "patch") || !strcmp(argv[1], "restore") ||
                     !strcmp(argv[1], "builds")))
        cmd = argv[i++];

#ifdef _WIN32
    if (argc == 4 && !strcmp(argv[1], "borderless")) {
        char msg[2048];
        em4p_result r;
        if (!strcmp(argv[2], "on")) {
            const uint8_t *dll;
            size_t n;
            int w, h;
            if (!em4p_embedded_dll(&dll, &n) || !em4p_screen_size(&w, &h)) {
                fprintf(stderr, "error: embedded DLL or screen size unavailable\n");
                return 1;
            }
            r = em4p_borderless_install(argv[3], dll, n, w, h, msg, sizeof(msg));
        } else if (!strcmp(argv[2], "off")) {
            r = em4p_borderless_remove(argv[3], msg, sizeof(msg));
        } else {
            usage(stderr);
            return 2;
        }
        int ok = r == EM4P_OK || r == EM4P_NOTHING_TO_DO;
        fprintf(ok ? stdout : stderr, "%s%s\n", ok ? "" : "error: ", msg);
        return ok ? 0 : 1;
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
