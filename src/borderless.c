#include "borderless.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARKER "EM4P-BORDERLESS-DLL"

static void say(char *msg, size_t len, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, len, fmt, ap);
    va_end(ap);
}

/* "<dir of exe>\<name>" */
static int sibling(const char *exe_path, const char *name, char *out, size_t outlen)
{
    const char *slash = strrchr(exe_path, '\\');
    const char *fwd = strrchr(exe_path, '/');
    if (!slash || (fwd && fwd > slash))
        slash = fwd;
    int dirlen = slash ? (int)(slash - exe_path + 1) : 0;
    int n = snprintf(out, outlen, "%.*s%s", dirlen, exe_path, name);
    return n > 0 && (size_t)n < outlen;
}

static int contains(const uint8_t *hay, size_t n, const char *needle)
{
    size_t k = strlen(needle);
    for (size_t i = 0; i + k <= n; i++)
        if (memcmp(hay + i, needle, k) == 0)
            return 1;
    return 0;
}

bl_state em4p_borderless_state(const char *exe_path)
{
    char dll[EM4P_PATH_MAX];
    if (!sibling(exe_path, "dinput8.dll", dll, sizeof(dll)) || !fio_exists(dll))
        return BL_NOT_INSTALLED;
    uint8_t *d = NULL;
    size_t n = 0;
    bl_state st = BL_FOREIGN;
    if (fio_read(dll, &d, &n) == FIO_OK && contains(d, n, MARKER))
        st = BL_INSTALLED;
    free(d);
    return st;
}

/* ------------------------------------------------------------- em4.cfg I/O
 *
 * em4.cfg is UTF-16LE XML: <var name="r_xres" value="1024" />. We edit the
 * code units directly so nothing else in the file changes.
 */

typedef struct {
    uint16_t *u;
    size_t n; /* code units, BOM included */
} wtext;

static int cfg_load(const char *path, wtext *t)
{
    uint8_t *d = NULL;
    size_t n = 0;
    if (fio_read(path, &d, &n) != FIO_OK)
        return 0;
    if (n < 2 || d[0] != 0xFF || d[1] != 0xFE || (n & 1)) {
        free(d);
        return 0;
    }
    t->n = n / 2;
    t->u = malloc(t->n * sizeof(uint16_t) + 512 * sizeof(uint16_t)); /* room for edits */
    if (!t->u) {
        free(d);
        return 0;
    }
    for (size_t i = 0; i < t->n; i++)
        t->u[i] = (uint16_t)(d[2 * i] | (d[2 * i + 1] << 8));
    free(d);
    return 1;
}

static size_t wfind(const wtext *t, const char *ascii, size_t from)
{
    size_t k = strlen(ascii);
    for (size_t i = from; i + k <= t->n; i++) {
        size_t j = 0;
        while (j < k && t->u[i + j] == (uint8_t)ascii[j])
            j++;
        if (j == k)
            return i;
    }
    return (size_t)-1;
}

/* Position of the value of `name` (first unit after value="), and its length. */
static int cfg_locate(const wtext *t, const char *name, size_t *pos, size_t *len)
{
    char key[96];
    snprintf(key, sizeof(key), "name=\"%s\"", name);
    size_t at = wfind(t, key, 0);
    if (at == (size_t)-1)
        return 0;
    size_t v = wfind(t, "value=\"", at);
    size_t eol = wfind(t, ">", at);
    if (v == (size_t)-1 || (eol != (size_t)-1 && v > eol))
        return 0;
    v += 7;
    size_t e = v;
    while (e < t->n && t->u[e] != '"')
        e++;
    *pos = v;
    *len = e - v;
    return 1;
}

static void cfg_splice(wtext *t, size_t pos, size_t oldlen, const char *ascii)
{
    size_t k = strlen(ascii);
    memmove(t->u + pos + k, t->u + pos + oldlen, (t->n - pos - oldlen) * sizeof(uint16_t));
    for (size_t i = 0; i < k; i++)
        t->u[pos + i] = (uint8_t)ascii[i];
    t->n = t->n - oldlen + k;
}

static void cfg_set(wtext *t, const char *name, const char *value)
{
    size_t pos, len;
    if (cfg_locate(t, name, &pos, &len)) {
        cfg_splice(t, pos, len, value);
        return;
    }
    size_t end = wfind(t, "</config>", 0);
    if (end == (size_t)-1)
        end = t->n;
    char line[160];
    snprintf(line, sizeof(line), "    <var name=\"%s\" value=\"%s\" />\r\n", name, value);
    cfg_splice(t, end, 0, line);
}

