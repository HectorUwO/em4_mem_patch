#include "patcher.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"

static void say(char *msg, size_t len, const char *fmt, ...)
{
    if (!msg || !len)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, len, fmt, ap);
    va_end(ap);
}

const char *em4p_result_str(em4p_result r)
{
    switch (r) {
    case EM4P_OK: return "ok";
    case EM4P_NOTHING_TO_DO: return "nothing to do";
    case EM4P_ERR_IO: return "I/O error";
    case EM4P_ERR_NOT_EXE: return "not an executable";
    case EM4P_ERR_UNSUPPORTED: return "unsupported executable";
    case EM4P_ERR_UNKNOWN_BUILD: return "unknown build";
    case EM4P_ERR_NO_BACKUP: return "no backup";
    }
    return "unknown result";
}

static int backup_path_for(const char *path, char *out, size_t outlen)
{
    int n = snprintf(out, outlen, "%s%s", path, EM4P_BACKUP_SUFFIX);
    return n > 0 && (size_t)n < outlen;
}

/* A loaded executable, validated as a 32-bit x86 PE. */
typedef struct {
    uint8_t *data;
    size_t size;
    pe_info pe;
} exe_image;

static void exe_free(exe_image *x)
{
    free(x->data);
    x->data = NULL;
}

static em4p_result exe_load(const char *path, exe_image *x, char *msg, size_t msglen)
{
    memset(x, 0, sizeof(*x));
    fio_status fs = fio_read(path, &x->data, &x->size);
    if (fs != FIO_OK) {
        say(msg, msglen, "Cannot read %s: %s.", path, fio_status_str(fs));
        return EM4P_ERR_IO;
    }
    pe_status ps = pe_parse(x->data, x->size, &x->pe);
    if (ps != PE_OK) {
        say(msg, msglen, "%s: %s.", path, pe_status_str(ps));
        exe_free(x);
        return EM4P_ERR_NOT_EXE;
    }
    if (x->pe.machine != PE_MACHINE_I386 || x->pe.opt_magic != PE_OPT_MAGIC_PE32) {
        say(msg, msglen,
            "%s is not a 32-bit x86 executable (machine 0x%04X). "
            "EMERGENCY 4 is 32-bit; this is not its executable.",
            path, x->pe.machine);
        exe_free(x);
        return EM4P_ERR_UNSUPPORTED;
    }
    return EM4P_OK;
}

em4p_result em4p_inspect(const char *path, em4p_report *r, char *msg, size_t msglen)
{
    exe_image x;
    em4p_result res = exe_load(path, &x, msg, msglen);
    if (res != EM4P_OK)
        return res;

    memset(r, 0, sizeof(*r));
    snprintf(r->path, sizeof(r->path), "%s", path);
    backup_path_for(path, r->backup_path, sizeof(r->backup_path));
    r->file_size = x.size;
    r->pe = x.pe;
    r->build = em4_identify(&x.pe, x.size);
    r->laa = pe_is_laa(&x.pe);
    r->steamstub = pe_has_section(&x.pe, ".bind");
    r->checksum_set = x.pe.checksum != 0;
    if (r->checksum_set)
        r->checksum_valid = pe_compute_checksum(x.data, x.size, x.pe.checksum_offset) == x.pe.checksum;
    r->win32_version_bad = r->build && x.pe.win32_version_value != r->build->win32_version_value;
    r->backup_exists = fio_exists(r->backup_path);

    exe_free(&x);
    say(msg, msglen, "ok");
    return EM4P_OK;
}

void em4p_format_report(const em4p_report *r, char *out, size_t outlen)
{
    char build[160];
    if (r->build)
        snprintf(build, sizeof(build), "%s", r->build->name);
    else
        snprintf(build, sizeof(build), "UNKNOWN (timestamp 0x%08X, %zu bytes)", (unsigned)r->pe.timestamp,
                 r->file_size);

    const char *checksum = !r->checksum_set ? "not used (0)" : r->checksum_valid ? "valid" : "INVALID";

    char w32[96];
    if (r->win32_version_bad)
        snprintf(w32, sizeof(w32), "0x%08X  <- DAMAGED (old mempatch.c); `patch` repairs it",
                 (unsigned)r->pe.win32_version_value);
    else
        snprintf(w32, sizeof(w32), "0x%08X", (unsigned)r->pe.win32_version_value);

    snprintf(out, outlen,
             "File:                %s\n"
             "Build:               %s\n"
             "Steam DRM stub:      %s\n"
             "Large address aware: %s\n"
             "Win32VersionValue:   %s\n"
             "Header checksum:     %s\n"
             "Backup:              %s (%s)\n",
             r->path, build, r->steamstub ? "yes (.bind section)" : "no",
             r->laa ? "YES (patched: up to 4 GB on 64-bit Windows)" : "no (limited to 2 GB)", w32, checksum,
             r->backup_path, r->backup_exists ? "present" : "none");
}

/*
 * Put the modified image at `path`.
 *
 * With a backup: the original is renamed to <exe>.bak untouched, then the
 * patched bytes are written as a new <exe>. If that write fails the rename is
 * undone. An existing .bak is never overwritten (it is the oldest original),
 * in which case the exe is replaced atomically.
 */
