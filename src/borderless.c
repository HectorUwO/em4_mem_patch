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

/* --------------------------------------------------------- install/remove */

em4p_result em4p_borderless_install(const char *exe_path, const uint8_t *dll, size_t dll_size, int width,
                                    int height, char *msg, size_t msglen)
{
    char dpath[EM4P_PATH_MAX];
    if (!sibling(exe_path, "dinput8.dll", dpath, sizeof(dpath))) {
        say(msg, msglen, "Path too long.");
        return EM4P_ERR_IO;
    }
    if (em4p_borderless_state(exe_path) == BL_FOREIGN) {
        say(msg, msglen,
            "%s already exists and is not EM4P's (maybe a mod loader). Not replacing it.", dpath);
        return EM4P_ERR_IO;
    }

    char w[16], h[16];
    snprintf(w, sizeof(w), "%d", width);
    snprintf(h, sizeof(h), "%d", height);
    const char *pairs[] = {"r_fullscreen", "0", "r_xres", w, "r_yres", h};
    em4p_result r = cfg_update(exe_path, pairs, 3, msg, msglen);
    if (r != EM4P_OK)
        return r;

    fio_status st = fio_write_atomic(dpath, dll, dll_size);
    if (st != FIO_OK) {
        say(msg, msglen, "Cannot write %s: %s.", dpath, fio_status_str(st));
        return EM4P_ERR_IO;
    }
    say(msg, msglen, "Borderless window installed (%s); em4.cfg set to windowed %dx%d.", dpath, width, height);
    return EM4P_OK;
}

em4p_result em4p_borderless_remove(const char *exe_path, char *msg, size_t msglen)
{
    char dpath[EM4P_PATH_MAX];
    if (!sibling(exe_path, "dinput8.dll", dpath, sizeof(dpath))) {
        say(msg, msglen, "Path too long.");
        return EM4P_ERR_IO;
    }
    bl_state s = em4p_borderless_state(exe_path);
    if (s == BL_FOREIGN) {
        say(msg, msglen, "%s is not EM4P's; leaving it alone.", dpath);
        return EM4P_ERR_IO;
    }
    if (s == BL_NOT_INSTALLED) {
        say(msg, msglen, "Borderless window is not installed.");
        return EM4P_NOTHING_TO_DO;
    }
    if (fio_remove(dpath) != FIO_OK) {
        say(msg, msglen, "Cannot delete %s (is the game running?).", dpath);
        return EM4P_ERR_IO;
    }
    const char *pairs[] = {"r_fullscreen", "1"};
    em4p_result r = cfg_update(exe_path, pairs, 1, msg, msglen);
    if (r != EM4P_OK)
        return r;
    say(msg, msglen, "Borderless window removed; em4.cfg back to fullscreen.");
    return EM4P_OK;
}
