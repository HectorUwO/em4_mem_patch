#include "fileio.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIO_MAX_SIZE ((size_t)256 * 1024 * 1024)

#ifdef _WIN32
#include <io.h>
#include <windows.h>

static wchar_t *widen(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0)
        return NULL;
    wchar_t *w = malloc((size_t)n * sizeof(*w));
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) <= 0) {
        free(w);
        w = NULL;
    }
    return w;
}

static FILE *open_utf8(const char *path, const wchar_t *mode)
{
    wchar_t *w = widen(path);
    if (!w) {
        errno = EINVAL;
        return NULL;
    }
    FILE *f = _wfopen(w, mode);
    free(w);
    return f;
}

#define OPEN_RB(p) open_utf8((p), L"rb")
#define OPEN_WB(p) open_utf8((p), L"wb")

static void remove_utf8(const char *path)
{
    wchar_t *w = widen(path);
    if (w) {
        DeleteFileW(w);
        free(w);
    }
}

static int move_file(const char *src, const char *dst, int replace)
{
    wchar_t *ws = widen(src), *wd = widen(dst);
    DWORD fl = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    int ok = ws && wd && MoveFileExW(ws, wd, fl);
    if (!ok)
        errno = (GetLastError() == ERROR_ACCESS_DENIED || GetLastError() == ERROR_SHARING_VIOLATION) ? EACCES : EIO;
    free(ws);
    free(wd);
    return ok;
}

static int flush_to_disk(FILE *f) { return FlushFileBuffers((HANDLE)_get_osfhandle(_fileno(f))) ? 0 : -1; }

#else /* POSIX, used for tests and non-Windows builds */
#include <unistd.h>

#define OPEN_RB(p) fopen((p), "rb")
#define OPEN_WB(p) fopen((p), "wb")

static void remove_utf8(const char *path) { remove(path); }
static int move_file(const char *src, const char *dst, int replace)
{
    if (!replace && access(dst, F_OK) == 0) {
        errno = EEXIST;
        return 0;
    }
    return rename(src, dst) == 0;
}
static int flush_to_disk(FILE *f) { return fsync(fileno(f)); }
#endif

static fio_status from_errno(void)
{
    switch (errno) {
    case ENOENT: return FIO_ERR_NOT_FOUND;
    case EACCES:
    case EPERM:
#ifdef EROFS
    case EROFS:
#endif
        return FIO_ERR_ACCESS;
    default: return FIO_ERR_IO;
    }
}

const char *fio_status_str(fio_status st)
{
    switch (st) {
    case FIO_OK: return "ok";
    case FIO_ERR_NOT_FOUND: return "file not found";
    case FIO_ERR_ACCESS:
        return "access denied (is the game running, or does the folder need administrator rights?)";
    case FIO_ERR_IO: return "read/write error";
    case FIO_ERR_NOMEM: return "out of memory";
    case FIO_ERR_TOO_BIG: return "file is too large to be an EMERGENCY 4 executable";
    }
    return "unknown error";
}

int fio_exists(const char *path)
{
    FILE *f = OPEN_RB(path);
    if (!f)
        return errno != ENOENT;
    fclose(f);
    return 1;
}

fio_status fio_read(const char *path, uint8_t **data, size_t *size)
{
    *data = NULL;
    *size = 0;
    FILE *f = OPEN_RB(path);
    if (!f)
        return from_errno();

    fio_status st = FIO_OK;
    long len = -1;
    if (fseek(f, 0, SEEK_END) == 0)
        len = ftell(f);
    if (len < 0 || fseek(f, 0, SEEK_SET) != 0) {
        st = FIO_ERR_IO;
    } else if ((size_t)len > FIO_MAX_SIZE) {
        st = FIO_ERR_TOO_BIG;
    } else {
        uint8_t *buf = malloc(len > 0 ? (size_t)len : 1);
        if (!buf) {
            st = FIO_ERR_NOMEM;
        } else if (fread(buf, 1, (size_t)len, f) != (size_t)len) {
            free(buf);
            st = FIO_ERR_IO;
        } else {
            *data = buf;
            *size = (size_t)len;
        }
    }
    fclose(f);
    return st;
}

fio_status fio_write_atomic(const char *path, const uint8_t *data, size_t size)
{
    size_t n = strlen(path);
    char *tmp = malloc(n + sizeof(".em4p-tmp"));
    if (!tmp)
        return FIO_ERR_NOMEM;
    memcpy(tmp, path, n);
    memcpy(tmp + n, ".em4p-tmp", sizeof(".em4p-tmp"));

    fio_status st = FIO_OK;
    FILE *f = OPEN_WB(tmp);
    if (!f) {
        st = from_errno();
        free(tmp);
        return st;
    }
    int ok = fwrite(data, 1, size, f) == size && fflush(f) == 0 && flush_to_disk(f) == 0;
    if (fclose(f) != 0)
        ok = 0;
    if (!ok) {
        st = FIO_ERR_IO;
    } else if (!move_file(tmp, path, 1)) {
        st = from_errno();
    }
    if (st != FIO_OK)
        remove_utf8(tmp);
    free(tmp);
    return st;
}

fio_status fio_rename(const char *from, const char *to, int replace)
{
    return move_file(from, to, replace) ? FIO_OK : from_errno();
}

fio_status fio_remove(const char *path)
{
#ifdef _WIN32
    wchar_t *w = widen(path);
    int ok = w && DeleteFileW(w);
    if (!ok)
        errno = GetLastError() == ERROR_FILE_NOT_FOUND ? ENOENT : EACCES;
    free(w);
    return ok ? FIO_OK : from_errno();
#else
    return remove(path) == 0 ? FIO_OK : from_errno();
#endif
}