static fio_status cfg_save(const char *path, const wtext *t)
{
    uint8_t *d = malloc(t->n * 2);
    if (!d)
        return FIO_ERR_NOMEM;
    for (size_t i = 0; i < t->n; i++) {
        d[2 * i] = (uint8_t)(t->u[i] & 0xFF);
        d[2 * i + 1] = (uint8_t)(t->u[i] >> 8);
    }
    fio_status st = fio_write_atomic(path, d, t->n * 2);
    free(d);
    return st;
}

int em4p_cfg_get(const char *exe_path, const char *name, char *out, size_t outlen)
{
    char cfg[EM4P_PATH_MAX];
    wtext t = {0};
    if (!sibling(exe_path, "em4.cfg", cfg, sizeof(cfg)) || !cfg_load(cfg, &t))
        return 0;
    size_t pos, len;
    int ok = cfg_locate(&t, name, &pos, &len);
    if (ok) {
        size_t i = 0;
        for (; i < len && i + 1 < outlen; i++)
            out[i] = t.u[pos + i] < 0x80 ? (char)t.u[pos + i] : '?';
        out[i] = '\0';
    }
    free(t.u);
    return ok;
}

/* Apply `n` name/value pairs. First time, the original goes to em4.cfg.bak. */
static em4p_result cfg_update(const char *exe_path, const char *const *pairs, int n, char *msg, size_t msglen)
{
    char cfg[EM4P_PATH_MAX], bak[EM4P_PATH_MAX];
    if (!sibling(exe_path, "em4.cfg", cfg, sizeof(cfg)) || !sibling(exe_path, "em4.cfg.bak", bak, sizeof(bak))) {
        say(msg, msglen, "Path too long.");
        return EM4P_ERR_IO;
    }
    wtext t = {0};
    if (!cfg_load(cfg, &t)) {
        say(msg, msglen,
            "Cannot read %s (start the game once so it creates it, then try again).", cfg);
        return EM4P_ERR_IO;
    }
    for (int i = 0; i < n; i++)
        cfg_set(&t, pairs[2 * i], pairs[2 * i + 1]);

    fio_status st;
    if (!fio_exists(bak)) {
        st = fio_rename(cfg, bak, 0);
        if (st != FIO_OK) {
            free(t.u);
            say(msg, msglen, "Cannot rename %s to %s: %s.", cfg, bak, fio_status_str(st));
            return EM4P_ERR_IO;
        }
    }
    st = cfg_save(cfg, &t);
    free(t.u);
    if (st != FIO_OK) {
        say(msg, msglen, "Cannot write %s: %s.", cfg, fio_status_str(st));
        return EM4P_ERR_IO;
    }
    return EM4P_OK;
}

em4p_result em4p_set_resolution(const char *exe_path, int width, int height, char *msg, size_t msglen)
{
    char w[16], h[16];
    snprintf(w, sizeof(w), "%d", width);
    snprintf(h, sizeof(h), "%d", height);
    const char *pairs[] = {"r_xres", w, "r_yres", h};
    em4p_result r = cfg_update(exe_path, pairs, 2, msg, msglen);
    if (r == EM4P_OK)
        say(msg, msglen, "em4.cfg resolution set to %dx%d.", width, height);
    return r;
}

/* ------------------------------------------------- dinput8.dll + em4p.ini */

/* em4p.ini tells our dinput8.dll which features are on. */
static int ini_value(const char *text, const char *key, int dflt)
{
    const char *p = strstr(text, key);
    return p ? atoi(p + strlen(key)) : dflt;
}

static void dll_defaults(dll_features *f)
{
    f->borderless = 1;
    f->camera_inertia_ms = EM4P_CAM_INERTIA_MS;
    f->camera_speed_near = EM4P_CAM_SPEED_NEAR;
    f->camera_speed_far = EM4P_CAM_SPEED_FAR;
    f->lights_gain = EM4P_LIGHTS_GAIN;
    f->sun_strength = EM4P_SUN_STRENGTH;
}

