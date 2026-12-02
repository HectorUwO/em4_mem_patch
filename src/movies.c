#include "movies.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* EM4: intro + Sixteen Tons logo. 911: intro + publisher logo. */
static const char *const MOVIES[] = {"intro.mpg", "16t.mpg", "publisher.mpg"};
#define MOVIE_COUNT (sizeof(MOVIES) / sizeof(MOVIES[0]))

static void say(char *msg, size_t len, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, len, fmt, ap);
    va_end(ap);
}

/* "<dir of exe>\Data\Video\<name><suffix>" */
static void movie_path(const char *exe_path, const char *name, const char *suffix, char *out, size_t outlen)
{
    const char *slash = strrchr(exe_path, '\\');
    const char *fwd = strrchr(exe_path, '/');
    if (!slash || (fwd && fwd > slash))
        slash = fwd;
    int dirlen = slash ? (int)(slash - exe_path + 1) : 0;
    snprintf(out, outlen, "%.*sData\\Video\\%s%s", dirlen, exe_path, name, suffix);
}

movies_state em4p_movies_state(const char *exe_path)
{
    int playing = 0, skipped = 0;
    char p[EM4P_PATH_MAX];
    for (size_t i = 0; i < MOVIE_COUNT; i++) {
        movie_path(exe_path, MOVIES[i], "", p, sizeof(p));
        playing += fio_exists(p);
        movie_path(exe_path, MOVIES[i], ".bak", p, sizeof(p));
        skipped += fio_exists(p);
    }
    return playing ? MOVIES_PLAYING : skipped ? MOVIES_SKIPPED : MOVIES_NONE;
}

static em4p_result rename_all(const char *exe_path, int skip, char *msg, size_t msglen)
{
    char from[EM4P_PATH_MAX], to[EM4P_PATH_MAX], done[256] = "";
    int count = 0;
    for (size_t i = 0; i < MOVIE_COUNT; i++) {
        movie_path(exe_path, MOVIES[i], skip ? "" : ".bak", from, sizeof(from));
        movie_path(exe_path, MOVIES[i], skip ? ".bak" : "", to, sizeof(to));
        if (!fio_exists(from) || fio_exists(to))
            continue;
        fio_status st = fio_rename(from, to, 0);
        if (st != FIO_OK) {
            say(msg, msglen, "Cannot rename %s: %s.", from, fio_status_str(st));
            return EM4P_ERR_IO;
        }
        size_t used = strlen(done);
        snprintf(done + used, sizeof(done) - used, "%s%s", count ? ", " : "", MOVIES[i]);
        count++;
    }
    if (!count) {
        say(msg, msglen, skip ? "No startup movies to skip." : "No skipped startup movies to restore.");
        return EM4P_NOTHING_TO_DO;
    }
    say(msg, msglen, skip ? "Startup movies skipped (%s renamed to .bak)." : "Startup movies restored (%s).",
        done);
    return EM4P_OK;
}

em4p_result em4p_movies_skip(const char *exe_path, char *msg, size_t msglen)
{
    return rename_all(exe_path, 1, msg, msglen);
}

em4p_result em4p_movies_restore(const char *exe_path, char *msg, size_t msglen)
{
    return rename_all(exe_path, 0, msg, msglen);
}
