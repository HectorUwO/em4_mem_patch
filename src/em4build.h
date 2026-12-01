/*
 * Known EMERGENCY 4 / 911: First Responders executables.
 *
 * Builds are identified by the PE TimeDateStamp plus the file size, which are
 * not touched by any EM4P patch. Values come from the original executables
 * (header fields only; no game code is shipped with EM4P).
 */
#ifndef EM4P_EM4BUILD_H
#define EM4P_EM4BUILD_H

#include <stddef.h>
#include <stdint.h>

#include "pe.h"

typedef struct {
    uint32_t timestamp;
    size_t file_size;
    const char *name;
    int steamstub;               /* wrapped by Steam's DRM stub (.bind section) */
    uint32_t win32_version_value; /* value in the untouched original */
} em4_build;

/* Returns the matching known build, or NULL. */
const em4_build *em4_identify(const pe_info *pe, size_t file_size);

/* Table access, for listing supported builds. */
size_t em4_build_count(void);
const em4_build *em4_build_at(size_t i);

#endif
