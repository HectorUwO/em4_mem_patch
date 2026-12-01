/*
 * High-level operations shared by the command line and the GUI.
 *
 *   check    report what the executable is and its current state
 *   patch    rename the original to <exe>.bak, write the patched exe in its place
 *   restore  rename <exe>.bak back to <exe>
 *
 * The backup is the original file itself (renamed, never copied or edited).
 */
#ifndef EM4P_PATCHER_H
#define EM4P_PATCHER_H

#include <stddef.h>

#include "em4build.h"
#include "fileio.h"
#include "pe.h"

#define EM4P_VERSION "3.0.0-dev"
#define EM4P_BACKUP_SUFFIX ".bak"
#define EM4P_PATH_MAX 1024

typedef enum {
    EM4P_OK = 0,            /* operation done */
    EM4P_NOTHING_TO_DO,     /* already in the requested state */
    EM4P_ERR_IO,            /* could not read/write (see message) */
    EM4P_ERR_NOT_EXE,       /* not a PE file */
    EM4P_ERR_UNSUPPORTED,   /* PE, but not a 32-bit x86 executable */
    EM4P_ERR_UNKNOWN_BUILD, /* not a known EM4/911 build and no force flag */
    EM4P_ERR_NO_BACKUP
} em4p_result;

enum { EM4P_FLAG_FORCE = 1 << 0 }; /* allow unknown builds */

typedef struct {
    char path[EM4P_PATH_MAX];
    char backup_path[EM4P_PATH_MAX];
    size_t file_size;
    pe_info pe;
    const em4_build *build; /* NULL if unknown */
    int laa;
    int steamstub;          /* .bind section present */
    int checksum_set;       /* header checksum non-zero */
    int checksum_valid;     /* only meaningful if checksum_set */
    int win32_version_bad;  /* known build whose Win32VersionValue was altered */
    int backup_exists;
} em4p_report;

const char *em4p_result_str(em4p_result r);

/* Fill `r`. On error, `msg` explains why. */
em4p_result em4p_inspect(const char *path, em4p_report *r, char *msg, size_t msglen);

/* Human-readable multi-line summary of a report. */
void em4p_format_report(const em4p_report *r, char *out, size_t outlen);

em4p_result em4p_patch(const char *path, int flags, char *msg, size_t msglen);
em4p_result em4p_restore(const char *path, char *msg, size_t msglen);

#endif