void em4p_dll_features(const char *exe_path, dll_features *f)
{
    memset(f, 0, sizeof(*f));
    dll_defaults(f);
    bl_state st = em4p_borderless_state(exe_path);
    f->installed = st == BL_INSTALLED;
    f->foreign = st == BL_FOREIGN;
    if (!f->installed) {
        f->borderless = 0;
        return;
    }
    char ini[EM4P_PATH_MAX];
    uint8_t *d = NULL;
    size_t n = 0;
    char text[4096] = "";
    if (sibling(exe_path, "em4p.ini", ini, sizeof(ini)) && fio_read(ini, &d, &n) == FIO_OK) {
        memcpy(text, d, n < sizeof(text) - 1 ? n : sizeof(text) - 1);
        free(d);
    }
    f->borderless = ini_value(text, "borderless=", 1);
    f->qe_rotate = ini_value(text, "qe_rotate=", 0);
    int both = ini_value(text, "camera_tuning=", 0); /* older em4p.ini */
    f->camera_inertia = ini_value(text, "camera_inertia=", both);
    f->camera_speed = ini_value(text, "camera_speed=", both);
    f->angle_fix = ini_value(text, "angle_fix=", 0);
    f->camera_inertia_ms = ini_value(text, "camera_inertia_ms=", EM4P_CAM_INERTIA_MS);
    f->camera_speed_near = ini_value(text, "camera_speed_near=", EM4P_CAM_SPEED_NEAR);
    f->camera_speed_far = ini_value(text, "camera_speed_far=", EM4P_CAM_SPEED_FAR);
    f->dynamic_lights = ini_value(text, "dynamic_lights=", 0);
    f->lights_gain = ini_value(text, "dynamic_lights_gain=", EM4P_LIGHTS_GAIN);
    int sun = ini_value(text, "dynamic_sun=", f->dynamic_lights ? EM4P_SUN_STRENGTH : 0); /* as the DLL reads it */
    f->dynamic_sun = sun > 0;
    f->sun_strength = sun > 0 ? sun : EM4P_SUN_STRENGTH;
    f->fps_fixes = ini_value(text, "async_readback=", 0) && ini_value(text, "no_finish=", 0);
}

/* em4p.ini keys written by em4p_dll_apply; other lines (debug=, ...) are kept. */
static const char *const INI_KEYS[] = {"borderless",     "qe_rotate",         "camera_inertia",
                                       "camera_inertia_ms", "camera_speed",   "camera_speed_near",
                                       "camera_speed_far",  "angle_fix",      "camera_tuning",
                                       "dynamic_lights",    "dynamic_lights_gain", "dynamic_sun",
                                       "async_readback",    "no_finish"};

static int ini_ours(const char *line, size_t len)
{
    if (len && line[0] == '[')
        return 1;
    for (size_t i = 0; i < sizeof(INI_KEYS) / sizeof(INI_KEYS[0]); i++) {
        size_t k = strlen(INI_KEYS[i]);
        if (len > k && !strncmp(line, INI_KEYS[i], k) && line[k] == '=')
            return 1;
    }
    return 0;
}

