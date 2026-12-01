/*
 * Borderless window patch: install/remove dinput8.dll next to the game and
 * switch em4.cfg to windowed mode at the monitor resolution.
 */
#ifndef EM4P_BORDERLESS_H
#define EM4P_BORDERLESS_H

#include <stddef.h>
#include <stdint.h>

#include "patcher.h"

typedef enum {
    BL_NOT_INSTALLED = 0,
    BL_INSTALLED,       /* our dinput8.dll is in the game folder */
    BL_FOREIGN          /* some other dinput8.dll is there (e.g. a mod loader) */
} bl_state;

bl_state em4p_borderless_state(const char *exe_path);

/* `dll` is the dinput8.dll embedded in em4p; width/height the monitor size. */
em4p_result em4p_borderless_install(const char *exe_path, const uint8_t *dll, size_t dll_size, int width,
                                    int height, char *msg, size_t msglen);
em4p_result em4p_borderless_remove(const char *exe_path, char *msg, size_t msglen);

/* Read one variable from em4.cfg into `out` (UTF-8). 1 if found. */
int em4p_cfg_get(const char *exe_path, const char *name, char *out, size_t outlen);

#endif
