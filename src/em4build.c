#include "em4build.h"

/*
 * To add a build: run `em4p check <exe>` on an untouched copy and add its
 * timestamp and size here. Please include where the copy came from in the
 * pull request (store, disc, patch level).
 */
static const em4_build BUILDS[] = {
    {0x4B7E5215u, 7080080u, "EMERGENCY 4 Deluxe (Steam, 2010-02-19)", 1, 0},
    {0x4B7E5215u, 6938624u, "EMERGENCY 4 Deluxe (Steam, no DRM stub, 2010-02-19)", 0, 0},
    {0x470E1F7Du, 6930432u, "EMERGENCY 4 (retail, 2007-10-11)", 0, 0},
    {0x457425FDu, 6930432u, "911: First Responders (retail, 2006-12-04)", 0, 0},
};

#define BUILD_COUNT (sizeof(BUILDS) / sizeof(BUILDS[0]))

const em4_build *em4_identify(const pe_info *pe, size_t file_size)
{
    for (size_t i = 0; i < BUILD_COUNT; i++)
        if (BUILDS[i].timestamp == pe->timestamp && BUILDS[i].file_size == file_size)
            return &BUILDS[i];
    return NULL;
}

size_t em4_build_count(void) { return BUILD_COUNT; }

const em4_build *em4_build_at(size_t i) { return i < BUILD_COUNT ? &BUILDS[i] : NULL; }