em4p_result em4p_dll_apply(const char *exe_path, const uint8_t *dll, size_t dll_size, const dll_features *want,
                           char *msg, size_t msglen)
{
    char dpath[EM4P_PATH_MAX], ini[EM4P_PATH_MAX];
    if (!sibling(exe_path, "dinput8.dll", dpath, sizeof(dpath)) || !sibling(exe_path, "em4p.ini", ini, sizeof(ini))) {
        say(msg, msglen, "Path too long.");
        return EM4P_ERR_IO;
    }
    bl_state st = em4p_borderless_state(exe_path);
    if (st == BL_FOREIGN) {
        say(msg, msglen, "%s already exists and is not EM4P's (maybe a mod loader). Not touching it.", dpath);
        return EM4P_ERR_IO;
    }

    if (!want->borderless && !want->qe_rotate && !want->camera_inertia && !want->camera_speed && !want->angle_fix &&
        !want->dynamic_lights && !want->dynamic_sun && !want->fps_fixes) { /* nothing left for the DLL */
        if (st == BL_INSTALLED && fio_remove(dpath) != FIO_OK) {
            say(msg, msglen, "Cannot delete %s (is the game running?).", dpath);
            return EM4P_ERR_IO;
        }
        fio_remove(ini);
        say(msg, msglen, "dinput8.dll removed: no DLL feature is on.");
        return EM4P_OK;
    }

    char text[4096];
    int n = snprintf(text, sizeof(text),
                     "[em4p]\r\nborderless=%d\r\nqe_rotate=%d\r\ncamera_inertia=%d\r\ncamera_inertia_ms=%d\r\n"
                     "camera_speed=%d\r\ncamera_speed_near=%d\r\ncamera_speed_far=%d\r\nangle_fix=%d\r\n"
                     "dynamic_lights=%d\r\ndynamic_lights_gain=%d\r\ndynamic_sun=%d\r\nasync_readback=%d\r\n"
                     "no_finish=%d\r\n",
                     want->borderless ? 1 : 0, want->qe_rotate ? 1 : 0, want->camera_inertia ? 1 : 0,
                     want->camera_inertia_ms, want->camera_speed ? 1 : 0, want->camera_speed_near,
                     want->camera_speed_far, want->angle_fix ? 1 : 0, want->dynamic_lights ? 1 : 0,
                     want->lights_gain, want->dynamic_sun ? want->sun_strength : 0, want->fps_fixes ? 1 : 0,
                     want->fps_fixes ? 1 : 0);
    /* keep the lines we do not write (debug=, night_lights=, ...) */
    uint8_t *old = NULL;
    size_t old_n = 0;
    if (fio_read(ini, &old, &old_n) == FIO_OK) {
        const char *p = (const char *)old, *end = p + old_n;
        while (p < end) {
            const char *e = p;
            while (e < end && *e != '\r' && *e != '\n')
                e++;
            size_t len = (size_t)(e - p);
            if (len && !ini_ours(p, len) && n + (int)len + 2 < (int)sizeof(text))
                n += snprintf(text + n, sizeof(text) - (size_t)n, "%.*s\r\n", (int)len, p);
            p = e;
            while (p < end && (*p == '\r' || *p == '\n'))
                p++;
        }
        free(old);
    }
    fio_status fs = fio_write_atomic(ini, (const uint8_t *)text, (size_t)n);
    if (fs == FIO_OK)
        fs = fio_write_atomic(dpath, dll, dll_size);
    if (fs != FIO_OK) {
        say(msg, msglen, "Cannot write next to the game: %s.", fio_status_str(fs));
        return EM4P_ERR_IO;
    }
    say(msg, msglen,
        "dinput8.dll installed (borderless %s, Q/E %s, camera inertia %s, camera speed by zoom %s, dynamic lights "
        "%s, dynamic sun %s, FPS fixes %s).",
        want->borderless ? "on" : "off", want->qe_rotate ? "on" : "off", want->camera_inertia ? "on" : "off",
        want->camera_speed ? "on" : "off", want->dynamic_lights ? "on" : "off", want->dynamic_sun ? "on" : "off",
        want->fps_fixes ? "on" : "off");
    return EM4P_OK;
}

/* -------------------------------------------------------- angle unlocker
 *
 * e4_mincampitch / e4_maxcampitch in em4.cfg: how far the camera can tilt,
 * in degrees above the horizon. Both games ship with 47 (flattest) and 74
 * (most top-down); the game copies them into the camera when a map loads.
 */
em4p_result em4p_set_pitch_limits(const char *exe_path, int min_deg, int max_deg, char *msg, size_t msglen)
{
    char mn[32], mx[32];
    snprintf(mn, sizeof(mn), "%d.", min_deg);
    snprintf(mx, sizeof(mx), "%d.", max_deg);
    const char *pairs[] = {"e4_mincampitch", mn, "e4_maxcampitch", mx};
    em4p_result r = cfg_update(exe_path, pairs, 2, msg, msglen);
    if (r == EM4P_OK)
        say(msg, msglen, "Camera angle limits set: %d to %d degrees (game %d to %d).", min_deg, max_deg,
            EM4P_PITCH_MIN_GAME, EM4P_PITCH_MAX_GAME);
    return r;
}

void em4p_get_pitch_limits(const char *exe_path, int *min_deg, int *max_deg)
{
    char v[32];
    *min_deg = EM4P_PITCH_MIN_GAME;
    *max_deg = EM4P_PITCH_MAX_GAME;
    if (em4p_cfg_get(exe_path, "e4_mincampitch", v, sizeof(v)))
        *min_deg = (int)(atof(v) + 0.5);
    if (em4p_cfg_get(exe_path, "e4_maxcampitch", v, sizeof(v)))
        *max_deg = (int)(atof(v) + 0.5);
}

