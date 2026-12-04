/*
 * Patches outside the executable:
 *   - our dinput8.dll next to the game, with its options in em4p.ini:
 *     borderless window and Q/E camera rotation;
 *   - resolution: r_xres / r_yres in em4.cfg;
 *   - WASD camera: extra bindings in Data\Specs\keys.xml.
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

typedef struct {
    int installed;  /* our dinput8.dll is there */
    int foreign;    /* another dinput8.dll is there */
    /* em4p.ini options (only meaningful if installed) */
    int borderless;
    int qe_rotate;         /* experimental */
    int camera_inertia;    /* experimental: smoother camera start and stop */
    int camera_inertia_ms; /* half-life of the camera's speed; default 200, game 100 */
    int camera_speed;      /* experimental: camera speed by zoom, the two values below */
    int angle_fix;         /* keep the tilt pivot close (needed below the game's lowest angle) */
    int camera_speed_near; /* % speed fully zoomed in; default 30, game 100 */
    int camera_speed_far;  /* % speed fully zoomed out; default 150, game 100 */
    int dynamic_lights;    /* sirens, headlights and lamps light their surroundings */
    int lights_gain;       /* % intensity of those lights; default 105 */
    int dynamic_sun;       /* sun and moon follow the game's clock */
    int sun_strength;      /* % strength of their relief; default 60 */
    int fps_fixes;         /* depth reads without waiting, no glFinish */
} dll_features;

/* Camera tuning defaults (tuned by the user on EM4 Deluxe Steam). */
#define EM4P_CAM_INERTIA_MS 200
#define EM4P_CAM_SPEED_NEAR 30
#define EM4P_CAM_SPEED_FAR 150

/* Lights defaults (tuned by the user on EM4 Deluxe Steam). */
#define EM4P_LIGHTS_GAIN 105
#define EM4P_SUN_STRENGTH 60

void em4p_dll_features(const char *exe_path, dll_features *f);

/*
 * Make the game folder match: with any feature on, write em4p.ini and our
 * dinput8.dll (embedded in em4p); with none, remove both.
 */
em4p_result em4p_dll_apply(const char *exe_path, const uint8_t *dll, size_t dll_size, const dll_features *want,
                           char *msg, size_t msglen);

/* Angle unlocker: e4_mincampitch / e4_maxcampitch in em4.cfg, degrees above the horizon. */
#define EM4P_PITCH_MIN_GAME 47
#define EM4P_PITCH_MAX_GAME 74
em4p_result em4p_set_pitch_limits(const char *exe_path, int min_deg, int max_deg, char *msg, size_t msglen);
void em4p_get_pitch_limits(const char *exe_path, int *min_deg, int *max_deg);

/* Write r_xres / r_yres. The first change keeps the original as em4.cfg.bak. */
em4p_result em4p_set_resolution(const char *exe_path, int width, int height, char *msg, size_t msglen);

/* Read one variable from em4.cfg into `out` (ASCII). 1 if found. */
int em4p_cfg_get(const char *exe_path, const char *name, char *out, size_t outlen);

/* WASD camera in keys.xml: 1 on, 0 off, -1 keys.xml not found. */
int em4p_wasd_state(const char *exe_path);
em4p_result em4p_wasd_apply(const char *exe_path, int on, char *msg, size_t msglen);

#endif