static em4p_result write_out(const char *path, const exe_image *x, char *bak_note, size_t bnlen,
                             char *msg, size_t msglen)
{
    char bpath[EM4P_PATH_MAX];
    bak_note[0] = '\0';
    if (!backup_path_for(path, bpath, sizeof(bpath))) {
        say(msg, msglen, "Path too long: %s", path);
        return EM4P_ERR_IO;
    }

    fio_status fs;
    if (!fio_exists(bpath)) {
        fs = fio_rename(path, bpath, 0);
        if (fs != FIO_OK) {
            say(msg, msglen, "Cannot rename %s to %s: %s. Nothing was changed.", path, bpath, fio_status_str(fs));
            return EM4P_ERR_IO;
        }
        fs = fio_write_atomic(path, x->data, x->size);
        if (fs != FIO_OK) {
            fio_rename(bpath, path, 1);
            say(msg, msglen, "Cannot write %s: %s. The original was put back.", path, fio_status_str(fs));
            return EM4P_ERR_IO;
        }
        snprintf(bak_note, bnlen, " Original kept as %s.", bpath);
        return EM4P_OK;
    }

    fs = fio_write_atomic(path, x->data, x->size);
    if (fs != FIO_OK) {
        say(msg, msglen, "Cannot write %s: %s. Nothing was changed.", path, fio_status_str(fs));
        return EM4P_ERR_IO;
    }
    snprintf(bak_note, bnlen, " Existing backup %s left as it was.", bpath);
    return EM4P_OK;
}

/*
 * Copy the bundled DRM-free executable into a writable image and validate it
 * as a 32-bit x86 PE. Returns an empty image on failure.
 */
static em4p_result load_clean_image(exe_image *x, char *msg, size_t msglen)
{
    memset(x, 0, sizeof(*x));
    const uint8_t *src;
    size_t n;
    if (!em4p_embedded_em4s(&src, &n)) {
        say(msg, msglen, "The bundled DRM-free executable is missing from this build of em4p.");
        return EM4P_ERR_IO;
    }
    uint8_t *buf = malloc(n);
    if (!buf) {
        say(msg, msglen, "Out of memory.");
        return EM4P_ERR_IO;
    }
    memcpy(buf, src, n);
    x->data = buf;
    x->size = n;
    pe_status ps = pe_parse(buf, n, &x->pe);
    if (ps != PE_OK || x->pe.machine != PE_MACHINE_I386 || x->pe.opt_magic != PE_OPT_MAGIC_PE32) {
        say(msg, msglen, "The bundled DRM-free executable is not a 32-bit x86 PE (%s).",
            ps == PE_OK ? "wrong machine or format" : pe_status_str(ps));
        exe_free(x);
        return EM4P_ERR_IO;
    }
    return EM4P_OK;
}

em4p_result em4p_patch(const char *path, int flags, char *msg, size_t msglen)
{
    exe_image x;
    em4p_result res = exe_load(path, &x, msg, msglen);
    if (res != EM4P_OK)
        return res;

    const em4_build *build = em4_identify(&x.pe, x.size);
    if (!build && !(flags & EM4P_FLAG_FORCE)) {
        say(msg, msglen,
            "%s is not a known EMERGENCY 4 / 911 executable (timestamp 0x%08X, %zu bytes). "
            "Nothing was changed. Use --force if you are sure.",
            path, (unsigned)x.pe.timestamp, x.size);
        exe_free(&x);
        return EM4P_ERR_UNKNOWN_BUILD;
    }

    /*
     * The Steam executable wrapped by the DRM stub is replaced by the bundled
     * DRM-free executable instead of being patched in place.
     */
    if (build && build->steamstub) {
        exe_image clean;
        em4p_result lr = load_clean_image(&clean, msg, msglen);
        if (lr != EM4P_OK) {
            exe_free(&x);
            return lr;
        }
        pe_set_laa(clean.data, clean.size, &clean.pe, 1);
        char note[EM4P_PATH_MAX + 64];
        em4p_result wr = write_out(path, &clean, note, sizeof(note), msg, msglen);
        if (wr == EM4P_OK)
            say(msg, msglen,
                "%s: replaced the Steam DRM executable with the bundled DRM-free one; "
                "LARGE_ADDRESS_AWARE enabled.%s",
                path, note);
        exe_free(&clean);
        exe_free(&x);
        return wr;
    }

    int need_laa = !pe_is_laa(&x.pe);
    int need_w32 = build && x.pe.win32_version_value != build->win32_version_value;
    if (!need_laa && !need_w32) {
        say(msg, msglen, "%s is already patched.", path);
        exe_free(&x);
        return EM4P_NOTHING_TO_DO;
    }

    const char *what = need_laa ? "LARGE_ADDRESS_AWARE enabled" : "Win32VersionValue repaired";
    const char *also = need_laa && need_w32 ? ", Win32VersionValue repaired" : "";

    if (need_w32)
        pe_set_win32_version(x.data, x.size, &x.pe, build->win32_version_value);
    if (need_laa)
        pe_set_laa(x.data, x.size, &x.pe, 1);

    char note[EM4P_PATH_MAX + 64];
    res = write_out(path, &x, note, sizeof(note), msg, msglen);
    if (res == EM4P_OK)
        say(msg, msglen, "%s: %s%s.%s", path, what, also, note);
    exe_free(&x);
    return res;
}

em4p_result em4p_restore(const char *path, char *msg, size_t msglen)
{
    char bpath[EM4P_PATH_MAX];
    if (!backup_path_for(path, bpath, sizeof(bpath))) {
        say(msg, msglen, "Path too long: %s", path);
        return EM4P_ERR_IO;
    }
    if (!fio_exists(bpath)) {
        say(msg, msglen,
            "No backup found at %s. On Steam, \"Verify integrity of game files\" "
            "gets the original back.",
            bpath);
        return EM4P_ERR_NO_BACKUP;
    }
    fio_status fs = fio_rename(bpath, path, 1);
    if (fs != FIO_OK) {
        say(msg, msglen, "Cannot rename %s to %s: %s.", bpath, path, fio_status_str(fs));
        return EM4P_ERR_IO;
    }
    say(msg, msglen, "%s restored from %s.", path, bpath);
    return EM4P_OK;
}