/* ------------------------------------------------------------ WASD camera
 *
 * Data\Specs\keys.xml (UTF-16LE) binds keys to actions. We add W/A/S/D to the
 * same Up/Left/Down/Right actions as the arrow keys, which keep working.
 */

static const char *const WASD[][2] = {{"W", "Up"}, {"A", "Left"}, {"S", "Down"}, {"D", "Right"}};

static int keys_path(const char *exe_path, const char *suffix, char *out, size_t outlen)
{
    char name[64];
    snprintf(name, sizeof(name), "Data\\Specs\\keys.xml%s", suffix);
    return sibling(exe_path, name, out, outlen);
}

int em4p_wasd_state(const char *exe_path)
{
    char p[EM4P_PATH_MAX];
    wtext t = {0};
    if (!keys_path(exe_path, "", p, sizeof(p)) || !cfg_load(p, &t))
        return -1;
    int on = wfind(&t, "key=\"Keyboard0.W\" action=\"Up\"", 0) != (size_t)-1;
    free(t.u);
    return on;
}

em4p_result em4p_wasd_apply(const char *exe_path, int on, char *msg, size_t msglen)
{
    char p[EM4P_PATH_MAX], bak[EM4P_PATH_MAX];
    if (!keys_path(exe_path, "", p, sizeof(p)) || !keys_path(exe_path, ".bak", bak, sizeof(bak))) {
        say(msg, msglen, "Path too long.");
        return EM4P_ERR_IO;
    }
    int state = em4p_wasd_state(exe_path);
    if (state < 0) {
        say(msg, msglen, "Cannot read %s.", p);
        return EM4P_ERR_IO;
    }
    if (state == on) {
        say(msg, msglen, on ? "WASD camera is already on." : "WASD camera is already off.");
        return EM4P_NOTHING_TO_DO;
    }

    if (!on) { /* put the original back */
        fio_status fs = fio_exists(bak) ? fio_rename(bak, p, 1) : FIO_ERR_NOT_FOUND;
        if (fs != FIO_OK) {
            say(msg, msglen, "Cannot restore %s from %s: %s.", p, bak, fio_status_str(fs));
            return EM4P_ERR_IO;
        }
        say(msg, msglen, "WASD camera removed (keys.xml restored).");
        return EM4P_OK;
    }

    wtext t = {0};
    if (!cfg_load(p, &t)) {
        say(msg, msglen, "Cannot read %s.", p);
        return EM4P_ERR_IO;
    }
    size_t end = wfind(&t, "</keys>", 0);
    if (end == (size_t)-1) {
        free(t.u);
        say(msg, msglen, "%s does not look like a key bindings file.", p);
        return EM4P_ERR_IO;
    }
    for (int i = 3; i >= 0; i--) {
        char line[128];
        snprintf(line, sizeof(line), "      <binding key=\"Keyboard0.%s\" action=\"%s\" />\r\n", WASD[i][0],
                 WASD[i][1]);
        cfg_splice(&t, end, 0, line);
    }

    fio_status fs = FIO_OK;
    if (!fio_exists(bak))
        fs = fio_rename(p, bak, 0);
    if (fs == FIO_OK)
        fs = cfg_save(p, &t);
    free(t.u);
    if (fs != FIO_OK) {
        say(msg, msglen, "Cannot write %s: %s.", p, fio_status_str(fs));
        return EM4P_ERR_IO;
    }
    say(msg, msglen, "WASD camera on (W/A/S/D added to keys.xml; arrows still work).");
    return EM4P_OK;
}

/* ------------------------------------------- graphics (deprecated, removed)
 *
 * Tried on 2026-12-01 with EM4 Deluxe Steam and dropped; kept as notes.
 * All are em4.cfg variables; ranges come from each one's check in the exe.
 *
 *   Hardware cursor: ui_hardwarecursor 1 (game 0). The mouse stopped
 *   working in game.
 *
 *   "High detail": r_tex_anisotropic 16. (1..256, game 1.), e4_detaillevel 2
 *   (0..2), e4_particledetail 2 (0..2), r_obj_detail 4 (0..4),
 *   e4_shadowdist 20000 (game 10000). No visible improvement, and fewer
 *   lights on screen.
 *
 *   "Per-pixel lighting": r_modellight_perpixel 1, r_worldlight_perpixel 1,
 *   r_light_specular 1, r_world_shadows 1 (all 0 in the game). Never tried
 *   in game.
 *
 * Turning one off put back the values from em4.cfg.bak.
 */
