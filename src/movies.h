/*
 * Startup movie skip: rename the intro/logo videos in Data\Video to .bak so
 * the game finds nothing to play. Menu background, mission, tutorial and
 * supervisor videos are not touched.
 */
#ifndef EM4P_MOVIES_H
#define EM4P_MOVIES_H

#include <stddef.h>

#include "patcher.h"

typedef enum {
    MOVIES_NONE = 0, /* no startup movies found (nothing to skip) */
    MOVIES_PLAYING,  /* present: the game plays them */
    MOVIES_SKIPPED   /* renamed to .bak by em4p */
} movies_state;

movies_state em4p_movies_state(const char *exe_path);
em4p_result em4p_movies_skip(const char *exe_path, char *msg, size_t msglen);
em4p_result em4p_movies_restore(const char *exe_path, char *msg, size_t msglen);

#endif
