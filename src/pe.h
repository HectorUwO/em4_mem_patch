/*
 * Minimal, bounds-checked PE header reader/writer.
 *
 * Only the fields EM4P needs are parsed. All functions work on an in-memory
 * copy of the file; nothing here touches the disk.
 */
#ifndef EM4P_PE_H
#define EM4P_PE_H

#include <stddef.h>
#include <stdint.h>

#define PE_FILE_LARGE_ADDRESS_AWARE 0x0020u
#define PE_MACHINE_I386             0x014Cu
#define PE_OPT_MAGIC_PE32           0x010Bu
#define PE_OPT_MAGIC_PE32PLUS       0x020Bu
#define PE_MAX_SECTIONS             96

typedef enum {
    PE_OK = 0,
    PE_ERR_TRUNCATED,
    PE_ERR_NOT_MZ,
    PE_ERR_NOT_PE,
    PE_ERR_BAD_OPTIONAL
} pe_status;

typedef struct {
    uint32_t e_lfanew;
    uint16_t machine;
    uint16_t num_sections;
    uint32_t timestamp;
    uint16_t size_of_optional_header;
    uint16_t characteristics;
    uint16_t opt_magic;
    uint32_t win32_version_value;
    uint32_t size_of_image;
    uint32_t checksum;

    /* File offsets of the fields EM4P may rewrite. */
    size_t characteristics_offset;
    size_t win32_version_offset;
    size_t checksum_offset;

    uint16_t parsed_sections; /* min(num_sections, PE_MAX_SECTIONS, what fits) */
    char section_names[PE_MAX_SECTIONS][9];
} pe_info;

pe_status   pe_parse(const uint8_t *data, size_t size, pe_info *out);
const char *pe_status_str(pe_status st);

int pe_is_laa(const pe_info *info);
int pe_has_section(const pe_info *info, const char *name);

/* Standard PE image checksum (same result as imagehlp!CheckSumMappedFile). */
uint32_t pe_compute_checksum(const uint8_t *data, size_t size, size_t checksum_offset);

/*
 * Set or clear IMAGE_FILE_LARGE_ADDRESS_AWARE. If the header carried a
 * non-zero checksum it is recomputed; a zero checksum is left at zero (that
 * is what the linker wrote and the loader ignores it for user executables).
 * Returns 1 if the buffer changed, 0 otherwise.
 */
int pe_set_laa(uint8_t *data, size_t size, pe_info *info, int enable);

/* Overwrite OptionalHeader.Win32VersionValue (checksum handled as above). */
int pe_set_win32_version(uint8_t *data, size_t size, pe_info *info, uint32_t value);

#endif
