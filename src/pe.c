#include "pe.h"

#include <string.h>

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)(v >> 24);
}

/* 1 if [off, off+len) lies inside a buffer of `size` bytes (overflow-safe). */
static int fits(size_t size, size_t off, size_t len) { return off <= size && len <= size - off; }

const char *pe_status_str(pe_status st)
{
    switch (st) {
    case PE_OK: return "ok";
    case PE_ERR_TRUNCATED: return "file is truncated or too small to be an executable";
    case PE_ERR_NOT_MZ: return "not an executable (missing MZ header)";
    case PE_ERR_NOT_PE: return "not a Windows PE executable (missing PE signature)";
    case PE_ERR_BAD_OPTIONAL: return "unsupported or malformed PE optional header";
    }
    return "unknown error";
}

pe_status pe_parse(const uint8_t *d, size_t size, pe_info *out)
{
    memset(out, 0, sizeof(*out));

    if (!fits(size, 0, 0x40))
        return PE_ERR_TRUNCATED;
    if (d[0] != 'M' || d[1] != 'Z')
        return PE_ERR_NOT_MZ;

    size_t e = rd32(d + 0x3C);
    out->e_lfanew = (uint32_t)e;
    if (!fits(size, e, 4 + 20))
        return PE_ERR_TRUNCATED;
    if (memcmp(d + e, "PE\0\0", 4) != 0)
        return PE_ERR_NOT_PE;

    size_t coff = e + 4;
    out->machine = rd16(d + coff + 0);
    out->num_sections = rd16(d + coff + 2);
    out->timestamp = rd32(d + coff + 4);
    out->size_of_optional_header = rd16(d + coff + 16);
    out->characteristics = rd16(d + coff + 18);
    out->characteristics_offset = coff + 18;

    size_t opt = coff + 20;
    size_t sooh = out->size_of_optional_header;
    if (!fits(size, opt, sooh) || sooh < 2)
        return PE_ERR_BAD_OPTIONAL;

    out->opt_magic = rd16(d + opt);
    /* Win32VersionValue (0x34), SizeOfImage (0x38) and CheckSum (0x40) sit at
     * the same offsets in PE32 and PE32+. */
    size_t min_sooh;
    if (out->opt_magic == PE_OPT_MAGIC_PE32)
        min_sooh = 0x60;
    else if (out->opt_magic == PE_OPT_MAGIC_PE32PLUS)
        min_sooh = 0x70;
    else
        return PE_ERR_BAD_OPTIONAL;
    if (sooh < min_sooh)
        return PE_ERR_BAD_OPTIONAL;

    out->win32_version_offset = opt + 0x34;
    out->checksum_offset = opt + 0x40;
    out->win32_version_value = rd32(d + out->win32_version_offset);
    out->size_of_image = rd32(d + opt + 0x38);
    out->checksum = rd32(d + out->checksum_offset);

    size_t sec = opt + sooh;
    uint16_t n = 0;
    while (n < out->num_sections && n < PE_MAX_SECTIONS && fits(size, sec + (size_t)n * 40, 40)) {
        memcpy(out->section_names[n], d + sec + (size_t)n * 40, 8);
        out->section_names[n][8] = '\0';
        n++;
    }
    out->parsed_sections = n;
    return PE_OK;
}

int pe_is_laa(const pe_info *info) { return (info->characteristics & PE_FILE_LARGE_ADDRESS_AWARE) != 0; }

int pe_has_section(const pe_info *info, const char *name)
{
    for (uint16_t i = 0; i < info->parsed_sections; i++)
        if (strncmp(info->section_names[i], name, 8) == 0)
            return 1;
    return 0;
}

uint32_t pe_compute_checksum(const uint8_t *d, size_t size, size_t checksum_offset)
{
    uint64_t sum = 0;
    for (size_t i = 0; i < size; i += 2) {
        if (i == checksum_offset || i == checksum_offset + 2)
            continue;
        uint32_t word = d[i];
        if (i + 1 < size)
            word |= (uint32_t)d[i + 1] << 8;
        sum += word;
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    sum = (sum & 0xFFFF) + (sum >> 16);
    sum += size;
    return (uint32_t)sum;
}

static void refresh_checksum(uint8_t *d, size_t size, pe_info *info)
{
    if (info->checksum == 0)
        return;
    info->checksum = pe_compute_checksum(d, size, info->checksum_offset);
    wr32(d + info->checksum_offset, info->checksum);
}

int pe_set_laa(uint8_t *d, size_t size, pe_info *info, int enable)
{
    uint16_t c = info->characteristics;
    uint16_t nc = enable ? (uint16_t)(c | PE_FILE_LARGE_ADDRESS_AWARE)
                         : (uint16_t)(c & ~PE_FILE_LARGE_ADDRESS_AWARE);
    if (nc == c)
        return 0;
    wr16(d + info->characteristics_offset, nc);
    info->characteristics = nc;
    refresh_checksum(d, size, info);
    return 1;
}

int pe_set_win32_version(uint8_t *d, size_t size, pe_info *info, uint32_t value)
{
    if (info->win32_version_value == value)
        return 0;
    wr32(d + info->win32_version_offset, value);
    info->win32_version_value = value;
    refresh_checksum(d, size, info);
    return 1;
}
