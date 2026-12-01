/*
 * Small file layer. Paths are UTF-8; on Windows they are converted to UTF-16
 * so install folders with non-ASCII names work.
 */
#ifndef EM4P_FILEIO_H
#define EM4P_FILEIO_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    FIO_OK = 0,
    FIO_ERR_NOT_FOUND,
    FIO_ERR_ACCESS, /* permission denied / file in use */
    FIO_ERR_IO,
    FIO_ERR_NOMEM,
    FIO_ERR_TOO_BIG
} fio_status;

const char *fio_status_str(fio_status st);

int fio_exists(const char *path);

/* Reads the whole file into a malloc'd buffer (caller frees). */
fio_status fio_read(const char *path, uint8_t **data, size_t *size);

/*
 * Writes `data` to `<path>.em4p-tmp`, flushes it, then atomically replaces
 * `path`. If anything fails the original file is left untouched.
 */
fio_status fio_write_atomic(const char *path, const uint8_t *data, size_t size);

/* Rename `from` to `to`. Fails if `to` exists unless `replace` is set. */
fio_status fio_rename(const char *from, const char *to, int replace);

fio_status fio_remove(const char *path);

#endif
