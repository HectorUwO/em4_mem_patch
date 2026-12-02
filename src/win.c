#include "win.h"

#include <windows.h>

#include "../res/resource.h"

int em4p_embedded_dll(const uint8_t **data, size_t *size)
{
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(IDR_BORDERLESS_DLL), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    HGLOBAL g = r ? LoadResource(NULL, r) : NULL;
    if (!g)
        return 0;
    *data = (const uint8_t *)LockResource(g);
    *size = SizeofResource(NULL, r);
    return *data && *size;
}

int em4p_embedded_em4s(const uint8_t **data, size_t *size)
{
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(IDR_EM4S_EXE), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    HGLOBAL g = r ? LoadResource(NULL, r) : NULL;
    if (!g)
        return 0;
    *data = (const uint8_t *)LockResource(g);
    *size = SizeofResource(NULL, r);
    return *data && *size;
}

int em4p_screen_size(int *width, int *height)
{
    DEVMODEW dm;
    ZeroMemory(&dm, sizeof(dm));
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm))
        return 0;
    *width = (int)dm.dmPelsWidth;
    *height = (int)dm.dmPelsHeight;
    return 1;
}

int em4p_mode_supported(int width, int height)
{
    DEVMODEW dm;
    ZeroMemory(&dm, sizeof(dm));
    dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsW(NULL, i, &dm); i++)
        if ((int)dm.dmPelsWidth == width && (int)dm.dmPelsHeight == height && dm.dmBitsPerPel == 32)
            return 1;
    return 0;
}
